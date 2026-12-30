#include "core/program.h"

#include <algorithm>
#include <cstdlib>
#include <dispatch/dispatch.h>
#include <atomic>
#include <future>
#include <list>
#include <mutex>
#include <regex>
#include <sstream>
#include <string>
#include <unordered_map>

#include "core/limits.h"
#include "core/metal/device.h"
#include "core/metal/pipeline_cache.h"
#include "core/objects.h"
#include "core/shader/geometry_mesh.h"
#include "core/shader/border.h"
#include "core/shader/tessellation.h"
#include "core/util/log.h"

namespace wmgl {

uint64_t nextLinkedProgramId() {
    static std::atomic<uint64_t> next{1};
    return next++;
}

void prewarmFunctions(std::shared_ptr<LinkedProgram> program) {
    static const bool enabled = [] {
        const char* v = std::getenv("WINEMETALGL_PREWARM");
        return !v || v[0] != '0';
    }();
    if (!enabled || !program || program->pipeline) return;
    static dispatch_queue_t queue =
        dispatch_queue_create_with_target("winemetalgl.prewarm", DISPATCH_QUEUE_CONCURRENT,
                                          dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0));
    LinkedProgram& lp = *program;
    if (lp.hasStage(shader::Stage::Compute)) {
        dispatch_async(queue, ^{
            @autoreleasepool {
                program->computePipeline();
            }
        });
        return;
    }
    // What PipelineCache::render asks for by default, each stage on its own
    // (the queue is concurrent); the variants (borders, logic operations,
    // culling, ...) still compile on demand.
    if (lp.hasStage(shader::Stage::Vertex))
        dispatch_async(queue, ^{
            @autoreleasepool {
                program->function(shader::Stage::Vertex);
            }
        });
    if (lp.hasStage(shader::Stage::Fragment))
        dispatch_async(queue, ^{
            @autoreleasepool {
                program->function(shader::Stage::Fragment);
            }
        });
    if (lp.link.geometry.active)
        dispatch_async(queue, ^{
            @autoreleasepool {
                program->geometryPassthrough();
                program->geometryKernel();
            }
        });
}

namespace {

// Compiled functions by their source and entry point: programs linked
// again from the same shaders (shader::link's cache) and stages shared
// between programs compile once. A compile in progress (a prewarm, another
// thread) is waited for rather than repeated.
struct FunctionCache {
    static constexpr size_t kEntries = 512;
    std::mutex mutex;
    std::list<std::string> order;  // most recently used first
    struct Entry {
        std::shared_future<id<MTLFunction>> function;
        std::list<std::string>::iterator position;
    };
    std::unordered_map<std::string, Entry> entries;
};

FunctionCache& functionCache() {
    static FunctionCache cache;
    return cache;
}

id<MTLFunction> compileFunctionUncached(const std::string& msl, const std::string& entryPoint, int stage);

id<MTLFunction> compileFunction(const std::string& msl, const std::string& entryPoint, int stage) {
    FunctionCache& cache = functionCache();
    std::string key = entryPoint;
    key += '\0';
    key += msl;
    std::promise<id<MTLFunction>> promise;
    std::shared_future<id<MTLFunction>> function;
    bool compiles = false;
    {
        std::lock_guard<std::mutex> lock(cache.mutex);
        auto it = cache.entries.find(key);
        if (it != cache.entries.end()) {
            cache.order.splice(cache.order.begin(), cache.order, it->second.position);
            function = it->second.function;
        } else {
            function = promise.get_future().share();
            compiles = true;
            cache.order.push_front(key);
            cache.entries.emplace(key, FunctionCache::Entry{function, cache.order.begin()});
            while (cache.entries.size() > FunctionCache::kEntries) {
                cache.entries.erase(cache.order.back());
                cache.order.pop_back();
            }
        }
    }
    if (!compiles) return function.get();
    id<MTLFunction> compiled = compileFunctionUncached(msl, entryPoint, stage);
    promise.set_value(compiled);
    if (!compiled) {
        // Failures are not kept: each program remembers its own.
        std::lock_guard<std::mutex> lock(cache.mutex);
        auto it = cache.entries.find(key);
        if (it != cache.entries.end()) {
            cache.order.erase(it->second.position);
            cache.entries.erase(it);
        }
    }
    return compiled;
}

id<MTLFunction> compileFunctionUncached(const std::string& msl, const std::string& entryPoint, int stage) {
    MTLCompileOptions* options = [MTLCompileOptions new];
    options.languageVersion = MTLLanguageVersion3_1;  // texture atomics
    // Emulated 64-bit atomics (shader::kSlotAtomic64Locks) take MSL 3.2's
    // device-scope fences.
    if (msl.find("spvAtomic64Locks") != std::string::npos) options.languageVersion = MTLLanguageVersion3_2;
#if defined(__MAC_26_0) || defined(__IPHONE_26_0)
    // vertex_value (GL_NV_fragment_shader_barycentric).
    if (@available(macOS 26.0, iOS 26.0, *))
        if (msl.find("vertex_value<") != std::string::npos) options.languageVersion = MTLLanguageVersion4_0;
#endif
    // Relaxed math without reassociation: arithmetic in the order the shader
    // writes it, as GL drivers compile GLSL, with relaxed math's other
    // freedoms (fused multiply-adds, reciprocals; infinities and NaN kept).
    // Reassociation moves uniform * uniform products out of per-pixel ones:
    // (uniform * varying) * uniform overflows where the written order does
    // not, and 0 * inf is NaN. SpaceEngine multiplies its lights' huge
    // intensities that way, and its gas giants came out NaN, unlit (issue
    // #35). Safe math, which also keeps the order, costs arithmetic-heavy
    // shaders much more: Minecraft's BSL shaders run about 45% faster this
    // way. WINEMETALGL_SAFE_MATH=1 compiles with safe math,
    // WINEMETALGL_SAFE_MATH=0 with relaxed math and reassociation.
    static const int mathSetting = [] {
        const char* v = std::getenv("WINEMETALGL_SAFE_MATH");
        return v && v[0] == '1' ? 1 : v && v[0] == '0' ? 0 : -1;
    }();
    if (@available(iOS 18.0, macOS 15.0, *)) {
        options.mathMode = mathSetting == 1 ? MTLMathModeSafe : MTLMathModeRelaxed;
    } else {
        // iOS 17 has no relaxed math, only fast math (which assumes no
        // infinities or NaN, and reassociates) or none: safe math there,
        // slower in arithmetic-heavy shaders, and fast math only when
        // WINEMETALGL_SAFE_MATH=0 asks for reassociation.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        options.fastMathEnabled = mathSetting == 0;
#pragma clang diagnostic pop
    }
    const char* const orderedPrefix = mathSetting < 0 ? "#pragma clang fp reassociate(off)\n" : "";
    // Positions are computed the same way in every vertex shader, declared
    // `invariant` or not: with relaxed math the
    // compiler may otherwise reassociate the same position expression
    // differently from one shader to the next, and a pass that tests depth for equality against another
    // pass's depth (a depth pre-pass, decals) fails on some pixels, which ones
    // changing with the camera (SOMA's flickering lights and console
    // details, issue #26). Only position math is constrained; the rest keeps
    // relaxed math. WINEMETALGL_INVARIANCE=0 restores the declared-only
    // behaviour.
    static const bool invarianceAlways = [] {
        const char* v = std::getenv("WINEMETALGL_INVARIANCE");
        return !(v && v[0] == '0');
    }();
    const bool positionStage = stage != static_cast<int>(shader::Stage::Fragment) &&
                               stage != static_cast<int>(shader::Stage::Compute) &&
                               stage != static_cast<int>(shader::Stage::TessControl) &&
                               stage != static_cast<int>(shader::Stage::Task);
    options.preserveInvariance = (positionStage && invarianceAlways) || msl.find("invariant]]") != std::string::npos;
    NSError* error = nil;
    id<MTLLibrary> library = [Device::get().mtl() newLibraryWithSource:[NSString stringWithUTF8String:(orderedPrefix + msl).c_str()]
                                                               options:options
                                                                 error:&error];
    if (!library) {
        WMGL_ERR(Shader, "MSL compile failed for stage %d: %s\n%s", stage, error.localizedDescription.UTF8String,
                 msl.c_str());
        return nil;
    }
    id<MTLFunction> function = [library newFunctionWithName:[NSString stringWithUTF8String:entryPoint.c_str()]];
    if (!function) WMGL_ERR(Shader, "entry point %s missing", entryPoint.c_str());
    return function;
}

// A vertex function without the [[point_size]] output. The member stays
// (the code writing it is unchanged) as an unread varying.
std::string withoutPointSize(std::string msl) {
    const std::string from = "[[point_size]]", to = "[[user(wmgl_point_size)]]";
    for (size_t at = msl.find(from); at != std::string::npos; at = msl.find(from, at + to.size())) msl.replace(at, from.size(), to);
    return msl;
}


// The MSL of a vertex function with only its position outputs (see
// LinkedProgram::positionOnlyVertex), or "" when `msl` has another shape.
std::string positionOnlyMsl(const std::string& msl) {
    const size_t start = msl.find("struct main0_out\n{\n");
    if (start == std::string::npos) return "";
    const size_t end = msl.find("\n};\n", start);
    if (end == std::string::npos) return "";
    const std::string body = msl.substr(start + 19, end - start - 19);
    std::string full, kept, copy;
    std::istringstream lines(body);
    static const std::regex member("^\\s*(.+?)\\s+([A-Za-z_][A-Za-z0-9_]*)\\s*(\\[\\[.*\\]\\])?\\s*;\\s*$");
    for (std::string line; std::getline(lines, line);) {
        std::smatch m;
        if (!std::regex_match(line, m, member)) return "";
        const std::string attrs = m[3];
        full += "    " + m[1].str() + " " + m[2].str() + ";\n";
        const bool position = attrs.find("[[position") != std::string::npos || attrs.find("clip_distance") != std::string::npos ||
                              attrs.find("render_target_array_index") != std::string::npos ||
                              attrs.find("viewport_array_index") != std::string::npos ||
                              attrs.find("point_size") != std::string::npos;
        if (!position) continue;
        if (m[1].str().find('[') != std::string::npos) return "";  // arrays: not copied below
        kept += line + "\n";
        copy += " wmgl_ret." + m[2].str() + " = out." + m[2].str() + ";";
    }
    if (kept.empty()) return "";
    std::string out = msl.substr(0, start) + "struct main0_out_full\n{\n" + full + "};\n\nstruct main0_out\n{\n" + kept + "};\n" +
                      msl.substr(end + 4);
    // The function's own struct is the full one; it returns the position part.
    const size_t declared = out.find("main0_out out = {};");
    if (declared == std::string::npos || out.find("main0_out out = {};", declared + 1) != std::string::npos) return "";
    out.replace(declared, 9, "main0_out_full");
    for (size_t at = out.find("return out;"); at != std::string::npos; at = out.find("return out;", at + 1)) {
        const std::string ret = "{ main0_out wmgl_ret;" + copy + " return wmgl_ret; }";
        out.replace(at, 11, ret);
        at += ret.size();
    }
    return out;
}

// Rewrites `struct main0_in` so attributes with bits set in `signFlip` are
// fetched with the opposite integer signedness (int* <-> uint*) and bit-cast
// back to the shader's declared type at entry, letting Metal fetch narrow
// integer formats (GL_BYTE/GL_UNSIGNED_BYTE/GL_SHORT/GL_UNSIGNED_SHORT) into
// mismatched ivec*/uvec* inputs without CPU vertex conversion.
std::string flipIntegerSignMsl(const std::string& msl, uint32_t signFlip) {
    if (!signFlip) return msl;
    const size_t start = msl.find("struct main0_in\n{\n");
    if (start == std::string::npos) return "";
    const size_t end = msl.find("\n};\n", start);
    if (end == std::string::npos) return "";
    // Find the stage_in parameter so we preserve whatever name SPIRV-Cross gave it.
    static const std::regex stageInParam("main0_in\\s+([A-Za-z_][A-Za-z0-9_]*)\\s+\\[\\[stage_in\\]\\]");
    std::smatch pm;
    if (!std::regex_search(msl.begin() + static_cast<std::ptrdiff_t>(end), msl.end(), pm, stageInParam)) return "";
    const std::string paramName = pm[1].str();
    const size_t paramPos = end + static_cast<size_t>(pm.position(0));
    const size_t paramLen = static_cast<size_t>(pm.length(0));

    const std::string body = msl.substr(start + 18, end - start - 18);
    std::string plain, raw, unpack;
    std::istringstream lines(body);
    static const std::regex member("^\\s*([A-Za-z_][A-Za-z0-9_]*)\\s+([A-Za-z_][A-Za-z0-9_]*)\\s+\\[\\[attribute\\((\\d+)\\)\\]\\]\\s*;\\s*$");
    static const std::regex intType("^(u?)int([234]?)$");
    uint32_t flipped = 0;
    for (std::string line; std::getline(lines, line);) {
        std::smatch m;
        if (!std::regex_match(line, m, member)) return "";
        const std::string type = m[1].str();
        const std::string name = m[2].str();
        const int attr = std::stoi(m[3].str());
        plain += "    " + type + " " + name + ";\n";
        if (attr >= 0 && attr < 31 && (signFlip & (1u << attr))) {
            std::smatch tm;
            if (!std::regex_match(type, tm, intType)) return "";
            const std::string other = (tm[1].str().empty() ? "uint" : "int") + tm[2].str();
            raw += "    " + other + " " + name + " [[attribute(" + std::to_string(attr) + ")]];\n";
            unpack += "    " + paramName + "." + name + " = as_type<" + type + ">(wmgl_in_raw." + name + ");\n";
            flipped |= 1u << attr;
        } else {
            raw += "    " + type + " " + name + " [[attribute(" + std::to_string(attr) + ")]];\n";
            unpack += "    " + paramName + "." + name + " = wmgl_in_raw." + name + ";\n";
        }
    }
    if ((flipped & signFlip) != signFlip) return "";

    // Find the opening brace of the entry point body after the parameter list.
    const size_t openBrace = msl.find("{\n", paramPos + paramLen);
    if (openBrace == std::string::npos) return "";

    std::string out;
    out.reserve(msl.size() + raw.size() + unpack.size() + 64);
    out.append(msl, 0, start);
    out += "struct main0_in\n{\n" + plain + "};\n\nstruct main0_in_raw\n{\n" + raw + "};\n";
    out.append(msl, end + 4, paramPos - (end + 4));
    out += "main0_in_raw wmgl_in_raw [[stage_in]]";
    out.append(msl, paramPos + paramLen, (openBrace + 2) - (paramPos + paramLen));
    out += "    main0_in " + paramName + ";\n" + unpack;
    out.append(msl, openBrace + 2, std::string::npos);
    return out;
}
}  // namespace

