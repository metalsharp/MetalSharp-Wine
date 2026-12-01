#include "core/shader/geometry_mesh.h"

#include <algorithm>
#include <cctype>
#include <functional>
#include <regex>
#include <vector>

namespace wmgl::shader {

namespace {

struct Parameter {
    std::string declaration;  // "device wmgl_GsInput& _209"
    std::string name;         // "_209"
    std::string attribute;    // "buffer(16)", "" for none
};

// The parameters of `entry` in `msl`; `open` and `close` are its parentheses.
bool parameters(const std::string& msl, const std::string& head, std::vector<Parameter>& out, size_t& at, size_t& close) {
    at = msl.find(head);
    if (at == std::string::npos) return false;
    const size_t open = at + head.size() - 1;
    int depth = 0, angle = 0;
    size_t start = open + 1;
    close = std::string::npos;
    for (size_t i = open; i < msl.size(); ++i) {
        const char c = msl[i];
        if (c == '(' || c == '[') ++depth;
        else if (c == ')' || c == ']') --depth;
        else if (c == '<') ++angle;
        else if (c == '>') --angle;
        const bool end = c == ')' && depth == 0;
        if (end || (c == ',' && depth == 1 && angle == 0)) {
            std::string text = msl.substr(start, i - start);
            text.erase(0, text.find_first_not_of(" \t\n"));
            if (!text.empty()) {
                Parameter p;
                const size_t attribute = text.find(" [[");
                p.declaration = text.substr(0, attribute);
                if (attribute != std::string::npos) {
                    const size_t e = text.rfind("]]");
                    if (e == std::string::npos) return false;
                    p.attribute = text.substr(attribute + 3, e - attribute - 3);
                }
                size_t nameStart = p.declaration.size();
                while (nameStart > 0 && (std::isalnum(static_cast<unsigned char>(p.declaration[nameStart - 1])) || p.declaration[nameStart - 1] == '_'))
                    --nameStart;
                p.name = p.declaration.substr(nameStart);
                if (p.name.empty()) return false;
                out.push_back(p);
            }
            start = i + 1;
        }
        if (end) {
            close = i;
            return true;
        }
    }
    return false;
}

void replaceAll(std::string& text, const std::string& from, const std::string& to) {
    for (size_t at = text.find(from); at != std::string::npos; at = text.find(from, at + to.size())) text.replace(at, from.size(), to);
}

// What follows "using namespace metal;" (the includes and pragmas before it
// are the same in every generated function).
std::string body(const std::string& msl) {
    const std::string anchor = "using namespace metal;\n";
    const size_t at = msl.find(anchor);
    return at == std::string::npos ? std::string() : msl.substr(at + anchor.size());
}

// "array<texture2d<float>, 4> name": the slots a texture or sampler parameter takes.
int slotCount(const std::string& declaration) {
    static const std::regex array("^array<.*, (\\d+)> \\w+$");
    std::smatch m;
    return std::regex_match(declaration, m, array) ? std::stoi(m.str(1)) : 1;
}

int slotOf(const std::string& attribute) {
    const size_t open = attribute.find('(');
    return open == std::string::npos ? -1 : std::atoi(attribute.c_str() + open + 1);
}

struct Slots {
    std::vector<bool> used;
    explicit Slots(size_t n) : used(n, false) {}
    void take(int first, int count = 1) {
        for (int i = first; i < first + count && i >= 0 && static_cast<size_t>(i) < used.size(); ++i) used[static_cast<size_t>(i)] = true;
    }
    // `count` free slots in a row, taken; -1 when there are none.
    int allocate(int count = 1) {
        for (size_t i = 0; i + static_cast<size_t>(count) <= used.size(); ++i) {
            bool free = true;
            for (int k = 0; k < count; ++k) free = free && !used[i + static_cast<size_t>(k)];
            if (!free) continue;
            take(static_cast<int>(i), count);
            return static_cast<int>(i);
        }
        return -1;
    }
};

// The statements that fetch `member` (of type `type`) of the vertex
// function's input from element `wmgl_e` of its vertex buffer: what Metal's
// vertex fetch does for the attribute's format. Empty: not expressible.
std::string fetchCode(const std::string& type, const std::string& member, const GeometryMeshVertex::Input& in,
                      const GeometryMeshVertex::Layout& layout, int buffer) {
    using T = GeometryMeshVertex::Input;
    static const std::regex shape("^(float|int|uint)([234]?)$");
    std::smatch m;
    if (!std::regex_match(type, m, shape)) return {};
    const std::string base = m.str(1);
    const int width = m.str(2).empty() ? 1 : std::stoi(m.str(2));
    const bool toFloat = base == "float";
    const std::string vector = base + "4";
    std::string c = "        {\n";
    if (in.type == T::None) {
        c += "            wmgl_in." + member + " = " + type + "(" + vector + "(0, 0, 0, 1)" + (width == 4 ? "" : width == 3 ? ".xyz" : width == 2 ? ".xy" : ".x") + ");\n        }\n";
        return c;
    }
    const char* element = layout.step == 0 ? "wmgl_vid" : layout.step == 1 ? "wmgl_instance" : "0u";
    c += "            const device uchar* wmgl_a = wmgl_vb" + std::to_string(buffer) + " + " + element + " * " + std::to_string(layout.stride) +
         "u + " + std::to_string(in.offset) + "u;\n";
    const uint32_t size = in.type == T::U8 || in.type == T::S8 ? 1 : in.type == T::U16 || in.type == T::S16 || in.type == T::Half ? 2 : 4;
    const bool aligned = size == 1 || (layout.aligned && in.offset % size == 0);
    // Raw component k, as an unsigned value of `size` bytes.
    auto raw = [&](int k) {
        const std::string at = std::to_string(k * static_cast<int>(size));
        if (size == 1) return "uint(wmgl_a[" + at + "])";
        if (size == 2) {
            if (aligned) return "uint(((const device ushort*)wmgl_a)[" + std::to_string(k) + "])";
            return "(uint(wmgl_a[" + at + "]) | (uint(wmgl_a[" + at + " + 1]) << 8u))";
        }
        if (aligned) return "((const device uint*)wmgl_a)[" + std::to_string(k) + "]";
        return "(uint(wmgl_a[" + at + "]) | (uint(wmgl_a[" + at + " + 1]) << 8u) | (uint(wmgl_a[" + at + " + 2]) << 16u) | (uint(wmgl_a[" + at +
               " + 3]) << 24u))";
    };
    std::string values[4] = {"0", "0", "0", "1"};
    if (in.type == T::S1010102 || in.type == T::U1010102) {
        c += "            const uint wmgl_w = " + raw(0) + ";\n";
        const bool s = in.type == T::S1010102;
        for (int k = 0; k < 4; ++k) {
            const int bits = k == 3 ? 2 : 10, shift = k * 10;
            std::string v = "((wmgl_w >> " + std::to_string(shift) + "u) & " + std::to_string((1 << bits) - 1) + "u)";
            if (s) v = "((int(" + v + ") << " + std::to_string(32 - bits) + ") >> " + std::to_string(32 - bits) + ")";
            if (!toFloat) values[k] = base + "(" + v + ")";
            else if (!in.normalized) values[k] = "float(" + v + ")";
            else if (s) values[k] = "max(float(" + v + ") / " + std::to_string((1 << (bits - 1)) - 1) + ".0, -1.0)";
            else values[k] = "(float(" + v + ") / " + std::to_string((1 << bits) - 1) + ".0)";
        }
    } else {
        for (int k = 0; k < std::min<int>(in.components, 4); ++k) {
            const std::string u = raw(k);
            std::string v;
            switch (in.type) {
            case T::U8: v = u; break;
            case T::S8: v = "((int(" + u + ") << 24) >> 24)"; break;
            case T::U16: v = u; break;
            case T::S16: v = "((int(" + u + ") << 16) >> 16)"; break;
            case T::S32: v = "int(" + u + ")"; break;
            case T::U32: v = u; break;
            case T::Half: v = "float(as_type<half>(ushort(" + u + ")))"; break;
            default: v = "as_type<float>(" + u + ")"; break;
            }
            const bool real = in.type == T::Half || in.type == T::Float;
            if (!toFloat) {
                // (A float format read as integers has no defined value: its bits.)
                values[k] = base + "(" + (in.type == T::Float ? u : v) + ")";
            } else if (real) {
                values[k] = v;
            } else if (!in.normalized) {
                values[k] = "float(" + v + ")";
            } else {
                const bool s = in.type == T::S8 || in.type == T::S16 || in.type == T::S32;
                const char* scale = size == 1 ? (s ? "127.0" : "255.0") : size == 2 ? (s ? "32767.0" : "65535.0") : (s ? "2147483647.0" : "4294967295.0");
                values[k] = s ? "max(float(" + v + ") / " + scale + ", -1.0)" : "(float(" + v + ") / " + scale + ")";
            }
        }
    }
    if (in.bgra) std::swap(values[0], values[2]);
    c += "            wmgl_in." + member + " = " + type + "(";
    for (int k = 0; k < width; ++k) c += (k ? ", " : "") + values[k];
    c += ");\n        }\n";
    return c;
}

// The vertex stage as a function `wmgl_v::wmgl_vs` of one vertex, for a host
// function (a mesh function, a kernel) that runs it: `stage` is its code,
// `call` the arguments of a call that shades vertex `wmgl_vid` of instance
// `wmgl_instance`, `fetch` the statements that fill its input `wmgl_in` (of
// `inputType`; empty: it has none) first. Its record goes to `records`, an
// lvalue of its wmgl_XfbData0 in the `space` address space with `inputWords`
// words, at the slot its capture control says. The host's parameters are in
// `hosts`; `shared` names the host's own parameter for the default uniform
// block or the driver's, if it has one. The vertex stage's other resources
// become parameters appended to `arguments`, at the slots noted in `slots`.
bool inlineVertex(const GeometryMeshVertex& vertex, const std::vector<const std::vector<Parameter>*>& hosts,
                  const std::function<std::string(const std::string&)>& shared, const std::string& space,
                  const std::string& inputWords, const std::string& records, std::string& arguments, GeometryMesh& slots,
                  std::string& stage, std::string& inputType, std::string& fetch, std::string& call) {
    size_t at = 0, close = 0;
    std::string signature;
    std::string vs = body(*vertex.msl);
    std::vector<Parameter> vertexParameters;
    const std::string vertexHead = "vertex void " + vertex.entryPoint + "(";
    // Run once for each primitive a vertex is in, which GL allows (the
    // number of times a vertex is shaded is not defined) but which a
    // counter would show.
    if (vs.find("atomic") != std::string::npos) return false;
    if (vs.empty() || !parameters(vs, vertexHead, vertexParameters, at, close)) return false;
    signature = "static void wmgl_vs(";
    for (size_t i = 0; i < vertexParameters.size(); ++i) signature += (i ? ", " : "") + vertexParameters[i].declaration;
    vs.replace(at, close - at, signature);
    const std::string data = "uint wmgl_xfb_data0[1];";
    if (vs.find(data) == std::string::npos || vs.find("wmgl_XfbData1") != std::string::npos) return false;
    replaceAll(vs, data, "uint wmgl_xfb_data0[" + inputWords + "];");
    replaceAll(vs, "device wmgl_XfbData0&", space + " wmgl_XfbData0&");
    replaceAll(vs, "device wmgl_XfbControl&", "thread wmgl_XfbControl&");
    // The slots the kernel and the pass-through have.
    Slots buffers(31), textures(96), samplers(16);
    buffers.take(0, 2);
    buffers.take(16, 4);  // (the host's inputs, outputs and control)
    auto takeAll = [&](const std::vector<Parameter>& list) {
        for (const Parameter& p : list) {
            if (p.attribute.rfind("buffer(", 0) == 0) buffers.take(slotOf(p.attribute));
            else if (p.attribute.rfind("texture(", 0) == 0) textures.take(slotOf(p.attribute), slotCount(p.declaration));
            else if (p.attribute.rfind("sampler(", 0) == 0) samplers.take(slotOf(p.attribute), slotCount(p.declaration));
        }
    };
    for (const std::vector<Parameter>* host : hosts) takeAll(*host);
    for (const Parameter& p : vertexParameters) {
        call += call.empty() ? "" : ", ";
        if (p.attribute == "stage_in") {
            inputType = p.declaration.substr(0, p.declaration.find(' '));
            call += "wmgl_in";
        } else if (p.declaration.find("wmgl_XfbData0") != std::string::npos) {
            call += records;
        } else if (p.declaration.find("wmgl_XfbControl") != std::string::npos) {
            call += "wmgl_capture";
        } else if (p.attribute == "vertex_id") {
            call += "wmgl_vid";
        } else if (p.attribute == "instance_id" || p.attribute == "base_instance") {
            call += "wmgl_instance";
        } else if (p.attribute.rfind("buffer(", 0) == 0) {
            static const std::regex buffer("^(constant|device|const device) (\\w+)& (\\w+)$");
            std::smatch m;
            const int slot = slotOf(p.attribute);
            if (slot < 0 || slot >= 31 || !std::regex_match(p.declaration, m, buffer)) return false;
            const std::string type = m.str(1) + " wmgl_v::" + m.str(2);
            // The default uniform block and the driver's are the program's.
            const std::string same = slot < 2 ? shared(p.attribute) : std::string();
            if (!same.empty()) {
                call += "*(" + type + "*)&" + same;
            } else {
                const int to = slot < 2 ? slot : buffers.allocate();
                if (to < 0) return false;
                slots.vertexBuffer[slot] = static_cast<int8_t>(to);
                arguments += ", " + type + "& wmgl_v_" + p.name + " [[buffer(" + std::to_string(to) + ")]]";
                call += "wmgl_v_" + p.name;
            }
        } else if (p.attribute.rfind("texture(", 0) == 0 || p.attribute.rfind("sampler(", 0) == 0) {
            const bool texture = p.attribute[0] == 't';
            const int slot = slotOf(p.attribute), count = slotCount(p.declaration);
            const int limit = texture ? 32 : 16;
            const int to = (texture ? textures : samplers).allocate(count);
            if (slot < 0 || slot + count > limit || to < 0) return false;
            for (int i = 0; i < count; ++i) (texture ? slots.vertexTexture : slots.vertexSampler)[slot + i] = static_cast<int8_t>(to + i);
            const size_t nameAt = p.declaration.size() - p.name.size();
            arguments += ", " + p.declaration.substr(0, nameAt) + "wmgl_v_" + p.name + " [[" + (texture ? "texture(" : "sampler(") +
                         std::to_string(to) + ")]]";
            call += "wmgl_v_" + p.name;
        } else {
            return false;
        }
    }
    if (!inputType.empty()) {
        // The input structure's members, by attribute.
        const size_t open = vs.find("struct " + inputType + "\n{");
        const size_t end = open == std::string::npos ? open : vs.find("};", open);
        if (end == std::string::npos) return false;
        const std::string members = vs.substr(open, end - open);
        static const std::regex member("\\n\\s*(\\w+) (\\w+) \\[\\[attribute\\((\\d+)\\)\\]\\];");
        size_t count = 0;
        for (std::sregex_iterator it(members.begin(), members.end(), member), last; it != last; ++it, ++count) {
            const int attribute = std::stoi((*it)[3]);
            if (attribute < 0 || attribute >= 31) return false;
            const GeometryMeshVertex::Input& in = vertex.inputs[attribute];
            if (in.type != GeometryMeshVertex::Input::None && in.layout >= vertex.layoutCount) return false;
            int buffer = -1;
            if (in.type != GeometryMeshVertex::Input::None) {
                if (slots.layoutBuffer[in.layout] < 0) {
                    const int to = buffers.allocate();
                    if (to < 0) return false;
                    slots.layoutBuffer[in.layout] = static_cast<int8_t>(to);
                    arguments += ", const device uchar* wmgl_vb" + std::to_string(to) + " [[buffer(" + std::to_string(to) + ")]]";
                }
                buffer = slots.layoutBuffer[in.layout];
            }
            const std::string code = fetchCode((*it)[1], (*it)[2], in, vertex.layouts[in.layout], buffer);
            if (code.empty()) return false;
            fetch += code;
        }
        // (Every member must have been understood: anything else is not an attribute.)
        if (count != static_cast<size_t>(std::count(members.begin(), members.end(), ';'))) return false;
    }
    stage = "\nnamespace wmgl_v {\n" + vs + "\n}  // namespace wmgl_v\n\n";
    return true;
}

}  // namespace

GeometryMesh geometryMesh(const GeometryEmulation& g, const std::string& kernelMsl, const std::string& kernelEntry,
                          const std::string& passthroughMsl, const std::string& passthroughEntry, uint32_t maxThreads,
                          const GeometryMeshVertex* vertex) {
    GeometryMesh mesh;
    std::fill(std::begin(mesh.vertexBuffer), std::end(mesh.vertexBuffer), int8_t{-1});
    std::fill(std::begin(mesh.vertexTexture), std::end(mesh.vertexTexture), int8_t{-1});
    std::fill(std::begin(mesh.vertexSampler), std::end(mesh.vertexSampler), int8_t{-1});
    std::fill(std::begin(mesh.layoutBuffer), std::end(mesh.layoutBuffer), int8_t{-1});
    const bool points = g.outputType == GL_POINTS, lines = g.outputType == GL_LINE_STRIP;
    const uint32_t maxV = static_cast<uint32_t>(std::max(0, g.maxVertices));
    const uint32_t maxP = points ? maxV : lines ? (maxV > 1 ? maxV - 1 : 0) : (maxV > 2 ? maxV - 2 : 0);
    // Metal's mesh limits (256 vertices, 512 primitives), a thread's own
    // memory for the records, one invocation per primitive, one stream.
    if (!g.active || !maxP || maxV > 256 || maxV * g.outputStride > 4096 || g.invocations != 1 || g.streams) return mesh;
    // Compute built-ins a mesh thread does not have, and outputs that are a
    // mesh's primitive data, not its vertices'.
    for (const char* unsupported : {"threadgroup_barrier", "[[threadgroup(", "[[thread_position_in_threadgroup]]",
                                    "[[threadgroup_position_in_grid]]", "[[threads_per_threadgroup]]", "[[threadgroups_per_grid]]",
                                    "[[threads_per_grid]]", "[[thread_index_in_", "simdgroup", "[[simd", "[[dispatch_"})
        if (kernelMsl.find(unsupported) != std::string::npos) return mesh;
    for (const char* unsupported : {"[[render_target_array_index]]", "[[viewport_array_index]]", "[[primitive_id]]"})
        if (passthroughMsl.find(unsupported) != std::string::npos) return mesh;

    std::string kernel = body(kernelMsl), pass = body(passthroughMsl);
    if (kernel.empty() || pass.empty()) return mesh;
    std::vector<Parameter> kernelParameters, passParameters;
    size_t at = 0, close = 0;
    // ---- the kernel: a function, its records and indices in thread memory.
    const std::string kernelHead = "kernel void " + kernelEntry + "(";
    if (!parameters(kernel, kernelHead, kernelParameters, at, close)) return mesh;
    std::string signature = "static void wmgl_gs_kernel(";
    for (size_t i = 0; i < kernelParameters.size(); ++i) signature += (i ? ", " : "") + kernelParameters[i].declaration;
    kernel.replace(at, close - at, signature);
    const std::string words = std::to_string(std::max(1u, maxV * g.outputStride)), region = std::to_string(2 * maxV);
    const std::string outputArray = "uint wmgl_gs_out[1];", indexArray = "uint wmgl_gs_indices[1];";
    if (kernel.find(outputArray) == std::string::npos || kernel.find(indexArray) == std::string::npos) return mesh;
    replaceAll(kernel, outputArray, "uint wmgl_gs_out[" + words + "];");
    replaceAll(kernel, indexArray, "uint wmgl_gs_indices[" + region + "];");
    replaceAll(kernel, "device wmgl_GsOutput&", "thread wmgl_GsOutput&");
    replaceAll(kernel, "device wmgl_GsIndices&", "thread wmgl_GsIndices&");
    const std::string inputWords = std::to_string(std::max(1u, static_cast<uint32_t>(g.verticesIn) * g.inputStride));
    if (vertex) {
        const std::string inputArray = "uint wmgl_gs_in[1];";
        if (kernel.find(inputArray) == std::string::npos) return mesh;
        replaceAll(kernel, inputArray, "uint wmgl_gs_in[" + inputWords + "];");
        replaceAll(kernel, "device wmgl_GsInput&", "thread wmgl_GsInput&");
    }

    // ---- the pass-through: a function of a record's index, in a namespace
    // of its own (it declares the helper types the kernel declares).
    const std::regex passHeadPattern("vertex (\\w+) " + passthroughEntry + "\\(");
    std::smatch found;
    if (!std::regex_search(pass, found, passHeadPattern)) return mesh;
    const std::string vertexType = found[1];
    if (vertexType == "void") return mesh;
    if (!parameters(pass, found.str(), passParameters, at, close)) return mesh;
    signature = "static " + vertexType + " wmgl_gs_vertex(";
    for (size_t i = 0; i < passParameters.size(); ++i) signature += (i ? ", " : "") + passParameters[i].declaration;
    pass.replace(at, close - at, signature);
    const std::string vertexArray = "uint wmgl_gs_v[1];";
    if (pass.find(vertexArray) == std::string::npos) return mesh;
    replaceAll(pass, vertexArray, "uint wmgl_gs_v[" + words + "];");
    replaceAll(pass, "device wmgl_GsVertices&", "thread wmgl_GsVertices&");
    if (!points) {
        // Only a mesh of points has a point size.
        pass = std::regex_replace(pass, std::regex("\\n\\s*float gl_PointSize \\[\\[point_size\\]\\];"), "");
        pass = std::regex_replace(pass, std::regex("out\\.gl_PointSize = [^;]*;"), "");
        if (pass.find("gl_PointSize") != std::string::npos) return mesh;
    }

    // ---- the mesh function's parameters and the two calls.
    // One thread per input primitive; `threads` of them share a mesh.
    // A first guess at what fits: a vertex takes about 16 bytes for every
    // vector the record holds.
    const uint32_t fit = 32768u / (maxV * (g.outputStride * 8u + 32u) + maxP * 12u + 1u);
    mesh.threads = std::max(1u, std::min({maxThreads, fit, 256u / maxV, 512u / maxP}));
    const std::string threads = std::to_string(mesh.threads);
    std::string arguments, kernelCall, control;
    for (const Parameter& p : kernelParameters) {
        const bool output = p.declaration.find("wmgl_GsOutput") != std::string::npos;
        const bool indices = p.declaration.find("wmgl_GsIndices") != std::string::npos;
        if (p.declaration.find("wmgl_GsControl") != std::string::npos) control = p.name;
        kernelCall += kernelCall.empty() ? "" : ", ";
        if (vertex && p.declaration.find("wmgl_GsInput") != std::string::npos) {
            kernelCall += "wmgl_inputs";
        } else if (output) {
            kernelCall += "wmgl_records";
        } else if (indices) {
            kernelCall += "wmgl_order";
        } else if (p.attribute == "thread_position_in_grid") {
            kernelCall += p.declaration.rfind("uint3", 0) == 0 ? "uint3(wmgl_primitive, 0u, 0u)" : "wmgl_primitive";
        } else if (p.attribute.empty()) {
            return mesh;
        } else {
            arguments += ", " + p.declaration + " [[" + p.attribute + "]]";
            kernelCall += p.name;
        }
    }
    if (control.empty()) return mesh;
    std::string vertexCall;
    for (const Parameter& p : passParameters) {
        vertexCall += vertexCall.empty() ? "" : ", ";
        if (p.declaration.find("wmgl_GsVertices") != std::string::npos) {
            vertexCall += "*(thread wmgl_p::wmgl_GsVertices*)&wmgl_records";
            continue;
        }
        if (p.attribute == "vertex_id") {
            vertexCall += "wmgl_i";
            continue;
        }
        // A buffer: "<space> <Type>& name". The kernel's parameter of the
        // same slot is the same memory, under the kernel's type.
        static const std::regex buffer("^(constant|device|const device) (\\w+)& (\\w+)$");
        std::smatch m;
        if (p.attribute.rfind("buffer(", 0) != 0 || !std::regex_match(p.declaration, m, buffer)) return mesh;
        const std::string type = m.str(1) + " wmgl_p::" + m.str(2);
        const auto shared = std::find_if(kernelParameters.begin(), kernelParameters.end(),
                                         [&](const Parameter& k) { return k.attribute == p.attribute; });
        if (shared != kernelParameters.end()) {
            vertexCall += "*(" + type + "*)&" + shared->name;
        } else {
            arguments += ", " + type + "& wmgl_p_" + p.name + " [[" + p.attribute + "]]";
            vertexCall += "wmgl_p_" + p.name;
        }
    }

    // ---- the vertex stage: a function of one vertex, its record written to
    // the thread's inputs, and the statements that fetch its attributes.
    std::string vertexStage, vertexLoop;
    if (vertex) {
        std::string call, inputType, fetch;
        const auto shared = [&](const std::string& attribute) -> std::string {
            for (const Parameter& k : kernelParameters)
                if (k.attribute == attribute) return k.name;
            for (const Parameter& q : passParameters)
                if (q.attribute == attribute && arguments.find("wmgl_p_" + q.name + " [[") != std::string::npos) return "wmgl_p_" + q.name;
            return {};
        };
        if (!inlineVertex(*vertex, {&kernelParameters, &passParameters}, shared, "thread", inputWords,
                          "*(thread wmgl_v::wmgl_XfbData0*)&wmgl_inputs", arguments, mesh, vertexStage, inputType, fetch, call))
            return mesh;
        const std::string n = std::to_string(g.verticesIn), stride = std::to_string(g.inputStride);
        vertexLoop = "    wmgl_GsInput wmgl_inputs;\n"
                     "    if (wmgl_primitive < " + control + ".wmgl_gs_prim_count) {\n"
                     "    wmgl_v::wmgl_XfbControl wmgl_capture = {};\n"
                     "    wmgl_capture.wmgl_xfb_active = 2u;\n    wmgl_capture.wmgl_xfb_limit = 0xFFFFFFFFu;\n"
                     "    wmgl_capture.wmgl_xfb_stride[0] = " + stride + "u;\n"
                     "    const uint wmgl_instance = " + control + ".wmgl_gs_list[0];\n"
                     "    for (uint wmgl_k = 0u; wmgl_k < " + n + "u; ++wmgl_k) {\n"
                     "        const uint wmgl_vid = " + control + ".wmgl_gs_list[1u + wmgl_primitive * " + n + "u + wmgl_k];\n"
                     "        wmgl_capture.wmgl_xfb_base[0] = (wmgl_k - wmgl_vid) * " + stride + "u;\n";
        if (!inputType.empty()) vertexLoop += "        wmgl_v::" + inputType + " wmgl_in = {};\n" + fetch;
        vertexLoop += "        wmgl_v::wmgl_vs(" + call + ");\n    }\n    }\n";
    }

    const std::string maxVS = std::to_string(maxV), maxPS = std::to_string(maxP);
    const char* topology = points ? "point" : lines ? "line" : "triangle";
    std::string m;
    m += "#pragma clang diagnostic ignored \"-Wmissing-prototypes\"\n#pragma clang diagnostic ignored \"-Wmissing-braces\"\n"
         "#pragma clang diagnostic ignored \"-Wunused-variable\"\n\n#include <metal_stdlib>\n#include <simd/simd.h>\n"
         "#include <metal_atomic>\n\nusing namespace metal;\n";
    m += kernel;
    m += vertexStage;
    m += "\nnamespace wmgl_p {\n" + pass + "\n}  // namespace wmgl_p\n\n";
    m += "using wmgl_GsMesh = metal::mesh<wmgl_p::" + vertexType + ", void, " + std::to_string(mesh.threads * maxV) + ", " +
         std::to_string(mesh.threads * maxP) + ", metal::topology::" + topology + ">;\n\n";
    m += "[[mesh]] void wmgl_gs_mesh(wmgl_GsMesh wmgl_mesh, uint3 wmgl_group [[threadgroup_position_in_grid]], "
         "uint wmgl_thread [[thread_index_in_threadgroup]]" + arguments + ")\n{\n";
    if (mesh.threads > 1) m += "    threadgroup uint wmgl_counts[" + threads + "];\n";
    // Each thread counts what its primitive emitted; the threads of a group
    // then share the mesh without gaps, in thread order (the order of the
    // input primitives).
    const bool shared = mesh.threads > 1;
    const int corners = points ? 1 : lines ? 2 : 3;
    m += "    const uint wmgl_primitive = wmgl_group.x * " + threads + "u + wmgl_thread;\n"
         "    wmgl_GsOutput wmgl_records;\n    wmgl_GsIndices wmgl_order;\n" + vertexLoop +
         "    for (uint wmgl_c = 0u; wmgl_c < " + region + "u; ++wmgl_c) wmgl_order.wmgl_gs_indices[wmgl_c] = 0xFFFFFFFFu;\n"
         "    wmgl_gs_kernel(" + kernelCall + ");\n"
         "    const bool wmgl_first = (" + control + ".wmgl_gs_flags & 4u) != 0u;\n"
         "    uint wmgl_np = 0u, wmgl_nv = 0u, wmgl_run = 0u;\n"
         "    for (uint wmgl_c = 0u; wmgl_c < " + region + "u; ++wmgl_c) {\n"
         "        const uint wmgl_s = wmgl_order.wmgl_gs_indices[wmgl_c];\n"
         "        if (wmgl_s >= " + maxVS + "u) { wmgl_run = 0u; continue; }\n"
         "        wmgl_nv = max(wmgl_nv, wmgl_s + 1u);\n"
         "        if (++wmgl_run >= " + std::to_string(corners) + "u) ++wmgl_np;\n    }\n"
         "    wmgl_np = min(wmgl_np, " + maxPS + "u);\n";
    if (shared) {
        m += "    wmgl_counts[wmgl_thread] = wmgl_nv | (wmgl_np << 16u);\n"
             "    threadgroup_barrier(mem_flags::mem_threadgroup);\n"
             "    uint wmgl_vbase = 0u, wmgl_pbase = 0u, wmgl_total = 0u;\n"
             "    for (uint wmgl_t = 0u; wmgl_t < " + threads + "u; ++wmgl_t) {\n"
             "        const uint wmgl_n = wmgl_counts[wmgl_t];\n"
             "        if (wmgl_t < wmgl_thread) { wmgl_vbase += wmgl_n & 0xFFFFu; wmgl_pbase += wmgl_n >> 16u; }\n"
             "        wmgl_total += wmgl_n >> 16u;\n    }\n"
             "    if (wmgl_thread == 0u) wmgl_mesh.set_primitive_count(wmgl_total);\n";
    } else {
        m += "    const uint wmgl_vbase = 0u, wmgl_pbase = 0u;\n    wmgl_mesh.set_primitive_count(wmgl_np);\n";
    }
    m += "    uint wmgl_a = 0u, wmgl_b = 0u, wmgl_q = 0u;\n    wmgl_run = 0u;\n"
         "    for (uint wmgl_c = 0u; wmgl_c < " + region + "u && wmgl_q < wmgl_np; ++wmgl_c) {\n"
         "        const uint wmgl_s = wmgl_order.wmgl_gs_indices[wmgl_c];\n"
         "        if (wmgl_s >= " + maxVS + "u) { wmgl_run = 0u; continue; }\n"
         "        const uint wmgl_v = wmgl_vbase + wmgl_s;\n"
         "        ++wmgl_run;\n";
    if (points) {
        m += "        wmgl_mesh.set_index(wmgl_pbase + wmgl_q, wmgl_v);\n        ++wmgl_q;\n";
    } else if (lines) {
        m += "        if (wmgl_run >= 2u) {\n"
             "            wmgl_mesh.set_index((wmgl_pbase + wmgl_q) * 2u, wmgl_first ? wmgl_b : wmgl_v);\n"
             "            wmgl_mesh.set_index((wmgl_pbase + wmgl_q) * 2u + 1u, wmgl_first ? wmgl_v : wmgl_b);\n"
             "            ++wmgl_q;\n        }\n";
    } else {
        // Strip triangle k is (k, k+1, k+2), or (k+1, k, k+2) for odd k: listed
        // from its provoking vertex, the last one in GL unless told otherwise.
        m += "        if (wmgl_run >= 3u) {\n"
             "            const bool wmgl_odd = ((wmgl_run - 3u) & 1u) != 0u;\n"
             "            const uint wmgl_i0 = wmgl_first ? wmgl_a : wmgl_v;\n"
             "            const uint wmgl_i1 = wmgl_first ? (wmgl_odd ? wmgl_v : wmgl_b) : (wmgl_odd ? wmgl_b : wmgl_a);\n"
             "            const uint wmgl_i2 = wmgl_first ? (wmgl_odd ? wmgl_b : wmgl_v) : (wmgl_odd ? wmgl_a : wmgl_b);\n"
             "            wmgl_mesh.set_index((wmgl_pbase + wmgl_q) * 3u, wmgl_i0);\n"
             "            wmgl_mesh.set_index((wmgl_pbase + wmgl_q) * 3u + 1u, wmgl_i1);\n"
             "            wmgl_mesh.set_index((wmgl_pbase + wmgl_q) * 3u + 2u, wmgl_i2);\n"
             "            ++wmgl_q;\n        }\n";
    }
    m += "        wmgl_a = wmgl_b;\n        wmgl_b = wmgl_v;\n    }\n";
    m += "    for (uint wmgl_i = 0u; wmgl_i < wmgl_nv; ++wmgl_i)\n"
         "        wmgl_mesh.set_vertex(wmgl_vbase + wmgl_i, wmgl_p::wmgl_gs_vertex(" + vertexCall + "));\n";
    m += "}\n";
    mesh.msl = m;
    mesh.entryPoint = "wmgl_gs_mesh";
    return mesh;
}

GeometryMesh tessControlWithVertex(const std::string& kernelMsl, const std::string& kernelEntry, const GeometryMeshVertex& vertex,
                                   uint32_t inputStride, uint32_t patchVertices, uint32_t verticesOut, uint32_t patchesPerGroup) {
    GeometryMesh out;
    std::fill(std::begin(out.vertexBuffer), std::end(out.vertexBuffer), int8_t{-1});
    std::fill(std::begin(out.vertexTexture), std::end(out.vertexTexture), int8_t{-1});
    std::fill(std::begin(out.vertexSampler), std::end(out.vertexSampler), int8_t{-1});
    std::fill(std::begin(out.layoutBuffer), std::end(out.layoutBuffer), int8_t{-1});
    const std::string anchor = "using namespace metal;\n";
    const size_t split = kernelMsl.find(anchor);
    const uint64_t words = uint64_t{patchesPerGroup} * patchVertices * inputStride;
    // The inputs share the threadgroup's memory with the control shader's outputs.
    if (split == std::string::npos || !words || words * 4 > 12288 || !verticesOut) return out;
    const std::string head = kernelMsl.substr(0, split + anchor.size());
    std::string kernel = kernelMsl.substr(split + anchor.size());
    std::vector<Parameter> kernelParameters;
    size_t at = 0, close = 0;
    if (!parameters(kernel, "kernel void " + kernelEntry + "(", kernelParameters, at, close)) return out;
    std::string inputs, control, local, group, signature = "kernel void " + kernelEntry + "(";
    bool first = true;
    for (const Parameter& p : kernelParameters) {
        if (p.declaration.find("wmgl_TcsInput") != std::string::npos) {
            inputs = p.name;
            continue;
        }
        if (p.declaration.find("wmgl_TcsControl") != std::string::npos) control = p.name;
        const bool vector = p.declaration.rfind("uint3", 0) == 0;
        if (p.attribute == "thread_position_in_threadgroup") local = p.name + (vector ? ".x" : "");
        if (p.attribute == "threadgroup_position_in_grid") group = p.name + (vector ? ".x" : "");
        signature += (first ? "" : ", ") + p.declaration + (p.attribute.empty() ? "" : " [[" + p.attribute + "]]");
        first = false;
    }
    if (inputs.empty() || control.empty() || local.empty() || group.empty()) return out;
    const std::string inputWords = std::to_string(words);
    const std::string inputArray = "uint wmgl_tcs_in[1];";
    if (kernel.find(inputArray) == std::string::npos) return out;
    std::string arguments, stage, inputType, fetch, call;
    const auto shared = [&](const std::string& attribute) -> std::string {
        for (const Parameter& k : kernelParameters)
            if (k.attribute == attribute) return k.name;
        return {};
    };
    if (!inlineVertex(vertex, {&kernelParameters}, shared, "threadgroup", inputWords,
                      "*(threadgroup wmgl_v::wmgl_XfbData0*)&" + inputs, arguments, out, stage, inputType, fetch, call))
        return out;
    const size_t open = kernel.find('{', close);
    if (open == std::string::npos) return out;
    const std::string n = std::to_string(verticesOut), pv = std::to_string(patchVertices), stride = std::to_string(inputStride);
    std::string prologue = "\n    threadgroup wmgl_TcsInput " + inputs + ";\n    {\n"
                           "        const uint wmgl_vlp = " + local + " / " + n + "u, wmgl_vinv = " + local + " % " + n + "u;\n"
                           // (Threads of patches past the count shade the last patch, as the kernel has them load it.)
                           "        const uint wmgl_vpatch = min(" + group + " * " + std::to_string(patchesPerGroup) + "u + wmgl_vlp, max(" +
                           control + ".wmgl_tcs_patch_count, 1u) - 1u);\n"
                           "        const device uint* wmgl_words = (const device uint*)&" + control + ";\n"
                           "        const uint wmgl_instance = wmgl_words[4];\n"
                           "        wmgl_v::wmgl_XfbControl wmgl_capture = {};\n"
                           "        wmgl_capture.wmgl_xfb_active = 2u;\n        wmgl_capture.wmgl_xfb_limit = 0xFFFFFFFFu;\n"
                           "        wmgl_capture.wmgl_xfb_stride[0] = " + stride + "u;\n"
                           "        for (uint wmgl_k = wmgl_vinv; wmgl_k < " + pv + "u; wmgl_k += " + n + "u) {\n"
                           "        const uint wmgl_vid = wmgl_words[5u + wmgl_vpatch * " + pv + "u + wmgl_k];\n"
                           "        wmgl_capture.wmgl_xfb_base[0] = (wmgl_vlp * " + pv + "u + wmgl_k - wmgl_vid) * " + stride + "u;\n";
    if (!inputType.empty()) prologue += "        wmgl_v::" + inputType + " wmgl_in = {};\n" + fetch;
    prologue += "        wmgl_v::wmgl_vs(" + call + ");\n        }\n    }\n"
                "    threadgroup_barrier(mem_flags::mem_threadgroup);\n";
    kernel.insert(open + 1, prologue);
    kernel.replace(at, close - at, signature + arguments);
    replaceAll(kernel, inputArray, "uint wmgl_tcs_in[" + inputWords + "];");
    replaceAll(kernel, "device wmgl_TcsInput&", "threadgroup wmgl_TcsInput&");
    out.msl = head + stage + kernel;
    out.entryPoint = kernelEntry;
    return out;
}

}  // namespace wmgl::shader