id<MTLFunction> LinkedProgram::function(shader::Stage stage) {
    const int index = static_cast<int>(stage);
    if (pipeline) return stageExecutable[index] ? stageExecutable[index]->function(stage) : nil;
    std::lock_guard<std::mutex> lock(mutex_);
    if (functions_[index] || failed_[index]) return functions_[index];
    const shader::StageOutput& output = link.stages[index];
    if (!output.present) return nil;
    functions_[index] = compileFunction(output.msl, output.entryPoint, index);
    failed_[index] = functions_[index] == nil;
    return functions_[index];
}

id<MTLFunction> LinkedProgram::vertexNoRaster() {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs ? vs->vertexNoRaster() : nil;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (vertexNoRaster_ || vertexNoRasterFailed_) return vertexNoRaster_;
    const shader::StageOutput& output = link.stages[static_cast<int>(shader::Stage::Vertex)];
    if (!output.present || output.mslNoRaster.empty()) return nil;
    vertexNoRaster_ = compileFunction(output.mslNoRaster, output.entryPoint, 0);
    vertexNoRasterFailed_ = vertexNoRaster_ == nil;
    return vertexNoRaster_;
}

namespace {

// How GL_COLOR_LOGIC_OP treats an attachment format: unsigned normalized and
// integer formats take the operation; float, signed normalized and missing
// attachments do not.
shader::LogicOpTarget logicOpTarget(MTLPixelFormat format) {
    shader::LogicOpTarget t;
    auto set = [&](char kind, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
        t.kind = kind;
        t.bits[0] = r;
        t.bits[1] = g;
        t.bits[2] = b;
        t.bits[3] = a;
    };
    switch (format) {
    case MTLPixelFormatR8Unorm: case MTLPixelFormatRG8Unorm: case MTLPixelFormatRGBA8Unorm:
    case MTLPixelFormatRGBA8Unorm_sRGB: case MTLPixelFormatBGRA8Unorm: case MTLPixelFormatBGRA8Unorm_sRGB:
        set('n', 8, 8, 8, 8); break;
    case MTLPixelFormatR16Unorm: case MTLPixelFormatRG16Unorm: case MTLPixelFormatRGBA16Unorm: set('n', 16, 16, 16, 16); break;
    case MTLPixelFormatRGB10A2Unorm: case MTLPixelFormatBGR10A2Unorm: set('n', 10, 10, 10, 2); break;
    case MTLPixelFormatB5G6R5Unorm: set('n', 5, 6, 5, 0); break;
    case MTLPixelFormatA1BGR5Unorm: set('n', 5, 5, 5, 1); break;
    case MTLPixelFormatABGR4Unorm: set('n', 4, 4, 4, 4); break;
    case MTLPixelFormatR8Uint: case MTLPixelFormatRG8Uint: case MTLPixelFormatRGBA8Uint: set('u', 8, 8, 8, 8); break;
    case MTLPixelFormatR16Uint: case MTLPixelFormatRG16Uint: case MTLPixelFormatRGBA16Uint: set('u', 16, 16, 16, 16); break;
    case MTLPixelFormatR32Uint: case MTLPixelFormatRG32Uint: case MTLPixelFormatRGBA32Uint: set('u', 32, 32, 32, 32); break;
    case MTLPixelFormatRGB10A2Uint: set('u', 10, 10, 10, 2); break;
    case MTLPixelFormatR8Sint: case MTLPixelFormatRG8Sint: case MTLPixelFormatRGBA8Sint: set('i', 8, 8, 8, 8); break;
    case MTLPixelFormatR16Sint: case MTLPixelFormatRG16Sint: case MTLPixelFormatRGBA16Sint: set('i', 16, 16, 16, 16); break;
    case MTLPixelFormatR32Sint: case MTLPixelFormatRG32Sint: case MTLPixelFormatRGBA32Sint: set('i', 32, 32, 32, 32); break;
    default: break;
    }
    return t;
}

}  // namespace

bool logicOpApplies(MTLPixelFormat format) { return logicOpTarget(format).kind != 0; }

int LinkedProgram::outputFlags() const {
    int flags = outputFlags_.load(std::memory_order_relaxed);
    if (flags >= 0) return flags;
    const std::string& vertex = drawingVertexMsl();
    flags = (vertex.find("[[viewport_array_index]]") != std::string::npos ? kWritesViewport : 0) |
            (vertex.find("[[render_target_array_index]]") != std::string::npos ? kWritesLayer : 0);
    int culls = 0;
    while (culls < 8 && vertex.find("[[user(cull" + std::to_string(culls) + ")]]") != std::string::npos) ++culls;
    flags |= culls << kCullShift;
    if (pipeline) {
        const auto& fs = stageExecutable[static_cast<int>(shader::Stage::Fragment)];
        if (fs && fs->writesSampleMask()) flags |= kWritesSampleMask;
    } else {
        const shader::StageOutput& output = link.stages[static_cast<int>(shader::Stage::Fragment)];
        // A [[sample_mask]] member of the output (a parameter is gl_SampleMaskIn).
        const size_t structAt = output.present ? output.msl.find("struct main0_out\n{") : std::string::npos;
        const size_t mask = structAt == std::string::npos ? std::string::npos : output.msl.find("[[sample_mask]]", structAt);
        if (mask != std::string::npos && mask < output.msl.find("};", structAt)) flags |= kWritesSampleMask;
    }
    outputFlags_.store(flags, std::memory_order_relaxed);
    return flags;
}

bool LinkedProgram::writesSampleMask() { return (outputFlags() & kWritesSampleMask) != 0; }

id<MTLFunction> LinkedProgram::fragmentVariant(bool sampleMask, unsigned logicOp, const uint16_t colorFormats[8],
                                               bool sampleRate, bool ignoreSampleMask, unsigned cull, uint16_t borders,
                                               bool countInvocations, unsigned vertexOrder) {
    if (pipeline) {
        const auto& fs = stageExecutable[static_cast<int>(shader::Stage::Fragment)];
        return fs ? fs->fragmentVariant(sampleMask, logicOp, colorFormats, sampleRate, ignoreSampleMask, cull, borders,
                                        countInvocations, vertexOrder)
                  : nil;
    }
    std::string key = std::string(sampleMask ? "m" : "-") + (sampleRate ? "s" : "-") + (ignoreSampleMask ? "i" : "-") +
                      (countInvocations ? "n" : "-") + std::to_string(logicOp) + "c" + std::to_string(cull) + "b" +
                      std::to_string(borders) + "v" + std::to_string(vertexOrder);
    if (logicOp)
        for (int i = 0; i < 8; ++i) key += "/" + std::to_string(colorFormats[i]);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = fragmentVariants_.find(key); it != fragmentVariants_.end()) return it->second;
    const shader::StageOutput& output = link.stages[static_cast<int>(shader::Stage::Fragment)];
    std::string msl = output.present ? output.msl : std::string();
    if (!msl.empty() && borders) msl = shader::mslWithBorders(msl, shader::borderVariantDefinitions(borders));
    if (!msl.empty() && vertexOrder) msl = shader::fragmentWithVertexOrder(msl, vertexOrder);
    // Counted before the cull test is added, which then runs first: culled primitives have no fragments.
    if (!msl.empty() && countInvocations) msl = shader::fragmentCountingInvocations(msl);
    if (!msl.empty() && cull) msl = shader::fragmentWithCullDistances(msl, static_cast<int>(cull));
    if (!msl.empty() && logicOp == shader::kClampColorOutputs) {
        msl = shader::fragmentWithClampedColors(msl);
    } else if (!msl.empty() && logicOp > 16) {
        msl = shader::fragmentWithAdvancedBlend(msl, logicOp - 17);
    } else if (!msl.empty() && logicOp) {
        shader::LogicOpTarget targets[8];
        for (int i = 0; i < 8; ++i) targets[i] = logicOpTarget(static_cast<MTLPixelFormat>(colorFormats[i]));
        msl = shader::fragmentWithLogicOp(msl, logicOp - 1, targets);
    }
    if (!msl.empty() && sampleMask) msl = shader::fragmentWithSampleMask(msl);
    if (!msl.empty() && sampleRate) msl = shader::fragmentAtSampleRate(msl);
    if (!msl.empty() && ignoreSampleMask) msl = shader::fragmentIgnoringSampleMask(msl);
    id<MTLFunction> function =
        msl.empty() ? nil : compileFunction(msl, output.entryPoint, static_cast<int>(shader::Stage::Fragment));
    fragmentVariants_[key] = function;
    return function;
}

id<MTLFunction> LinkedProgram::geometryPassthrough() {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs ? vs->geometryPassthrough() : nil;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (passthrough_ || passthroughFailed_) return passthrough_;
    const shader::StageOutput& output = link.geometry.passthrough;
    if (!link.geometry.active || output.msl.empty()) return nil;
    passthrough_ = compileFunction(output.msl, output.entryPoint, static_cast<int>(shader::Stage::Geometry));
    passthroughFailed_ = passthrough_ == nil;
    return passthrough_;
}

id<MTLFunction> LinkedProgram::vertexWithoutPointSize(bool geometryPass) {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs ? vs->vertexWithoutPointSize(geometryPass) : nil;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const int v = geometryPass ? 1 : 0;
    if (noPointSize_[v] || noPointSizeFailed_[v]) return noPointSize_[v];
    const shader::StageOutput& output = geometryPass ? link.geometry.passthrough : link.stages[static_cast<int>(shader::Stage::Vertex)];
    if (output.msl.empty()) return nil;
    noPointSize_[v] = compileFunction(withoutPointSize(output.msl), output.entryPoint, 0);
    noPointSizeFailed_[v] = noPointSize_[v] == nil;
    return noPointSize_[v];
}

id<MTLFunction> LinkedProgram::positionOnlyVertex(bool pointSize) {
    const int vs = static_cast<int>(shader::Stage::Vertex);
    if (pipeline) return stageExecutable[vs] ? stageExecutable[vs]->positionOnlyVertex(pointSize) : nil;
    std::lock_guard<std::mutex> lock(mutex_);
    const int v = pointSize ? 1 : 0;
    if (positionOnly_[v] || positionOnlyFailed_[v]) return positionOnly_[v];
    const shader::StageOutput& output = link.stages[vs];
    std::string msl = output.present ? positionOnlyMsl(pointSize ? output.msl : withoutPointSize(output.msl)) : "";
    positionOnly_[v] = msl.empty() ? nil : compileFunction(msl, output.entryPoint, vs);
    positionOnlyFailed_[v] = positionOnly_[v] == nil;
    return positionOnly_[v];
}

id<MTLFunction> LinkedProgram::vertexWithBorders(bool rasterization, bool pointSize, uint16_t borders) {
    const int vs = static_cast<int>(shader::Stage::Vertex);
    if (pipeline) return stageExecutable[vs] ? stageExecutable[vs]->vertexWithBorders(rasterization, pointSize, borders) : nil;
    const std::string key = std::string(rasterization ? "r" : "-") + (pointSize ? "p" : "-") + std::to_string(borders);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = borderVertex_.find(key); it != borderVertex_.end()) return it->second;
    const shader::StageOutput& output = link.stages[vs];
    std::string msl = rasterization ? output.msl : output.mslNoRaster;
    if (!msl.empty() && rasterization && !pointSize) msl = withoutPointSize(msl);
    if (!msl.empty()) msl = shader::mslWithBorders(msl, shader::borderVariantDefinitions(borders));
    id<MTLFunction> function = msl.empty() ? nil : compileFunction(msl, output.entryPoint, vs);
    borderVertex_[key] = function;
    return function;
}

id<MTLFunction> meshLauncherFunction() {
    return compileFunction(shader::meshLauncherMsl(), shader::kMeshLauncherEntry, static_cast<int>(shader::Stage::Task));
}

id<MTLFunction> LinkedProgram::meshStageFunction(shader::Stage stage, uint16_t borders, unsigned counters) {
    const int index = static_cast<int>(stage);
    if (pipeline) return stageExecutable[index] ? stageExecutable[index]->meshStageFunction(stage, borders, counters) : nil;
    if (!borders && !counters) return function(stage);
    const std::string key = std::to_string(index) + "b" + std::to_string(borders) + "c" + std::to_string(counters);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = borderMeshStages_.find(key); it != borderMeshStages_.end()) return it->second;
    const shader::StageOutput& output = link.stages[index];
    std::string msl = output.present ? output.msl : std::string();
    if (!msl.empty() && (counters & shader::kMeshLaunched)) msl = shader::meshLaunched(msl, link.mesh.meshLocalSize);
    if (!msl.empty() && borders) msl = shader::mslWithBorders(msl, shader::borderVariantDefinitions(borders));
    if (!msl.empty() && (counters & ~shader::kMeshLaunched)) msl = shader::meshStageCounting(msl, counters);
    id<MTLFunction> f = msl.empty() ? nil : compileFunction(msl, output.entryPoint, index);
    borderMeshStages_[key] = f;
    return f;
}

id<MTLFunction> LinkedProgram::vertexWithSignFlip(bool rasterization, bool pointSize, uint16_t borders,
                                                  uint32_t signFlip, bool positionOnly) {
    const int vs = static_cast<int>(shader::Stage::Vertex);
    if (pipeline)
        return stageExecutable[vs]
                   ? stageExecutable[vs]->vertexWithSignFlip(rasterization, pointSize, borders, signFlip, positionOnly)
                   : nil;
    const std::string key = std::string(rasterization ? "r" : "-") + (pointSize ? "p" : "-") +
                            (positionOnly ? "o" : "-") + std::to_string(borders) + "s" + std::to_string(signFlip);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = signFlipVertex_.find(key); it != signFlipVertex_.end()) return it->second;
    const shader::StageOutput& output = link.stages[vs];
    std::string msl = output.present ? (rasterization ? output.msl : output.mslNoRaster) : "";
    if (!msl.empty() && rasterization && !pointSize) msl = withoutPointSize(msl);
    if (!msl.empty() && borders) msl = shader::mslWithBorders(msl, shader::borderVariantDefinitions(borders));
    if (!msl.empty() && positionOnly) msl = positionOnlyMsl(msl);
    if (!msl.empty() && signFlip) msl = flipIntegerSignMsl(msl, signFlip);
    id<MTLFunction> function = msl.empty() ? nil : compileFunction(msl, output.entryPoint, vs);
    signFlipVertex_[key] = function;
    return function;
}

namespace {

// `threads`: the work group size a compute program dispatches (0: any); the
// compiler then fits the kernel to it (GL guarantees 1024 invocations).
id<MTLComputePipelineState> computePipelineFor(const shader::StageOutput& output, int stage, NSUInteger threads = 0,
                                               uint16_t borders = 0) {
    if (output.msl.empty()) return nil;
    id<MTLFunction> function =
        compileFunction(borders ? shader::mslWithBorders(output.msl, shader::borderVariantDefinitions(borders)) : output.msl,
                        output.entryPoint, stage);
    if (!function) return nil;
    NSError* error = nil;
    MTLComputePipelineDescriptor* desc = [[MTLComputePipelineDescriptor alloc] init];
    desc.computeFunction = function;
    if (threads) desc.maxTotalThreadsPerThreadgroup = threads;
    id<MTLComputePipelineState> state = createComputePipeline(desc, &error);
    if (!state) WMGL_ERR(Pipeline, "compute pipeline creation failed: %s", error.localizedDescription.UTF8String);
    else if (threads && state.maxTotalThreadsPerThreadgroup < threads)
        WMGL_ERR(Pipeline, "compute pipeline fits %lu threads per group, the program needs %lu",
                 static_cast<unsigned long>(state.maxTotalThreadsPerThreadgroup), static_cast<unsigned long>(threads));
    return state;
}

}  // namespace

namespace {

// A compute kernel as a vertex function for a draw with rasterization off:
// its thread position becomes the vertex id (thread t is vertex t). Empty
// when the kernel uses another thread or threadgroup built-in, threadgroup
// memory or barriers, which vertex functions do not have.
std::string kernelAsVertexMsl(const std::string& msl, const std::string& entryPoint) {
    for (const char* unsupported : {"threadgroup_barrier", "[[threadgroup(", "[[thread_position_in_threadgroup]]",
                                    "[[threadgroup_position_in_grid]]", "[[threads_per_threadgroup]]",
                                    "[[threadgroups_per_grid]]", "[[threads_per_grid]]", "[[thread_index_in_",
                                    "simdgroup", "[[simd", "[[dispatch_"})
        if (msl.find(unsupported) != std::string::npos) return "";
    const std::string head = "kernel void " + entryPoint + "(";
    const size_t at = msl.find(head);
    const std::string marker = " [[thread_position_in_grid]]";
    const size_t position = at == std::string::npos ? at : msl.find(marker, at);
    if (position == std::string::npos) return "";
    // "<type> <name> [[thread_position_in_grid]]", type uint or uint3.
    const size_t nameStart = msl.rfind(' ', position - 1) + 1;
    const size_t typeStart = msl.rfind(' ', nameStart - 2) + 1;
    const std::string name = msl.substr(nameStart, position - nameStart);
    const std::string type = msl.substr(typeStart, nameStart - 1 - typeStart);
    if (type != "uint" && type != "uint3") return "";
    std::string out = msl;
    out.replace(typeStart, position + marker.size() - typeStart, "uint wmgl_vertex_id [[vertex_id]]");
    const size_t body = out.find("\n{", at);
    if (body == std::string::npos) return "";
    out.insert(body + 2, "\n    const " + type + " " + name + " = " +
                             (type == "uint3" ? "uint3(wmgl_vertex_id, 0u, 0u)" : "wmgl_vertex_id") + ";");
    out.replace(at, 6, "vertex");
    return out;
}

}  // namespace

id<MTLFunction> LinkedProgram::geometryKernelVertex(uint16_t borders) {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs ? vs->geometryKernelVertex(borders) : nil;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = geometryVertex_.find(borders); it != geometryVertex_.end()) return it->second;
    const shader::StageOutput& kernel = link.geometry.kernel;
    std::string msl = link.geometry.active ? kernelAsVertexMsl(kernel.msl, kernel.entryPoint) : "";
    if (!msl.empty() && borders) msl = shader::mslWithBorders(msl, shader::borderVariantDefinitions(borders));
    id<MTLFunction> function = msl.empty() ? nil : compileFunction(msl, kernel.entryPoint, static_cast<int>(shader::Stage::Geometry));
    geometryVertex_[borders] = function;
    return function;
}

namespace {

// A Metal vertex format as the mesh function fetches it (false: not at all).
bool meshInput(MTLVertexFormat format, shader::GeometryMeshVertex::Input& in) {
    using T = shader::GeometryMeshVertex::Input;
    struct Entry { MTLVertexFormat format; uint8_t type, components; bool normalized; };
    static const Entry table[] = {
        {MTLVertexFormatUChar, T::U8, 1, false}, {MTLVertexFormatUChar2, T::U8, 2, false}, {MTLVertexFormatUChar3, T::U8, 3, false}, {MTLVertexFormatUChar4, T::U8, 4, false},
        {MTLVertexFormatChar, T::S8, 1, false}, {MTLVertexFormatChar2, T::S8, 2, false}, {MTLVertexFormatChar3, T::S8, 3, false}, {MTLVertexFormatChar4, T::S8, 4, false},
        {MTLVertexFormatUCharNormalized, T::U8, 1, true}, {MTLVertexFormatUChar2Normalized, T::U8, 2, true}, {MTLVertexFormatUChar3Normalized, T::U8, 3, true}, {MTLVertexFormatUChar4Normalized, T::U8, 4, true},
        {MTLVertexFormatCharNormalized, T::S8, 1, true}, {MTLVertexFormatChar2Normalized, T::S8, 2, true}, {MTLVertexFormatChar3Normalized, T::S8, 3, true}, {MTLVertexFormatChar4Normalized, T::S8, 4, true},
        {MTLVertexFormatUShort, T::U16, 1, false}, {MTLVertexFormatUShort2, T::U16, 2, false}, {MTLVertexFormatUShort3, T::U16, 3, false}, {MTLVertexFormatUShort4, T::U16, 4, false},
        {MTLVertexFormatShort, T::S16, 1, false}, {MTLVertexFormatShort2, T::S16, 2, false}, {MTLVertexFormatShort3, T::S16, 3, false}, {MTLVertexFormatShort4, T::S16, 4, false},
        {MTLVertexFormatUShortNormalized, T::U16, 1, true}, {MTLVertexFormatUShort2Normalized, T::U16, 2, true}, {MTLVertexFormatUShort3Normalized, T::U16, 3, true}, {MTLVertexFormatUShort4Normalized, T::U16, 4, true},
        {MTLVertexFormatShortNormalized, T::S16, 1, true}, {MTLVertexFormatShort2Normalized, T::S16, 2, true}, {MTLVertexFormatShort3Normalized, T::S16, 3, true}, {MTLVertexFormatShort4Normalized, T::S16, 4, true},
        {MTLVertexFormatHalf, T::Half, 1, false}, {MTLVertexFormatHalf2, T::Half, 2, false}, {MTLVertexFormatHalf3, T::Half, 3, false}, {MTLVertexFormatHalf4, T::Half, 4, false},
        {MTLVertexFormatFloat, T::Float, 1, false}, {MTLVertexFormatFloat2, T::Float, 2, false}, {MTLVertexFormatFloat3, T::Float, 3, false}, {MTLVertexFormatFloat4, T::Float, 4, false},
        {MTLVertexFormatInt, T::S32, 1, false}, {MTLVertexFormatInt2, T::S32, 2, false}, {MTLVertexFormatInt3, T::S32, 3, false}, {MTLVertexFormatInt4, T::S32, 4, false},
        {MTLVertexFormatUInt, T::U32, 1, false}, {MTLVertexFormatUInt2, T::U32, 2, false}, {MTLVertexFormatUInt3, T::U32, 3, false}, {MTLVertexFormatUInt4, T::U32, 4, false},
        {MTLVertexFormatInt1010102Normalized, T::S1010102, 4, true}, {MTLVertexFormatUInt1010102Normalized, T::U1010102, 4, true},
    };
    in = {};
    if (format == MTLVertexFormatInvalid) return true;
    if (format == MTLVertexFormatUChar4Normalized_BGRA) {
        in.type = T::U8;
        in.components = 4;
        in.normalized = in.bgra = true;
        return true;
    }
    for (const Entry& e : table) {
        if (e.format != format) continue;
        in.type = e.type;
        in.components = e.components;
        in.normalized = e.normalized;
        return true;
    }
    return false;
}

// How the vertex stage's attributes are fetched under `key`'s vertex
// descriptor, and (appended to `name`) what tells one such way from another.
// False when a format cannot be fetched by generated code.
bool meshVertex(const PipelineKey& key, const shader::StageOutput& vertexStage, shader::GeometryMeshVertex& vertex, std::string& name) {
    vertex.msl = &vertexStage.mslNoRaster;
    vertex.entryPoint = vertexStage.entryPoint;
    vertex.layoutCount = key.layoutCount;
    for (uint32_t l = 0; l < key.layoutCount && l < 13; ++l) {
        vertex.layouts[l].stride = key.layouts[l].stride;
        vertex.layouts[l].step = key.layouts[l].stepFunction == MTLVertexStepFunctionConstant      ? 2
                                 : key.layouts[l].stepFunction == MTLVertexStepFunctionPerInstance ? 1
                                                                                                   : 0;
        vertex.layouts[l].aligned = key.layouts[l].stride % 4 == 0 && !key.layouts[l].pad[0];
    }
    for (const shader::StageOutput::VertexInput& input : vertexStage.vertexInputs) {
        if (input.location < 0 || input.location >= 31) continue;
        const VertexAttributeKey& a = key.attributes[input.location];
        shader::GeometryMeshVertex::Input& in = vertex.inputs[input.location];
        if (!meshInput(static_cast<MTLVertexFormat>(a.format), in)) return false;
        in.layout = a.layout;
        in.offset = a.offset;
    }
    name.push_back('v');
    name.append(reinterpret_cast<const char*>(vertex.inputs), sizeof(vertex.inputs));
    for (uint32_t l = 0; l < vertex.layoutCount && l < 13; ++l) {
        name.append(reinterpret_cast<const char*>(&vertex.layouts[l].stride), 4);
        name.push_back(static_cast<char>(vertex.layouts[l].step | (vertex.layouts[l].aligned ? 0x10 : 0)));
    }
    return true;
}

}  // namespace

id<MTLComputePipelineState> LinkedProgram::tessControlWithVertex(const PipelineKey& key, uint32_t patchVertices,
                                                                 shader::GeometryMesh* slots) {
    if (pipeline || !link.tess.active || !link.tess.hasControl) return nil;
    const shader::StageOutput& vertexStage = stage(shader::Stage::Vertex);
    if (vertexStage.mslNoRaster.empty()) return nil;
    shader::GeometryMeshVertex vertex;
    std::string name(reinterpret_cast<const char*>(&patchVertices), sizeof(patchVertices));
    if (!meshVertex(key, vertexStage, vertex, name)) return nil;
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = tessControlVertex_.find(name);
    if (found == tessControlVertex_.end()) {
        TessControlVertex made;
        const shader::TessellationEmulation& t = link.tess;
        shader::GeometryMesh fused =
            shader::tessControlWithVertex(t.control.msl, t.control.entryPoint, vertex, t.inputStride, patchVertices,
                                          static_cast<uint32_t>(t.verticesOut), std::max(1u, t.patchesPerGroup));
        if (!fused.msl.empty()) {
            static const bool dump = [] {
                const char* v = std::getenv("WINEMETALGL_DUMP_SHADERS");
                return v && v[0] == '1';
            }();
            if (dump) logRawFormat(LogCategory::Shader, "winemetalgl: MSL control kernel with the vertex stage:\n%s\n", fused.msl.c_str());
            shader::StageOutput output;
            output.msl = std::move(fused.msl);
            output.entryPoint = fused.entryPoint;
            made.kernel = computePipelineFor(output, static_cast<int>(shader::Stage::TessControl));
            fused.msl.clear();
            made.slots = std::move(fused);
        }
        found = tessControlVertex_.emplace(name, std::move(made)).first;
    }
    if (slots) *slots = found->second.slots;
    return found->second.kernel;
}

id<MTLFunction> LinkedProgram::geometryMesh(const PipelineKey& key, uint32_t* threads, shader::GeometryMesh* slots) {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs && key.geometryPass == 5 ? vs->geometryMesh(key, threads, slots) : nil;
    }
    const uint16_t borders = key.borders[0];
    const bool inlined = key.geometryPass == 6;
    const shader::StageOutput& vertexStage = stage(shader::Stage::Vertex);
    // The function is one per kernel variant and, with the vertex stage in
    // it, per way of fetching the attributes that stage reads.
    shader::GeometryMeshVertex vertex;
    std::string name(reinterpret_cast<const char*>(&borders), sizeof(borders));
    if (inlined && !meshVertex(key, vertexStage, vertex, name)) return nil;
    std::lock_guard<std::mutex> lock(mutex_);
    auto found = geometryMesh_.find(name);
    if (found == geometryMesh_.end()) {
        MeshFunction made;
        if (link.geometry.active && Device::get().caps().meshShaders && !(inlined && vertexStage.mslNoRaster.empty())) {
            const shader::StageOutput& kernel = link.geometry.kernel;
            const shader::StageOutput& passthrough = link.geometry.passthrough;
            const std::string kernelMsl =
                borders ? shader::mslWithBorders(kernel.msl, shader::borderVariantDefinitions(borders)) : kernel.msl;
            shader::GeometryMesh mesh =
                shader::geometryMesh(link.geometry, kernelMsl, kernel.entryPoint, passthrough.msl, passthrough.entryPoint,
                                     geometryMeshMaxThreads_, inlined ? &vertex : nullptr);
            if (!mesh.msl.empty()) {
                static const bool dump = [] {
                    const char* v = std::getenv("WINEMETALGL_DUMP_SHADERS");
                    return v && v[0] == '1';
                }();
                if (dump) logRawFormat(LogCategory::Shader, "winemetalgl: MSL geometry mesh function:\n%s\n", mesh.msl.c_str());
                made.function = compileFunction(mesh.msl, mesh.entryPoint, static_cast<int>(shader::Stage::Geometry));
                mesh.msl.clear();
                made.slots = std::move(mesh);
            }
        }
        found = geometryMesh_.emplace(name, std::move(made)).first;
    }
    if (threads) *threads = found->second.slots.threads;
    if (slots) *slots = found->second.slots;
    return found->second.function;
}

bool LinkedProgram::shrinkGeometryMesh(uint32_t threads) {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs && vs->shrinkGeometryMesh(threads);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (threads <= 1) return false;
    if (geometryMeshMaxThreads_ >= threads) {
        geometryMeshMaxThreads_ = threads / 2;
        geometryMesh_.clear();
    }
    return true;
}

id<MTLComputePipelineState> LinkedProgram::geometryKernel() {
    if (pipeline) {
        const auto& vs = stageExecutable[static_cast<int>(shader::Stage::Vertex)];
        return vs ? vs->geometryKernel() : nil;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (kernel_ || kernelFailed_) return kernel_;
    if (link.geometry.active) kernel_ = computePipelineFor(link.geometry.kernel, static_cast<int>(shader::Stage::Geometry));
    kernelFailed_ = kernel_ == nil;
    return kernel_;
}

id<MTLComputePipelineState> LinkedProgram::computePipeline() {
    if (pipeline) {
        const auto& cs = stageExecutable[static_cast<int>(shader::Stage::Compute)];
        return cs ? cs->computePipeline() : nil;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (compute_ || computeFailed_) return compute_;
    const int cs = static_cast<int>(shader::Stage::Compute);
    // A variable group size (GL_ARB_compute_variable_group_size): any up to the limit.
    const NSUInteger threads = link.computeVariableGroupSize
                                   ? NSUInteger(limits::kMaxComputeVariableGroupInvocations)
                                   : NSUInteger(link.computeLocalSize[0]) * link.computeLocalSize[1] * link.computeLocalSize[2];
    if (link.stages[cs].present) compute_ = computePipelineFor(link.stages[cs], cs, threads);
    computeFailed_ = compute_ == nil;
    return compute_;
}

id<MTLComputePipelineState> LinkedProgram::kernelWithBorders(const shader::StageOutput& output, int stage, uint16_t borders) {
    if (pipeline && stage == static_cast<int>(shader::Stage::Compute)) {
        const auto& cs = stageExecutable[stage];
        return cs ? cs->kernelWithBorders(cs->link.stages[stage], stage, borders) : nil;
    }
    const std::string key = std::to_string(reinterpret_cast<uintptr_t>(&output)) + "/" + std::to_string(borders);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = borderKernels_.find(key); it != borderKernels_.end()) return it->second;
    const NSUInteger threads = stage != static_cast<int>(shader::Stage::Compute) || &output != &link.stages[stage] ? 0
                               : link.computeVariableGroupSize ? NSUInteger(limits::kMaxComputeVariableGroupInvocations)
                               : NSUInteger(link.computeLocalSize[0]) * link.computeLocalSize[1] * link.computeLocalSize[2];
    id<MTLComputePipelineState> state = computePipelineFor(output, stage, threads, borders);
    borderKernels_[key] = state;
    return state;
}

id<MTLFunction> LinkedProgram::postTessellationVertex(bool quads, uint16_t borders, bool positionOnly) {
    const int vs = static_cast<int>(shader::Stage::Vertex);
    if (pipeline) return stageExecutable[vs] ? stageExecutable[vs]->postTessellationVertex(quads, borders, positionOnly) : nil;
    const std::string key = std::string(quads ? "q" : "t") + (positionOnly ? "p" : "") + std::to_string(borders);
    std::lock_guard<std::mutex> lock(mutex_);
    if (auto it = postTessellation_.find(key); it != postTessellation_.end()) return it->second;
    const shader::StageOutput& output = link.stages[vs];
    std::string msl = output.present ? shader::postTessellationVertexMsl(output.msl, output.entryPoint, quads) : "";
    if (!msl.empty()) msl = withoutPointSize(msl);
    if (!msl.empty() && borders) msl = shader::mslWithBorders(msl, shader::borderVariantDefinitions(borders));
    if (!msl.empty() && positionOnly) msl = positionOnlyMsl(msl);
    id<MTLFunction> function = msl.empty() ? nil : compileFunction(msl, output.entryPoint, vs);
    postTessellation_[key] = function;
    return function;
}

id<MTLComputePipelineState> LinkedProgram::tessControlKernel() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (tessKernel_ || tessKernelFailed_) return tessKernel_;
    if (link.tess.active && link.tess.hasControl)
        tessKernel_ = computePipelineFor(link.tess.control, static_cast<int>(shader::Stage::TessControl));
    tessKernelFailed_ = tessKernel_ == nil;
    return tessKernel_;
}

std::shared_ptr<LinkedProgram> LinkedProgram::tessEvaluation() {
    using shader::Stage;
    std::lock_guard<std::mutex> lock(mutex_);
    if (tessEvaluation_ || !link.tess.active || !link.tess.evaluation) return tessEvaluation_;
    const shader::LinkResult& e = *link.tess.evaluation;
    auto out = std::make_shared<LinkedProgram>();
    out->uid = nextLinkedProgramId();
    if (pipeline) {
        tessEvaluation_ = pipelineLink ? spanningTessEvaluation(std::move(out)) : pipelineTessEvaluation(e, std::move(out));
        return tessEvaluation_;
    }
    shader::LinkResult& l = out->link;
    l.ok = true;
    l.stages[static_cast<int>(Stage::Vertex)] = e.stages[static_cast<int>(Stage::Vertex)];
    l.stages[static_cast<int>(Stage::Fragment)] = link.stages[static_cast<int>(Stage::Fragment)];
    l.geometry = e.geometry;
    l.geometryInputType = e.geometryInputType;
    l.geometryOutputType = e.geometryOutputType;
    l.geometryVerticesOut = e.geometryVerticesOut;
    l.transformFeedback = e.transformFeedback;
    std::copy(std::begin(e.xfbStride), std::end(e.xfbStride), std::begin(l.xfbStride));
    l.xfbBufferCount = e.xfbBufferCount;
    l.xfbVertexCapture = e.xfbVertexCapture;
    l.fragOutputs = link.fragOutputs;
    l.uniforms = link.uniforms;
    l.locations = link.locations;
    l.defaultBlockSize = link.defaultBlockSize;
    l.fixedFunctionBlock = link.fixedFunctionBlock;
    // Storage blocks: this program's (its block bindings apply).
    l.storageBlocks = link.storageBlocks;
    shader::remapStorageArgs(l.stages[static_cast<int>(Stage::Vertex)], e, link);
    if (l.geometry.active) shader::remapStorageArgs(l.geometry.kernel, e, link);
    // This program's blocks and samplers, bound in the evaluation executable's
    // vertex and compute (geometry kernel) stages where it uses them.
    const int vs = static_cast<int>(Stage::Vertex), fs = static_cast<int>(Stage::Fragment), cs = static_cast<int>(Stage::Compute);
    l.blocks = link.blocks;
    for (shader::UniformBlockInfo& b : l.blocks) {
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) b.stageSlot[s] = -1;
        for (const shader::UniformBlockInfo& other : e.blocks)
            if (other.name == b.name) {
                b.stageSlot[vs] = other.stageSlot[vs];
                b.stageSlot[cs] = other.stageSlot[cs];
            }
    }
    l.samplers = link.samplers;
    for (shader::SamplerSlotInfo& slot : l.samplers)
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) slot.stageTexture[s] = -1;
    for (const shader::UniformInfo& u : link.uniforms) {
        if (u.samplerSlot < 0) continue;
        for (const shader::UniformInfo& other : e.uniforms)
            if (other.name == u.name && other.samplerSlot >= 0)
                for (GLint i = 0; i < std::min(u.size, other.size); ++i) {
                    shader::SamplerSlotInfo& slot = l.samplers[static_cast<size_t>(u.samplerSlot + i)];
                    const shader::SamplerSlotInfo& from = e.samplers[static_cast<size_t>(other.samplerSlot + i)];
                    slot.stageTexture[vs] = from.stageTexture[vs];
                    slot.stageTexture[cs] = from.stageTexture[cs];
                    slot.residency |= from.residency;
                }
    }
    // Images and atomic counter buffers the same way.
    l.images = link.images;
    for (shader::ImageSlotInfo& slot : l.images)
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) slot.stageTexture[s] = -1;
    for (const shader::UniformInfo& u : link.uniforms) {
        if (u.imageSlot < 0) continue;
        for (const shader::UniformInfo& other : e.uniforms)
            if (other.name == u.name && other.imageSlot >= 0)
                for (GLint i = 0; i < std::min(u.size, other.size); ++i) {
                    shader::ImageSlotInfo& slot = l.images[static_cast<size_t>(u.imageSlot + i)];
                    const shader::ImageSlotInfo& from = e.images[static_cast<size_t>(other.imageSlot + i)];
                    slot.stageTexture[vs] = from.stageTexture[vs];
                    slot.stageTexture[cs] = from.stageTexture[cs];
                    slot.residency |= from.residency;
                }
    }
    l.atomicBuffers = link.atomicBuffers;
    for (shader::AtomicCounterBufferInfo& b : l.atomicBuffers) {
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) b.stageSlot[s] = -1;
        for (const shader::AtomicCounterBufferInfo& other : e.atomicBuffers)
            if (other.binding == b.binding) {
                b.stageSlot[vs] = other.stageSlot[vs];
                b.stageSlot[cs] = other.stageSlot[cs];
            }
    }
    tessEvaluation_ = out;
    return out;
}

// A program pipeline's evaluation executable: the vertex program's
// evaluation stage (and geometry emulation) with the pipeline's fragment
// stage, each stage's state from its program.
std::shared_ptr<LinkedProgram> LinkedProgram::pipelineTessEvaluation(const shader::LinkResult& e,
                                                                     std::shared_ptr<LinkedProgram> out) {
    using shader::Stage;
    const int vs = static_cast<int>(Stage::Vertex), fs = static_cast<int>(Stage::Fragment), cs = static_cast<int>(Stage::Compute);
    auto inner = std::make_shared<LinkedProgram>();
    inner->uid = nextLinkedProgramId();
    inner->link = e;
    Program* vertexOwner = stageOwner[vs];
    out->pipeline = true;
    out->stageOwner[vs] = vertexOwner;
    out->stageOwner[cs] = vertexOwner;  // the geometry kernel
    out->stageOwner[fs] = stageOwner[fs];
    out->stageExecutable[vs] = inner;
    out->stageExecutable[fs] = stageExecutable[fs];
    shader::LinkResult& l = out->link;
    l.ok = true;
    l.stages[vs] = e.stages[vs];
    l.stages[fs] = link.stages[fs];
    l.geometry = e.geometry;
    l.transformFeedback = e.transformFeedback;
    std::copy(std::begin(e.xfbStride), std::end(e.xfbStride), std::begin(l.xfbStride));
    l.xfbBufferCount = e.xfbBufferCount;
    l.xfbVertexCapture = e.xfbVertexCapture;
    l.fragOutputs = link.fragOutputs;
    l.blocks = link.blocks;
    out->blockOwner = blockOwner;
    for (size_t b = 0; b < l.blocks.size(); ++b) {
        shader::UniformBlockInfo& block = l.blocks[b];
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) block.stageSlot[s] = -1;
        if (blockOwner[b].first != vertexOwner) continue;
        for (const shader::UniformBlockInfo& other : e.blocks)
            if (other.name == block.name) {
                block.stageSlot[vs] = other.stageSlot[vs];
                block.stageSlot[cs] = other.stageSlot[cs];
            }
    }
    l.samplers = link.samplers;
    out->samplerOwner = samplerOwner;
    const std::vector<shader::UniformInfo>& ownUniforms =
        vertexOwner && vertexOwner->linked ? vertexOwner->linked->link.uniforms : std::vector<shader::UniformInfo>();
    for (size_t i = 0; i < l.samplers.size(); ++i) {
        shader::SamplerSlotInfo& slot = l.samplers[i];
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) slot.stageTexture[s] = -1;
        if (samplerOwner[i].first != vertexOwner) continue;
        // The vertex program's sampler uniform and element of this slot, by name in the evaluation link.
        const int own = samplerOwner[i].second;
        for (const shader::UniformInfo& u : ownUniforms) {
            if (u.samplerSlot < 0 || own < u.samplerSlot || own >= u.samplerSlot + u.size) continue;
            for (const shader::UniformInfo& other : e.uniforms)
                if (other.name == u.name && other.samplerSlot >= 0 && own - u.samplerSlot < other.size) {
                    const shader::SamplerSlotInfo& from = e.samplers[static_cast<size_t>(other.samplerSlot + own - u.samplerSlot)];
                    slot.stageTexture[vs] = from.stageTexture[vs];
                    slot.stageTexture[cs] = from.stageTexture[cs];
                    slot.residency |= from.residency;
                }
        }
    }
    l.images = link.images;
    out->imageOwner = imageOwner;
    for (size_t i = 0; i < l.images.size(); ++i) {
        shader::ImageSlotInfo& slot = l.images[i];
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) slot.stageTexture[s] = -1;
        if (imageOwner[i].first != vertexOwner) continue;
        const int own = imageOwner[i].second;
        for (const shader::UniformInfo& u : ownUniforms) {
            if (u.imageSlot < 0 || own < u.imageSlot || own >= u.imageSlot + u.size) continue;
            for (const shader::UniformInfo& other : e.uniforms)
                if (other.name == u.name && other.imageSlot >= 0 && own - u.imageSlot < other.size) {
                    const shader::ImageSlotInfo& from = e.images[static_cast<size_t>(other.imageSlot + own - u.imageSlot)];
                    slot.stageTexture[vs] = from.stageTexture[vs];
                    slot.stageTexture[cs] = from.stageTexture[cs];
                    slot.residency |= from.residency;
                }
        }
    }
    l.atomicBuffers = link.atomicBuffers;
    for (shader::AtomicCounterBufferInfo& b : l.atomicBuffers) {
        for (int s = 0; s < shader::kStageCount; ++s)
            if (s != fs) b.stageSlot[s] = -1;
        for (const shader::AtomicCounterBufferInfo& other : e.atomicBuffers)
            if (other.binding == b.binding) {
                b.stageSlot[vs] = other.stageSlot[vs];
                b.stageSlot[cs] = other.stageSlot[cs];
            }
    }
    return out;
}

namespace {

// Appends `owner`'s blocks, samplers, images and atomic counter buffers to
// `out`, with only stage `keep`'s slots (-1: none) of the owner's own link
// plus the slots of the pipeline pieces it owns.
void appendOwnerResources(LinkedProgram& out, Program* owner, int keep, const std::vector<const shader::PipelinePiece*>& pieces) {
    const shader::LinkResult& l = owner->linked->link;
    shader::LinkResult own;
    own.blocks = l.blocks;
    own.uniforms = l.uniforms;
    own.samplers = l.samplers;
    own.images = l.images;
    own.atomicBuffers = l.atomicBuffers;
    for (int s = 0; s < shader::kStageCount; ++s) {
        if (s == keep) continue;
        for (shader::UniformBlockInfo& b : own.blocks) b.stageSlot[s] = -1;
        for (shader::SamplerSlotInfo& slot : own.samplers) slot.stageTexture[s] = -1;
        for (shader::ImageSlotInfo& slot : own.images) slot.stageTexture[s] = -1;
        for (shader::AtomicCounterBufferInfo& b : own.atomicBuffers) b.stageSlot[s] = -1;
    }
    for (const shader::PipelinePiece* piece : pieces) shader::copyStageSlots(*piece->slots, piece->from, own, piece->to);
    for (size_t b = 0; b < own.blocks.size(); ++b) {
        out.link.blocks.push_back(own.blocks[b]);
        out.blockOwner.emplace_back(owner, static_cast<int>(b));
    }
    for (size_t i = 0; i < own.samplers.size(); ++i) {
        out.link.samplers.push_back(own.samplers[i]);
        out.samplerOwner.emplace_back(owner, static_cast<int>(i));
    }
    for (size_t i = 0; i < own.images.size(); ++i) {
        out.link.images.push_back(own.images[i]);
        out.imageOwner.emplace_back(owner, static_cast<int>(i));
    }
    for (const shader::AtomicCounterBufferInfo& b : own.atomicBuffers) out.link.atomicBuffers.push_back(b);
}

// The distinct programs of `stages` (in stage order).
std::vector<Program*> distinctOwners(Program* const stages[shader::kStageCount]) {
    std::vector<Program*> owners;
    for (int s = 0; s < shader::kStageCount; ++s)
        if (stages[s] && std::find(owners.begin(), owners.end(), stages[s]) == owners.end()) owners.push_back(stages[s]);
    return owners;
}

}  // namespace

// The evaluation executable of a pipeline whose stages span programs: the
// evaluation stage (and the geometry emulation after it) assembled by
// shader::linkPipeline, with the pipeline's fragment stage; every stage's
// state comes from its own program.
std::shared_ptr<LinkedProgram> LinkedProgram::spanningTessEvaluation(std::shared_ptr<LinkedProgram> out) {
    using shader::Stage;
    const int vs = static_cast<int>(Stage::Vertex), fs = static_cast<int>(Stage::Fragment);
    const shader::LinkResult& e = *link.tess.evaluation;
    auto inner = std::make_shared<LinkedProgram>();
    inner->uid = nextLinkedProgramId();
    inner->link = e;
    out->pipeline = true;
    std::vector<const shader::PipelinePiece*> pieces;
    for (const shader::PipelinePiece& piece : pipelineLink->pieces)
        if (piece.evaluation) {
            out->stageOwner[piece.to] = stageOwner[piece.owner];
            pieces.push_back(&piece);
        }
    out->stageOwner[fs] = stageOwner[fs];
    out->stageExecutable[vs] = inner;
    out->stageExecutable[fs] = stageExecutable[fs];
    shader::LinkResult& l = out->link;
    l.ok = true;
    l.stages[vs] = e.stages[vs];
    l.stages[fs] = link.stages[fs];
    l.geometry = e.geometry;
    l.transformFeedback = e.transformFeedback;
    std::copy(std::begin(e.xfbStride), std::end(e.xfbStride), std::begin(l.xfbStride));
    l.xfbBufferCount = e.xfbBufferCount;
    l.xfbVertexCapture = e.xfbVertexCapture;
    l.fragOutputs = link.fragOutputs;
    for (Program* owner : distinctOwners(out->stageOwner)) {
        std::vector<const shader::PipelinePiece*> owned;
        for (const shader::PipelinePiece* piece : pieces)
            if (stageOwner[piece->owner] == owner) owned.push_back(piece);
        appendOwnerResources(*out, owner, out->stageOwner[fs] == owner ? fs : -1, owned);
    }
    return out;
}

namespace {

std::shared_ptr<LinkedProgram> buildPipelineExecutable(ProgramPipeline& pp);

}  // namespace

std::shared_ptr<LinkedProgram> pipelineExecutable(ProgramPipeline& pp) {
    constexpr int kStages = shader::kStageCount;
    bool current = pp.executable != nullptr;
    for (int s = 0; s < kStages; ++s) {
        const Program* p = pp.stages[s].get();
        if (pp.builtFrom[s] != (p ? p->linked : nullptr)) current = false;
    }
    if (current) return pp.executable;
    // A combination built before: the same stage programs with the same
    // executables (an executable belongs to the program it was linked for).
    for (size_t i = 0; i < pp.built.size(); ++i) {
        ProgramPipeline::BuiltExecutable& b = pp.built[i];
        bool match = true;
        for (int s = 0; s < kStages && match; ++s) {
            const Program* p = pp.stages[s].get();
            match = b.owner[s] == p && b.from[s] == (p ? p->linked : nullptr);
        }
        if (!match) continue;
        for (int s = 0; s < kStages; ++s) pp.builtFrom[s] = b.from[s];
        pp.executable = b.executable;
        std::rotate(pp.built.begin(), pp.built.begin() + static_cast<std::ptrdiff_t>(i), pp.built.begin() + static_cast<std::ptrdiff_t>(i) + 1);
        return pp.executable;
    }
    std::shared_ptr<LinkedProgram> out = buildPipelineExecutable(pp);
    ProgramPipeline::BuiltExecutable b;
    for (int s = 0; s < kStages; ++s) {
        b.from[s] = pp.builtFrom[s];
        b.owner[s] = pp.stages[s].get();
    }
    b.executable = out;
    if (pp.built.size() >= ProgramPipeline::kMaxBuiltExecutables) pp.built.pop_back();
    pp.built.insert(pp.built.begin(), std::move(b));
    return out;
}

namespace {

std::shared_ptr<LinkedProgram> buildPipelineExecutable(ProgramPipeline& pp) {
    using shader::Stage;
    constexpr int kStages = shader::kStageCount;
    auto out = std::make_shared<LinkedProgram>();
    out->pipeline = true;
    out->uid = nextLinkedProgramId();
    std::vector<Program*> owners;
    for (int s = 0; s < kStages; ++s) {
        Program* p = pp.stages[s].get();
        pp.builtFrom[s] = p ? p->linked : nullptr;
        if (!p || !p->linked || !p->linked->link.stages[s].present) continue;
        out->link.stages[s] = p->linked->link.stages[s];
        out->stageOwner[s] = p;
        out->stageExecutable[s] = p->linked;
        if (std::find(owners.begin(), owners.end(), p) == owners.end()) owners.push_back(p);
    }
    const int vs = static_cast<int>(Stage::Vertex), fs = static_cast<int>(Stage::Fragment);
    const int gs = static_cast<int>(Stage::Geometry), cs = static_cast<int>(Stage::Compute);
    if (Program* v = out->stageOwner[vs]) {
        const shader::LinkResult& l = v->linked->link;
        out->link.attribs = l.attribs;
        out->link.transformFeedback = l.transformFeedback;
        std::copy(std::begin(l.xfbStride), std::end(l.xfbStride), std::begin(out->link.xfbStride));
        out->link.xfbBufferCount = l.xfbBufferCount;
        out->link.xfbVertexCapture = l.xfbVertexCapture;
        // Tessellation is emulated with the vertex program (api/pipeline.mm validation).
        if (out->stageOwner[static_cast<int>(Stage::TessEval)] == v) out->link.tess = l.tess;
        // Geometry shaders are emulated with the vertex program (api/pipeline.mm validation).
        if (out->stageOwner[gs] == v) {
            out->link.geometry = l.geometry;
            out->link.geometryInputType = l.geometryInputType;
            out->link.geometryOutputType = l.geometryOutputType;
            out->link.geometryVerticesOut = l.geometryVerticesOut;
        }
    }
    // Vertex processing stages from several programs: their emulations are
    // assembled from each stage's program.
    const int tcs = static_cast<int>(Stage::TessControl), tes = static_cast<int>(Stage::TessEval);
    if (Program* v = out->stageOwner[vs];
        v && ((out->stageOwner[tcs] && out->stageOwner[tcs] != v) || (out->stageOwner[tes] && out->stageOwner[tes] != v) ||
              (out->stageOwner[gs] && out->stageOwner[gs] != v))) {
        shader::PipelineStageInput stages[kStages];
        for (int s : {vs, tcs, tes, gs})
            if (Program* p = out->stageOwner[s]) stages[s] = {&p->linked->input, &p->linked->link};
        auto assembled = std::make_shared<shader::PipelineLinkResult>(shader::linkPipeline(stages));
        out->pipelineLink = assembled;
        if (!assembled->ok) {
            WMGL_WARN(Shader, "program pipeline stages cannot be assembled:\n%s", assembled->log.c_str());
        } else {
            const shader::LinkResult& a = assembled->link;
            auto inner = std::make_shared<LinkedProgram>();
            inner->uid = nextLinkedProgramId();
            inner->link = a;
            inner->link.ok = true;
            out->stageExecutable[vs] = inner;
            out->link.stages[vs] = a.stages[vs];
            out->link.geometry = a.geometry;
            out->link.geometryInputType = a.geometryInputType;
            out->link.geometryOutputType = a.geometryOutputType;
            out->link.geometryVerticesOut = a.geometryVerticesOut;
            out->link.tess = a.tess;
            out->link.transformFeedback = a.transformFeedback;
            std::copy(std::begin(a.xfbStride), std::end(a.xfbStride), std::begin(out->link.xfbStride));
            out->link.xfbBufferCount = a.xfbBufferCount;
            out->link.xfbVertexCapture = false;
            for (const shader::PipelinePiece& piece : assembled->pieces)
                if (!piece.evaluation) out->stageOwner[piece.to] = out->stageOwner[piece.owner];
            if (Program* f = out->stageOwner[fs]) out->link.fragOutputs = f->linked->link.fragOutputs;
            for (Program* owner : distinctOwners(out->stageOwner)) {
                std::vector<const shader::PipelinePiece*> owned;
                for (const shader::PipelinePiece& piece : assembled->pieces)
                    if (!piece.evaluation && out->stageOwner[piece.owner] == owner) owned.push_back(&piece);
                appendOwnerResources(*out, owner, out->stageOwner[fs] == owner ? fs : -1, owned);
            }
            pp.executable = out;
            return out;
        }
    }
    if (Program* f = out->stageOwner[fs]) out->link.fragOutputs = f->linked->link.fragOutputs;
    if (Program* c = out->stageOwner[cs]) {
        std::copy(std::begin(c->linked->link.computeLocalSize), std::end(c->linked->link.computeLocalSize),
                  std::begin(out->link.computeLocalSize));
        out->link.computeVariableGroupSize = c->linked->link.computeVariableGroupSize;
    }
    // GL_EXT_mesh_shader: the mesh stage's layout, the task stage's sizes.
    if (Program* m = out->stageOwner[static_cast<int>(Stage::Mesh)]) out->link.mesh = m->linked->link.mesh;
    {
        shader::LinkResult::MeshLayout& mesh = out->link.mesh;
        const Program* t = out->stageOwner[static_cast<int>(Stage::Task)];
        for (int d = 0; d < 3; ++d) mesh.taskLocalSize[d] = t ? t->linked->link.mesh.taskLocalSize[d] : 0;
        mesh.payloadSize = t ? t->linked->link.mesh.payloadSize : 0;
    }
    // The Stage::Compute slots belong to the compute program, or to the
    // geometry kernel of the vertex program.
    Program* computeOwner = out->stageOwner[cs] ? out->stageOwner[cs] : out->link.geometry.active ? out->stageOwner[vs] : nullptr;
    auto owns = [&](const Program* p, int stage) {
        return stage == cs ? p == computeOwner : out->stageOwner[stage] == p;
    };
    for (Program* p : owners) {
        const shader::LinkResult& l = p->linked->link;
        for (size_t b = 0; b < l.blocks.size(); ++b) {
            shader::UniformBlockInfo block = l.blocks[b];
            for (int t = 0; t < kStages; ++t)
                if (!owns(p, t)) block.stageSlot[t] = -1;
            out->link.blocks.push_back(block);
            out->blockOwner.emplace_back(p, static_cast<int>(b));
        }
        for (size_t i = 0; i < l.samplers.size(); ++i) {
            shader::SamplerSlotInfo slot = l.samplers[i];
            for (int t = 0; t < kStages; ++t)
                if (!owns(p, t)) slot.stageTexture[t] = -1;
            out->link.samplers.push_back(slot);
            out->samplerOwner.emplace_back(p, static_cast<int>(i));
        }
        for (size_t i = 0; i < l.images.size(); ++i) {
            shader::ImageSlotInfo slot = l.images[i];
            for (int t = 0; t < kStages; ++t)
                if (!owns(p, t)) slot.stageTexture[t] = -1;
            out->link.images.push_back(slot);
            out->imageOwner.emplace_back(p, static_cast<int>(i));
        }
        // Atomic counter buffers read the context's binding points: no owner.
        for (shader::AtomicCounterBufferInfo buffer : l.atomicBuffers) {
            for (int t = 0; t < kStages; ++t)
                if (!owns(p, t)) buffer.stageSlot[t] = -1;
            out->link.atomicBuffers.push_back(buffer);
        }
    }
    pp.executable = out;
    return out;
}

}  // namespace

}  // namespace wmgl
