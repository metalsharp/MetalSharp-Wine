#include "core/shader/spirv_passes.h"

#define SPV_ENABLE_UTILITY_CODE
#include <spirv.hpp>

#include <algorithm>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <unordered_map>

namespace wmgl::shader {
namespace {

constexpr uint32_t kOpTypeVector = 23, kOpConstantComposite = 44, kOpCompositeConstruct = 80,
                   kOpCompositeExtract = 81, kOpImageGather = 96, kOpImageDrefGather = 97;
// Image operand masks, in operand order.
constexpr uint32_t kBias = 0x1, kLod = 0x2, kGrad = 0x4, kConstOffset = 0x8, kOffset = 0x10, kConstOffsets = 0x20;

uint32_t operandWords(uint32_t bit) { return bit == kGrad ? 2 : 1; }

}  // namespace

std::vector<uint32_t> lowerGatherOffsets(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    std::map<uint32_t, uint32_t> vectorComponent;              // vector type -> component type
    std::map<uint32_t, std::vector<uint32_t>> composites;     // constant composite -> constituents
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> sparseResults;  // struct type -> (residency code type, texel type)
    auto gathers = [](uint32_t op) {
        return op == kOpImageGather || op == kOpImageDrefGather || op == spv::OpImageSparseGather || op == spv::OpImageSparseDrefGather;
    };
    bool found = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        if (op == kOpTypeVector && count >= 4) vectorComponent[spirv[i + 1]] = spirv[i + 2];
        if (op == kOpConstantComposite && count >= 3)
            composites[spirv[i + 2]].assign(spirv.begin() + static_cast<long>(i) + 3, spirv.begin() + static_cast<long>(i + count));
        if (op == spv::OpTypeStruct && count == 4) sparseResults[spirv[i + 1]] = {spirv[i + 2], spirv[i + 3]};
        if (gathers(op) && count > 7 && (spirv[i + 6] & kConstOffsets)) found = true;
        i += count;
    }
    if (!found) return spirv;
    uint32_t bound = spirv[3];
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + 5);
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        const bool gather = gathers(op) && count > 7 && (spirv[i + 6] & kConstOffsets);
        auto offsets = composites.end();
        uint32_t mask = 0;
        size_t offsetsAt = 0;
        if (gather) {
            mask = spirv[i + 6];
            offsetsAt = i + 7;
            for (uint32_t bit = 1; bit < kConstOffsets; bit <<= 1)
                if (mask & bit) offsetsAt += operandWords(bit);
            if (offsetsAt < i + count) offsets = composites.find(spirv[offsetsAt]);
        }
        // A sparse gather's result: the residency code and the texels.
        const auto sparse = gather && op != kOpImageGather && op != kOpImageDrefGather ? sparseResults.find(spirv[i + 1]) : sparseResults.end();
        const bool isSparse = sparse != sparseResults.end();
        auto component = gather ? vectorComponent.find(isSparse ? sparse->second.second : spirv[i + 1]) : vectorComponent.end();
        if (!gather || offsets == composites.end() || offsets->second.size() != 4 || component == vectorComponent.end() ||
            (mask & (kConstOffset | kOffset))) {
            out.insert(out.end(), spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
            i += count;
            continue;
        }
        const uint32_t resultType = spirv[i + 1], result = spirv[i + 2];
        uint32_t texels[4], code = 0;
        for (int k = 0; k < 4; ++k) {
            // The same gather with operand ConstOffset (offsets[k]) in place of ConstOffsets.
            const uint32_t newMask = (mask & ~kConstOffsets) | kConstOffset;
            std::vector<uint32_t> words(spirv.begin() + static_cast<long>(i) + 1, spirv.begin() + static_cast<long>(i) + 6);
            const uint32_t gathered = bound++;
            words[1] = gathered;
            words.push_back(newMask);
            size_t at = i + 7;
            for (uint32_t bit = 1; bit != 0 && at <= i + count; bit <<= 1) {
                if (bit == kConstOffset) words.push_back(offsets->second[static_cast<size_t>(k)]);
                if (!(mask & bit)) continue;
                const uint32_t n = operandWords(bit);
                if (bit != kConstOffsets) words.insert(words.end(), spirv.begin() + static_cast<long>(at), spirv.begin() + static_cast<long>(at + n));
                at += n;
                if (at >= i + count) break;
            }
            out.push_back((static_cast<uint32_t>(words.size() + 1) << 16) | op);
            out.insert(out.end(), words.begin(), words.end());
            texels[k] = bound++;
            if (!isSparse) {
                out.insert(out.end(), {(5u << 16) | kOpCompositeExtract, component->second, texels[k], gathered, 3u});
                continue;
            }
            out.insert(out.end(), {(6u << 16) | kOpCompositeExtract, component->second, texels[k], gathered, 1u, 3u});
            const uint32_t codeType = sparse->second.first, one = bound++, both = bound++;
            out.insert(out.end(), {(5u << 16) | kOpCompositeExtract, codeType, one, gathered, 0u});
            if (k) out.insert(out.end(), {(5u << 16) | spv::OpBitwiseAnd, codeType, both, code, one});
            code = k ? both : one;
        }
        const uint32_t all = isSparse ? bound++ : result;
        out.insert(out.end(), {(7u << 16) | kOpCompositeConstruct, isSparse ? sparse->second.second : resultType, all, texels[0],
                               texels[1], texels[2], texels[3]});
        if (isSparse) out.insert(out.end(), {(5u << 16) | kOpCompositeConstruct, resultType, result, code, all});
        i += count;
    }
    out[3] = bound;
    return out;
}

std::vector<uint32_t> addResidencyImages(std::vector<uint32_t> spirv, ResidencyImages& out) {
    if (spirv.size() < 5) return spirv;
    const auto sparse = [](uint32_t op) {
        return (op >= spv::OpImageSparseSampleImplicitLod && op <= spv::OpImageSparseDrefGather) || op == spv::OpImageSparseRead;
    };
    std::unordered_map<uint32_t, size_t> at;  // id -> the types, variables and image loads defining it
    size_t firstFunction = 0;
    uint32_t floatType = 0;
    bool found = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        if (op == spv::OpFunction && !firstFunction) firstFunction = i;
        if (op >= spv::OpTypeVoid && op <= spv::OpTypeForwardPointer && count >= 2) at[spirv[i + 1]] = i;
        if (op == spv::OpTypeFloat && count >= 3 && spirv[i + 2] == 32) floatType = spirv[i + 1];
        if ((op == spv::OpVariable || op == spv::OpLoad || op == spv::OpImage || op == spv::OpAccessChain ||
             op == spv::OpInBoundsAccessChain) && count >= 4)
            at[spirv[i + 2]] = i;
        found = found || sparse(op);
        i += count;
    }
    if (!found || !firstFunction) return spirv;
    const auto is = [&](uint32_t id, uint32_t op) {
        auto it = at.find(id);
        return it != at.end() && (spirv[it->second] & 0xffff) == op;
    };
    uint32_t bound = spirv[3];
    std::vector<uint32_t> declarations;
    const auto declare = [&](std::vector<uint32_t> words) {
        words[0] |= static_cast<uint32_t>(words.size()) << 16;
        declarations.insert(declarations.end(), words.begin(), words.end());
    };
    struct Companion {
        uint32_t variable, image, pointer;  // the companion, its image type and the type of a pointer to that
    };
    std::unordered_map<uint32_t, Companion> companions;  // by the texture's variable
    const auto companion = [&](uint32_t variable) -> Companion {
        if (auto it = companions.find(variable); it != companions.end()) return it->second;
        // pointer to (an array of) (a sampled image of) an image
        uint32_t type = spirv[at[spirv[at[variable] + 1]] + 3], length = 0;
        if (is(type, spv::OpTypeArray)) {
            length = spirv[at[type] + 3];
            type = spirv[at[type] + 2];
        }
        if (is(type, spv::OpTypeSampledImage)) type = spirv[at[type] + 2];
        if (!is(type, spv::OpTypeImage)) return {};
        if (!floatType) declare({spv::OpTypeFloat, floatType = bound++, 32});
        const uint32_t* image = &spirv[at[type]];
        Companion c{0, bound++, bound++};
        declare({spv::OpTypeImage, c.image, floatType, image[3], 0, image[5], image[6], 1, spv::ImageFormatUnknown});
        declare({spv::OpTypePointer, c.pointer, spv::StorageClassUniformConstant, c.image});
        uint32_t pointer = c.pointer;
        if (length) {
            const uint32_t array = bound++;
            pointer = bound++;
            declare({spv::OpTypeArray, array, c.image, length});
            declare({spv::OpTypePointer, pointer, spv::StorageClassUniformConstant, array});
        }
        c.variable = bound++;
        declare({spv::OpVariable, pointer, c.variable, spv::StorageClassUniformConstant});
        out.variables[c.variable] = variable;
        return companions[variable] = c;
    };
    std::vector<uint32_t> body;
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (sparse(op) && count >= 5) {
            uint32_t image = spirv[i + 3];
            if (is(image, spv::OpImage)) image = spirv[at[image] + 3];
            const uint32_t pointer = is(image, spv::OpLoad) ? spirv[at[image] + 3] : 0;
            const bool element = is(pointer, spv::OpAccessChain) || is(pointer, spv::OpInBoundsAccessChain);
            const uint32_t variable = element ? spirv[at[pointer] + 3] : pointer;
            // (Not a function's parameter, nor a bindless handle.)
            if (const Companion c = is(variable, spv::OpVariable) ? companion(variable) : Companion{}; c.variable) {
                uint32_t from = c.variable;
                if (element) {
                    const size_t chain = at[pointer];
                    const uint32_t words = spirv[chain] >> 16;
                    from = bound++;
                    body.insert(body.end(), {words << 16 | spv::OpAccessChain, c.pointer, from, c.variable});
                    body.insert(body.end(), spirv.begin() + static_cast<long>(chain) + 4, spirv.begin() + static_cast<long>(chain + words));
                }
                const uint32_t loaded = bound++;
                body.insert(body.end(), {4u << 16 | spv::OpLoad, c.image, loaded, from});
                out.lookups[spirv[i + 2]] = loaded;
            }
        }
        body.insert(body.end(), spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
        i += count;
    }
    spirv.resize(firstFunction);
    spirv.insert(spirv.end(), declarations.begin(), declarations.end());
    spirv.insert(spirv.end(), body.begin(), body.end());
    spirv[3] = bound;
    return spirv;
}

std::vector<uint32_t> mergeAliasedVertexInputs(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    struct Scalar { uint32_t op, width, sign; };
    std::map<uint32_t, Scalar> scalars;                         // OpTypeFloat/OpTypeInt
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vectors;  // id -> (component, count)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> pointers; // id -> (storage, pointee)
    std::map<uint32_t, uint32_t> inputs;                        // Input variable -> pointer type
    std::map<uint32_t, uint32_t> locations;
    std::set<uint32_t> excluded;                                // built-ins, Component-decorated
    bool vertex = false;
    size_t firstFunction = 0;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        if (op == spv::OpEntryPoint && count >= 3 && spirv[i + 1] == spv::ExecutionModelVertex) vertex = true;
        if ((op == spv::OpTypeFloat && count == 3) || (op == spv::OpTypeInt && count == 4))
            scalars[spirv[i + 1]] = {op, spirv[i + 2], op == spv::OpTypeInt ? spirv[i + 3] : 0u};
        if (op == spv::OpTypeVector && count == 4) vectors[spirv[i + 1]] = {spirv[i + 2], spirv[i + 3]};
        if (op == spv::OpTypePointer && count == 4) pointers[spirv[i + 1]] = {spirv[i + 2], spirv[i + 3]};
        if (op == spv::OpVariable && count >= 4 && !firstFunction && spirv[i + 3] == spv::StorageClassInput)
            inputs[spirv[i + 2]] = spirv[i + 1];
        if (op == spv::OpDecorate && count >= 4 && spirv[i + 2] == spv::DecorationLocation) locations[spirv[i + 1]] = spirv[i + 3];
        if (op == spv::OpDecorate && count >= 3 &&
            (spirv[i + 2] == spv::DecorationBuiltIn || spirv[i + 2] == spv::DecorationComponent))
            excluded.insert(spirv[i + 1]);
        if (op == spv::OpFunction && !firstFunction) firstFunction = i;
        i += count;
    }
    if (!vertex || !firstFunction) return spirv;
    // (component type, count) of a scalar or vector input; count 0 for others.
    auto shape = [&](uint32_t variable) -> std::pair<uint32_t, uint32_t> {
        auto pointer = pointers.find(inputs[variable]);
        if (pointer == pointers.end()) return {0, 0};
        const uint32_t type = pointer->second.second;
        if (scalars.count(type)) return {type, 1};
        auto v = vectors.find(type);
        if (v != vectors.end() && scalars.count(v->second.first)) return v->second;
        return {0, 0};
    };
    std::map<uint32_t, std::vector<uint32_t>> byLocation;
    for (const auto& [variable, type] : inputs)
        if (!excluded.count(variable) && locations.count(variable)) byLocation[locations[variable]].push_back(variable);
    struct Alias { uint32_t keep, keepType, count; };
    std::map<uint32_t, Alias> aliases;  // aliased variable -> the variable it reads
    for (const auto& [location, variables] : byLocation) {
        if (variables.size() < 2) continue;
        uint32_t keep = 0, keepCount = 0, component = 0;
        bool mergeable = true;
        for (uint32_t variable : variables) {
            const auto [c, n] = shape(variable);
            if (!n || (component && c != component)) mergeable = false;
            component = c;
            if (n > keepCount) keep = variable, keepCount = n;
        }
        if (!mergeable) continue;
        for (uint32_t variable : variables)
            if (variable != keep) aliases[variable] = {keep, pointers[inputs[keep]].second, shape(variable).second};
    }
    if (aliases.empty()) return spirv;
    // Code may only load an alias or chain into its components.
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        for (uint32_t w = 1; w < count; ++w) {
            if (!aliases.count(spirv[i + w])) continue;
            const bool allowed = (op == spv::OpLoad && w == 3) ||
                                 ((op == spv::OpAccessChain || op == spv::OpInBoundsAccessChain) && w == 3);
            if (!allowed) return spirv;
        }
        i += count;
    }
    uint32_t bound = spirv[3];
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + 5);
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        const auto begin = spirv.begin() + static_cast<long>(i), end = begin + count;
        if (i < firstFunction) {
            if (op == spv::OpVariable && aliases.count(spirv[i + 2])) {
                i += count;
                continue;
            }
            if ((op == spv::OpDecorate || op == spv::OpName || op == spv::OpMemberName || op == spv::OpMemberDecorate) &&
                aliases.count(spirv[i + 1])) {
                i += count;
                continue;
            }
            if (op == spv::OpEntryPoint) {
                // The interface follows the name, a nul-terminated string.
                auto hasNul = [](uint32_t word) {
                    return !(word & 0xffu) || !(word & 0xff00u) || !(word & 0xff0000u) || !(word & 0xff000000u);
                };
                size_t w = 3;  // the word that ends the name
                while (w < count && !hasNul(spirv[i + w])) ++w;
                std::vector<uint32_t> words(begin + 1, begin + static_cast<long>(std::min<size_t>(w + 1, count)));
                for (size_t k = w + 1; k < count; ++k)
                    if (!aliases.count(spirv[i + k])) words.push_back(spirv[i + k]);
                out.push_back((static_cast<uint32_t>(words.size() + 1) << 16) | op);
                out.insert(out.end(), words.begin(), words.end());
                i += count;
                continue;
            }
            out.insert(out.end(), begin, end);
            i += count;
            continue;
        }
        auto alias = count >= 4 ? aliases.find(spirv[i + 3]) : aliases.end();
        if (alias == aliases.end()) {
            out.insert(out.end(), begin, end);
        } else if (op == spv::OpLoad) {
            // Load the kept input, then take the alias's components of it.
            const Alias& a = alias->second;
            const uint32_t type = spirv[i + 1], result = spirv[i + 2];
            const uint32_t loaded = type == a.keepType ? result : bound++;
            out.push_back((count << 16) | spv::OpLoad);
            out.insert(out.end(), {a.keepType, loaded, a.keep});
            out.insert(out.end(), begin + 4, end);
            if (loaded != result) {
                if (a.count == 1) {
                    out.insert(out.end(), {(5u << 16) | spv::OpCompositeExtract, type, result, loaded, 0u});
                } else {
                    out.push_back(((5u + a.count) << 16) | spv::OpVectorShuffle);
                    out.insert(out.end(), {type, result, loaded, loaded});
                    for (uint32_t c = 0; c < a.count; ++c) out.push_back(c);
                }
            }
        } else {
            // An access chain into the alias's components chains into the kept input's.
            const size_t start = out.size();
            out.insert(out.end(), begin, end);
            out[start + 3] = alias->second.keep;
        }
        i += count;
    }
    out[3] = bound;
    return out;
}

namespace {

constexpr uint32_t kOpTypeInt = 21, kOpTypeImage = 25, kOpConstant = 43, kOpFunction = 54, kOpLoad = 61,
                   kOpVectorShuffle = 79, kOpImageQuerySize = 104, kOpSDiv = 135;
constexpr uint32_t kDim2D = 1, kDimCube = 3;

}  // namespace

std::vector<uint32_t> cubeStorageImagesAs2DArrays(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    // Storage cube image types (Sampled = 2) and whether each is a cube array.
    std::map<uint32_t, bool> cubes;
    std::map<uint32_t, uint32_t> vectorType;  // component << 8 | count -> vector type
    std::map<uint32_t, uint32_t> loadType;    // OpLoad result -> its type
    uint32_t signedInt = 0, six = 0;
    size_t firstFunction = 0;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        if (op == kOpTypeImage && count >= 9 && spirv[i + 3] == kDimCube && spirv[i + 7] == 2) cubes[spirv[i + 1]] = spirv[i + 5] != 0;
        if (op == kOpTypeInt && count >= 4 && spirv[i + 2] == 32 && spirv[i + 3] == 1) signedInt = spirv[i + 1];
        if (op == kOpTypeVector && count >= 4) vectorType[(spirv[i + 2] << 8) | spirv[i + 3]] = spirv[i + 1];
        if (op == kOpConstant && count == 4 && signedInt && spirv[i + 1] == signedInt && spirv[i + 3] == 6) six = spirv[i + 2];
        // (Images are loaded, or made from bindless handles: lowerBindlessHandles.)
        if ((op == kOpLoad || op == spv::OpConvertUToImageNV) && count >= 4) loadType[spirv[i + 2]] = spirv[i + 1];
        if (op == kOpFunction && !firstFunction) firstFunction = i;
        i += count;
    }
    if (cubes.empty() || !firstFunction) return spirv;
    // The image types become 2D arrays.
    for (size_t i = 5; i < firstFunction;) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (op == kOpTypeImage && cubes.count(spirv[i + 1])) {
            spirv[i + 3] = kDim2D;
            spirv[i + 5] = 1;
        }
        i += count;
    }
    auto queried = [&](size_t i) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (op != kOpImageQuerySize || count != 4) return cubes.end();
        auto load = loadType.find(spirv[i + 3]);
        return load == loadType.end() ? cubes.end() : cubes.find(load->second);
    };
    bool sizes = false, arraySizes = false;
    for (size_t i = firstFunction; i < spirv.size(); i += spirv[i] >> 16)
        if (auto cube = queried(i); cube != cubes.end()) (cube->second ? arraySizes : sizes) = true;
    if (!sizes && !arraySizes) return spirv;
    if (!signedInt) return spirv;  // imageSize returns ivecN, so the type exists
    uint32_t bound = spirv[3];
    std::vector<uint32_t> declarations;
    uint32_t ivec3 = vectorType.count((signedInt << 8) | 3) ? vectorType[(signedInt << 8) | 3] : 0;
    if (!ivec3) {
        ivec3 = bound++;
        declarations.insert(declarations.end(), {(4u << 16) | kOpTypeVector, ivec3, signedInt, 3u});
    }
    if (arraySizes && !six) {
        six = bound++;
        declarations.insert(declarations.end(), {(4u << 16) | kOpConstant, signedInt, six, 6u});
    }
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + static_cast<long>(firstFunction));
    out.insert(out.end(), declarations.begin(), declarations.end());
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16;
        auto cube = queried(i);
        if (cube == cubes.end()) {
            out.insert(out.end(), spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
            i += count;
            continue;
        }
        const uint32_t resultType = spirv[i + 1], result = spirv[i + 2], image = spirv[i + 3];
        const uint32_t size = bound++;
        out.insert(out.end(), {(4u << 16) | kOpImageQuerySize, ivec3, size, image});
        if (!cube->second) {
            out.insert(out.end(), {(7u << 16) | kOpVectorShuffle, resultType, result, size, size, 0u, 1u});
        } else {
            // (w, h, layer-faces / 6).
            const uint32_t width = bound++, height = bound++, layers = bound++, cubesCount = bound++;
            out.insert(out.end(), {(5u << 16) | kOpCompositeExtract, signedInt, width, size, 0u});
            out.insert(out.end(), {(5u << 16) | kOpCompositeExtract, signedInt, height, size, 1u});
            out.insert(out.end(), {(5u << 16) | kOpCompositeExtract, signedInt, layers, size, 2u});
            out.insert(out.end(), {(5u << 16) | kOpSDiv, signedInt, cubesCount, layers, six});
            out.insert(out.end(), {(6u << 16) | kOpCompositeConstruct, resultType, result, width, height, cubesCount});
        }
        i += count;
    }
    out[3] = bound;
    return out;
}

// ------------------------------------------------- float image atomics

namespace {

// The r32f storage image variables whose texels float atomics
// (GL_NV_shader_atomic_float's imageAtomicAdd and imageAtomicExchange) use,
// directly or through an access chain into an array of them; empty if one is
// passed to a function (the pass leaves such a module alone).
std::string spirvString(const uint32_t* words, uint32_t count) {
    std::string s;
    for (uint32_t k = 0; k < count; ++k)
        for (int b = 0; b < 4; ++b) {
            const char c = static_cast<char>((words[k] >> (8 * b)) & 0xff);
            if (!c) return s;
            s += c;
        }
    return s;
}

// `named`: also the r32f image variables of these names (OpName), used by
// float atomics in other stages. `failed`: set when an image the pass would
// retype is passed to a function (the result is then empty).
std::set<uint32_t> floatAtomicImages(const std::vector<uint32_t>& spirv, std::map<uint32_t, uint32_t>* originOut = nullptr,
                                     const std::set<std::string>& named = {}, bool* failed = nullptr) {
    std::set<uint32_t> result;
    if (spirv.size() < 5) return result;
    std::map<uint32_t, std::string> names;
    std::map<uint32_t, std::vector<uint32_t>> types;  // image, array and pointer types
    std::map<uint32_t, uint32_t> floatTypes, pointers;  // float type -> width; pointer type -> pointee
    std::map<uint32_t, spv::StorageClass> pointerStorage;
    std::set<uint32_t> variables;
    std::map<uint32_t, uint32_t> origin;  // variable, access chain or load -> the variable
    std::set<uint32_t> called;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return {};
        const uint32_t* w = &spirv[i];
        if ((op == spv::OpTypeImage || op == spv::OpTypeArray || op == spv::OpTypeRuntimeArray) && count >= 3)
            types[w[1]].assign(w, w + count);
        switch (op) {
        case spv::OpName: if (count >= 3 && !named.empty()) names[w[1]] = spirvString(w + 2, count - 2); break;
        case spv::OpTypeFloat: if (count >= 3) floatTypes[w[1]] = w[2]; break;
        case spv::OpTypePointer:
            if (count >= 4) {
                pointers[w[1]] = w[3];
                pointerStorage[w[1]] = static_cast<spv::StorageClass>(w[2]);
            }
            break;
        case spv::OpVariable:
            if (count >= 4 && w[3] == spv::StorageClassUniformConstant) {
                variables.insert(w[2]);
                origin[w[2]] = w[2];
                // A variable of the names: an r32f image or (arrays of) them.
                if (auto name = names.find(w[2]); name != names.end() && named.count(name->second)) {
                    auto pointee = pointers.find(w[1]);
                    uint32_t type = pointee == pointers.end() ? 0 : pointee->second;
                    while (types.count(type) && (types[type][0] & 0xffff) != spv::OpTypeImage) type = types[type][2];
                    if (auto image = types.find(type); image != types.end() && image->second.size() >= 9 &&
                                                         floatTypes.count(image->second[2]) &&
                                                         floatTypes[image->second[2]] == 32 &&
                                                         image->second[8] == spv::ImageFormatR32f)
                        result.insert(w[2]);
                }
            }
            break;
        case spv::OpLoad: case spv::OpAccessChain: case spv::OpInBoundsAccessChain: case spv::OpCopyObject:
            if (count >= 4)
                if (auto it = origin.find(w[3]); it != origin.end()) origin[w[2]] = it->second;
            break;
        case spv::OpFunctionCall:
            for (uint32_t k = 4; k < count; ++k)
                if (origin.count(w[k])) called.insert(origin[w[k]]);
            break;
        case spv::OpImageTexelPointer:
            if (count >= 6) {
                auto pointee = pointers.find(w[1]);
                auto variable = origin.find(w[3]);
                if (pointee != pointers.end() && floatTypes.count(pointee->second) && floatTypes[pointee->second] == 32 &&
                    variable != origin.end())
                    result.insert(variable->second);
            }
            break;
        default: break;
        }
        i += count;
    }
    for (uint32_t v : called)
        if (result.count(v)) {
            if (failed) *failed = true;
            return {};
        }
    if (originOut) *originOut = origin;
    return result;
}

}  // namespace

std::set<uint32_t> floatAtomicImageVariables(const std::vector<uint32_t>& spirv, const std::set<std::string>& named) {
    return floatAtomicImages(spirv, nullptr, named);
}

std::set<std::string> floatAtomicImageNames(const std::vector<uint32_t>& spirv) {
    const std::set<uint32_t> images = floatAtomicImages(spirv);
    std::set<std::string> result;
    if (images.empty()) return result;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count) break;
        if (op == spv::OpName && count >= 3 && images.count(spirv[i + 1])) result.insert(spirvString(&spirv[i + 2], count - 2));
        i += count;
    }
    return result;
}

std::vector<uint32_t> retypeFloatAtomicImages(std::vector<uint32_t> spirv, const std::set<std::string>& named, bool* failed) {
    std::map<uint32_t, uint32_t> origin;
    const std::set<uint32_t> images = floatAtomicImages(spirv, &origin, named, failed);
    if (images.empty()) return spirv;
    auto fromImage = [&](uint32_t id) {
        auto it = origin.find(id);
        return it != origin.end() && images.count(it->second);
    };
    uint32_t bound = spirv[3];
    // The module's types, and what the retyped images need.
    std::map<uint32_t, std::vector<uint32_t>> typeWords;  // type id -> its instruction
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> vectors;  // vector type -> (component, count)
    uint32_t uintType = 0;
    std::set<uint32_t> pointerTypes, readCounts{4};  // pointer types of retyped ids; uint vector sizes reads need
    std::map<uint32_t, size_t> typeAt;  // type id -> its instruction's position
    size_t firstImage = spirv.size();   // the first retyped variable's position
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        const uint32_t* w = &spirv[i];
        if (op >= spv::OpTypeVoid && op <= spv::OpTypeForwardPointer && count >= 2) {
            typeWords[w[1]].assign(w, w + count);
            typeAt[w[1]] = i;
        }
        if (op == spv::OpVariable && count >= 3 && images.count(w[2])) firstImage = std::min(firstImage, i);
        if (op == spv::OpTypeInt && count >= 4 && w[2] == 32 && w[3] == 0 && !uintType) uintType = w[1];
        if (op == spv::OpTypeVector && count >= 4) vectors[w[1]] = {w[2], w[3]};
        if ((op == spv::OpVariable || op == spv::OpAccessChain || op == spv::OpInBoundsAccessChain || op == spv::OpCopyObject) &&
            count >= 4 && fromImage(w[2]))
            pointerTypes.insert(w[1]);
        if (op == spv::OpImageRead && count >= 5 && fromImage(w[3])) {
            auto shape = vectors.find(w[1]);
            if (shape == vectors.end()) return spirv;
            readCounts.insert(shape->second.second);
        }
        i += count;
    }
    // The declarations, placed before the first retyped variable: uint and
    // its vectors when the module has none, the texel pointer type, and per
    // pointer type: its image (uint texels, r32ui), arrays of it, and the
    // pointer to those.
    std::vector<uint32_t> declarations;
    auto declare = [&](std::vector<uint32_t> words) {
        words[0] = static_cast<uint32_t>(words.size()) << 16 | words[0];
        declarations.insert(declarations.end(), words.begin(), words.end());
    };
    // uint and its vectors the module declares after the first retyped
    // variable (where the declarations go) move up to them.
    std::set<uint32_t> moved;
    if (!uintType) {
        uintType = bound++;
        declare({spv::OpTypeInt, uintType, 32, 0});
    } else if (typeAt[uintType] > firstImage) {
        declare({spv::OpTypeInt, uintType, 32, 0});
        moved.insert(uintType);
    }
    std::map<uint32_t, uint32_t> uintVectors;  // component count -> uint vector type
    for (const auto& [vector, shape] : vectors)
        if (shape.first == uintType && !uintVectors.count(shape.second)) {
            uintVectors[shape.second] = vector;
            if (typeAt[vector] > firstImage) {
                declare({spv::OpTypeVector, vector, uintType, shape.second});
                moved.insert(vector);
            }
        }
    for (uint32_t n : readCounts)
        if (!uintVectors.count(n)) {
            uintVectors[n] = bound++;
            declare({spv::OpTypeVector, uintVectors[n], uintType, n});
        }
    const uint32_t texelPointer = bound++;
    declare({spv::OpTypePointer, texelPointer, spv::StorageClassImage, uintType});
    std::map<uint32_t, uint32_t> newType;  // image, array of images or pointer type -> its uint counterpart
    std::function<uint32_t(uint32_t)> retype = [&](uint32_t type) -> uint32_t {
        if (auto it = newType.find(type); it != newType.end()) return it->second;
        std::vector<uint32_t> words = typeWords[type];
        if (words.size() < 3) return 0;
        const uint32_t op = words[0] & 0xffff;
        if (op == spv::OpTypeImage && words.size() >= 9) {
            words[2] = uintType;
            words[8] = spv::ImageFormatR32ui;
        } else if (op == spv::OpTypeArray || op == spv::OpTypeRuntimeArray) {
            if (!(words[2] = retype(words[2]))) return 0;
        } else if (op == spv::OpTypePointer && words.size() >= 4) {
            if (!(words[3] = retype(words[3]))) return 0;
        } else {
            return 0;
        }
        words[0] &= 0xffff;
        words[1] = newType[type] = bound++;
        declare(words);
        return words[1];
    };
    for (uint32_t type : pointerTypes)
        if (!retype(type)) return spirv;
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + 5);
    bool declared = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        std::vector<uint32_t> w(spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
        i += count;
        if ((op == spv::OpTypeInt || op == spv::OpTypeVector) && count >= 2 && moved.count(w[1])) continue;
        if (op == spv::OpVariable && count >= 4 && images.count(w[2]) && !declared) {
            out.insert(out.end(), declarations.begin(), declarations.end());
            declared = true;
        }
        const bool derived = count >= 3 && fromImage(w[2]);
        if ((op == spv::OpVariable || op == spv::OpAccessChain || op == spv::OpInBoundsAccessChain || op == spv::OpCopyObject ||
             op == spv::OpLoad) && derived) {
            // The variable, a pointer into an array of the images, or an image loaded from one: the uint types.
            if (!newType.count(w[1])) return spirv;  // (every type was made above)
            w[1] = newType[w[1]];
        } else if (op == spv::OpImageTexelPointer && count >= 6 && fromImage(w[3])) {
            w[1] = texelPointer;
        } else if (op == spv::OpImageRead && count >= 5 && fromImage(w[3])) {
            // Read as uints, then the float texel's bits.
            const uint32_t floatType = w[1], result = w[2], raw = bound++;
            w[1] = uintVectors[vectors[floatType].second];
            w[2] = raw;
            out.insert(out.end(), w.begin(), w.end());
            out.insert(out.end(), {4u << 16 | spv::OpBitcast, floatType, result, raw});
            continue;
        } else if (op == spv::OpImageWrite && count >= 4 && fromImage(w[1])) {
            const uint32_t bits = bound++;
            out.insert(out.end(), {4u << 16 | spv::OpBitcast, uintVectors[4], bits, w[3]});
            w[3] = bits;
        }
        out.insert(out.end(), w.begin(), w.end());
    }
    if (!declared) return spirv;
    out[3] = bound;
    return out;
}

// ------------------------------------------------------ int64 varyings

std::vector<uint32_t> int64VaryingsAsWords(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    struct Ins {
        uint32_t op;
        std::vector<uint32_t> w;  // the operand words (without the opcode word)
    };
    std::vector<Ins> ins;
    bool any64 = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        ins.push_back({op, std::vector<uint32_t>(spirv.begin() + static_cast<long>(i + 1), spirv.begin() + static_cast<long>(i + count))});
        if (op == spv::OpTypeInt && count >= 4 && spirv[i + 2] == 64) any64 = true;
        i += count;
    }
    if (!any64) return spirv;
    uint32_t bound = spirv[3];
    std::map<uint32_t, Ins> types;
    std::map<uint32_t, uint32_t> constants;  // 32-bit integer constant -> value
    std::map<uint32_t, uint32_t> varType;    // global Input/Output variable -> pointee type
    std::map<uint32_t, uint32_t> varStorage;
    std::set<uint32_t> builtins;
    uint32_t model = ~0u, entry = 0, entryPoints = 0;
    size_t firstFunction = ins.size();
    for (size_t k = 0; k < ins.size(); ++k) {
        const Ins& in = ins[k];
        if (in.op == spv::OpFunction) {
            firstFunction = k;
            break;
        }
        if (in.op == spv::OpEntryPoint && in.w.size() >= 2) {
            model = in.w[0];
            entry = in.w[1];
            ++entryPoints;
        }
        if (in.op == spv::OpDecorate && in.w.size() >= 2 && in.w[1] == spv::DecorationBuiltIn) builtins.insert(in.w[0]);
        if (in.op == spv::OpMemberDecorate && in.w.size() >= 3 && in.w[2] == spv::DecorationBuiltIn) builtins.insert(in.w[0]);
        if (in.op >= spv::OpTypeVoid && in.op <= spv::OpTypeForwardPointer && !in.w.empty()) types[in.w[0]] = in;
        if (in.op == spv::OpConstant && in.w.size() == 3) constants[in.w[1]] = in.w[2];
        if (in.op == spv::OpVariable && in.w.size() >= 3 &&
            (in.w[2] == spv::StorageClassInput || in.w[2] == spv::StorageClassOutput)) {
            auto pointer = types.find(in.w[0]);
            if (pointer == types.end() || pointer->second.w.size() < 3) return spirv;
            varType[in.w[1]] = pointer->second.w[2];
            varStorage[in.w[1]] = in.w[2];
        }
    }
    if (entryPoints != 1 || (model != spv::ExecutionModelVertex && model != spv::ExecutionModelFragment)) return spirv;
    auto opOf = [&](uint32_t type) -> uint32_t {
        auto it = types.find(type);
        return it == types.end() ? 0 : it->second.op;
    };
    auto isInt64 = [&](uint32_t type) {
        auto it = types.find(type);
        return it != types.end() && it->second.op == spv::OpTypeInt && it->second.w[1] == 64;
    };
    std::function<bool(uint32_t)> contains = [&](uint32_t type) -> bool {
        auto it = types.find(type);
        if (it == types.end()) return false;
        const Ins& t = it->second;
        switch (t.op) {
        case spv::OpTypeInt: return t.w[1] == 64;
        case spv::OpTypeVector: case spv::OpTypeArray: case spv::OpTypeRuntimeArray: return contains(t.w[1]);
        case spv::OpTypeStruct:
            for (size_t m = 1; m < t.w.size(); ++m)
                if (contains(t.w[m])) return true;
            return false;
        default: return false;
        }
    };
    // The vertex outputs and fragment inputs (stage I/O, which Metal has no
    // 64-bit integers for) that hold 64-bit integers.
    std::vector<uint32_t> vars;
    for (const auto& [var, type] : varType) {
        const bool stageIo = (model == spv::ExecutionModelVertex && varStorage[var] == spv::StorageClassOutput) ||
                             (model == spv::ExecutionModelFragment && varStorage[var] == spv::StorageClassInput);
        if (stageIo && !builtins.count(var) && contains(type)) vars.push_back(var);
    }
    if (vars.empty()) return spirv;

    // New declarations, placed at the end of the global section.
    std::vector<Ins> decls;
    uint32_t uintType = 0;
    for (const auto& [id, t] : types)
        if (t.op == spv::OpTypeInt && t.w[1] == 32 && t.w[2] == 0) uintType = id;
    if (!uintType) {
        uintType = bound++;
        decls.push_back({spv::OpTypeInt, {uintType, 32, 0}});
        types[uintType] = decls.back();
    }
    auto vectorOf = [&](uint32_t component, uint32_t n) {
        for (const auto& [id, t] : types)
            if (t.op == spv::OpTypeVector && t.w[1] == component && t.w[2] == n) return id;
        const uint32_t id = bound++;
        decls.push_back({spv::OpTypeVector, {id, component, n}});
        types[id] = decls.back();
        return id;
    };
    auto uintConstant = [&](uint32_t value) {
        const uint32_t id = bound++;
        decls.push_back({spv::OpConstant, {uintType, id, value}});
        return id;
    };
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> arrays;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> arrayShape;  // array type -> (element, count)
    for (const auto& [id, t] : types)
        if (t.op == spv::OpTypeArray && constants.count(t.w[2])) arrayShape[id] = {t.w[1], constants[t.w[2]]};
    auto arrayOf = [&](uint32_t element, uint32_t count) {
        auto key = std::make_pair(element, count);
        if (auto it = arrays.find(key); it != arrays.end()) return it->second;
        const uint32_t id = bound++;
        decls.push_back({spv::OpTypeArray, {id, element, uintConstant(count)}});
        types[id] = decls.back();
        arrayShape[id] = key;
        return arrays[key] = id;
    };
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> pointers;
    auto pointerTo = [&](uint32_t storage, uint32_t type) {
        auto key = std::make_pair(storage, type);
        if (auto it = pointers.find(key); it != pointers.end()) return it->second;
        const uint32_t id = bound++;
        decls.push_back({spv::OpTypePointer, {id, storage, type}});
        types[id] = decls.back();
        return pointers[key] = id;
    };
    // Metal-passable types: an int64 as a uvec2, a 2-vector as a uvec4, a
    // 3- or 4-vector as two uvec4s (the two locations GL gives it), arrays
    // of those flattened, blocks member by member.
    bool ok = true;
    std::map<uint32_t, uint32_t> iface, newStructs;  // type -> its Metal-passable type; struct -> new struct
    std::function<uint32_t(uint32_t)> ifaceType = [&](uint32_t type) -> uint32_t {
        if (!contains(type)) return type;
        if (auto it = iface.find(type); it != iface.end()) return it->second;
        const Ins t = types[type];
        uint32_t result = 0;
        if (t.op == spv::OpTypeInt) {
            result = vectorOf(uintType, 2);
        } else if (t.op == spv::OpTypeVector) {
            result = t.w[2] == 2 ? vectorOf(uintType, 4) : arrayOf(vectorOf(uintType, 4), 2);
        } else if (t.op == spv::OpTypeArray && arrayShape.count(type)) {
            const uint32_t element = ifaceType(t.w[1]);
            auto inner = arrayShape.find(element);
            result = opOf(element) == spv::OpTypeArray && inner != arrayShape.end()
                         ? arrayOf(inner->second.first, inner->second.second * arrayShape[type].second)
                         : arrayOf(element, arrayShape[type].second);
        } else if (t.op == spv::OpTypeStruct) {
            Ins copy = t;
            for (size_t m = 1; m < copy.w.size(); ++m) {
                if (opOf(copy.w[m]) == spv::OpTypeStruct && contains(copy.w[m])) ok = false;  // nested structs
                copy.w[m] = ifaceType(copy.w[m]);
            }
            result = copy.w[0] = bound++;
            decls.push_back(copy);
            types[result] = copy;
            newStructs[type] = result;
        } else {
            ok = false;
            return type;
        }
        return iface[type] = result;
    };
    // Every type the conversions use, made now: they are declared before the functions.
    vectorOf(uintType, 2);
    vectorOf(uintType, 4);
    std::function<void(uint32_t)> prepare = [&](uint32_t type) {
        if (!contains(type)) return;
        ifaceType(type);
        const Ins t = types[type];
        if (t.op == spv::OpTypeVector && t.w[2] > 2) vectorOf(t.w[1], 2);
        if (t.op == spv::OpTypeArray) prepare(t.w[1]);
        if (t.op == spv::OpTypeStruct)
            for (size_t m = 1; m < t.w.size(); ++m) prepare(t.w[m]);
    };
    for (uint32_t var : vars) prepare(varType[var]);
    if (!ok) return spirv;

    auto emit = [&](std::vector<Ins>& out, uint32_t op, uint32_t type, std::vector<uint32_t> operands) {
        const uint32_t id = bound++;
        operands.insert(operands.begin(), {type, id});
        out.push_back({op, std::move(operands)});
        return id;
    };
    // An element whose Metal-passable type is an array (an int64 3- or
    // 4-vector's two uvec4s, or an inner array): its elements are the outer
    // array's, flattened.
    auto isArray = [&](uint32_t type) { return opOf(type) == spv::OpTypeArray && arrayShape.count(type); };
    std::function<uint32_t(std::vector<Ins>&, uint32_t, uint32_t)> pack = [&](std::vector<Ins>& out, uint32_t type,
                                                                              uint32_t value) -> uint32_t {
        if (!contains(type)) return value;
        const Ins t = types[type];
        const uint32_t uvec4 = vectorOf(uintType, 4), uvec2 = vectorOf(uintType, 2);
        if (t.op == spv::OpTypeInt) return emit(out, spv::OpBitcast, uvec2, {value});
        if (t.op == spv::OpTypeVector) {
            if (t.w[2] == 2) return emit(out, spv::OpBitcast, uvec4, {value});
            const uint32_t pair = vectorOf(t.w[1], 2);
            const uint32_t xy = emit(out, spv::OpVectorShuffle, pair, {value, value, 0, 1});
            const uint32_t first = emit(out, spv::OpBitcast, uvec4, {xy});
            uint32_t second;
            if (t.w[2] == 4) {
                second = emit(out, spv::OpBitcast, uvec4, {emit(out, spv::OpVectorShuffle, pair, {value, value, 2, 3})});
            } else {
                const uint32_t z = emit(out, spv::OpBitcast, uvec2, {emit(out, spv::OpCompositeExtract, t.w[1], {value, 2})});
                second = emit(out, spv::OpVectorShuffle, uvec4, {z, z, 0, 1, 0, 1});
            }
            return emit(out, spv::OpCompositeConstruct, iface[type], {first, second});
        }
        std::vector<uint32_t> parts;
        if (t.op == spv::OpTypeArray) {
            const uint32_t element = t.w[1], packed = ifaceType(element);
            for (uint32_t i = 0; i < arrayShape[type].second; ++i) {
                const uint32_t p = pack(out, element, emit(out, spv::OpCompositeExtract, element, {value, i}));
                if (isArray(packed) && contains(element)) {
                    for (uint32_t j = 0; j < arrayShape[packed].second; ++j)
                        parts.push_back(emit(out, spv::OpCompositeExtract, arrayShape[packed].first, {p, j}));
                } else {
                    parts.push_back(p);
                }
            }
        } else {  // a struct
            for (uint32_t m = 0; m + 1 < t.w.size(); ++m)
                parts.push_back(pack(out, t.w[m + 1], emit(out, spv::OpCompositeExtract, t.w[m + 1], {value, m})));
        }
        return emit(out, spv::OpCompositeConstruct, iface[type], parts);
    };
    std::function<uint32_t(std::vector<Ins>&, uint32_t, uint32_t)> unpack = [&](std::vector<Ins>& out, uint32_t type,
                                                                                uint32_t value) -> uint32_t {
        if (!contains(type)) return value;
        const Ins t = types[type];
        const uint32_t uvec4 = vectorOf(uintType, 4), uvec2 = vectorOf(uintType, 2);
        if (t.op == spv::OpTypeInt) return emit(out, spv::OpBitcast, type, {value});
        if (t.op == spv::OpTypeVector) {
            if (t.w[2] == 2) return emit(out, spv::OpBitcast, type, {value});
            const uint32_t pair = vectorOf(t.w[1], 2);
            const uint32_t xy = emit(out, spv::OpBitcast, pair, {emit(out, spv::OpCompositeExtract, uvec4, {value, 0})});
            const uint32_t second = emit(out, spv::OpCompositeExtract, uvec4, {value, 1});
            if (t.w[2] == 4) return emit(out, spv::OpCompositeConstruct, type, {xy, emit(out, spv::OpBitcast, pair, {second})});
            const uint32_t z = emit(out, spv::OpBitcast, t.w[1], {emit(out, spv::OpVectorShuffle, uvec2, {second, second, 0, 1})});
            return emit(out, spv::OpCompositeConstruct, type, {xy, z});
        }
        std::vector<uint32_t> parts;
        if (t.op == spv::OpTypeArray) {
            const uint32_t element = t.w[1], packed = ifaceType(element);
            const bool flattened = isArray(packed) && contains(element);
            for (uint32_t i = 0; i < arrayShape[type].second; ++i) {
                uint32_t p;
                if (flattened) {
                    const uint32_t n = arrayShape[packed].second;
                    std::vector<uint32_t> words;
                    for (uint32_t j = 0; j < n; ++j)
                        words.push_back(emit(out, spv::OpCompositeExtract, arrayShape[packed].first, {value, i * n + j}));
                    p = emit(out, spv::OpCompositeConstruct, packed, words);
                } else {
                    p = emit(out, spv::OpCompositeExtract, packed, {value, i});
                }
                parts.push_back(unpack(out, element, p));
            }
        } else {
            for (uint32_t m = 0; m + 1 < t.w.size(); ++m)
                parts.push_back(unpack(out, t.w[m + 1], emit(out, spv::OpCompositeExtract, ifaceType(t.w[m + 1]), {value, m})));
        }
        return emit(out, spv::OpCompositeConstruct, type, parts);
    };

    // The interface variables replacing them; the originals become private.
    for (uint32_t var : vars) {
        pointerTo(spv::StorageClassPrivate, varType[var]);
        pointerTo(varStorage[var], iface[varType[var]]);
    }
    std::map<uint32_t, uint32_t> replacement;
    for (uint32_t var : vars) replacement[var] = bound++;
    std::vector<Ins> globals;  // the variables, after the new types
    for (const Ins& in : ins)
        if (in.op == spv::OpVariable && in.w.size() >= 3 && replacement.count(in.w[1])) {
            Ins shadow = in;
            shadow.w[0] = pointerTo(spv::StorageClassPrivate, varType[in.w[1]]);
            shadow.w[2] = spv::StorageClassPrivate;
            globals.push_back(shadow);
            globals.push_back({spv::OpVariable, {pointerTo(in.w[2], iface[varType[in.w[1]]]), replacement[in.w[1]], in.w[2]}});
        }
    // Pointers into the private copies: private pointer types.
    std::set<uint32_t> derived(vars.begin(), vars.end());
    std::map<uint32_t, uint32_t> retypedPointer;  // result id -> new pointer type
    for (size_t k = firstFunction; k < ins.size(); ++k) {
        const Ins& in = ins[k];
        if ((in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain || in.op == spv::OpCopyObject) &&
            in.w.size() >= 3 && derived.count(in.w[2])) {
            auto pointer = types.find(in.w[0]);
            if (pointer == types.end() || pointer->second.w.size() < 3) return spirv;
            derived.insert(in.w[1]);
            retypedPointer[in.w[1]] = pointerTo(spv::StorageClassPrivate, pointer->second.w[2]);
        } else if (in.op == spv::OpFunctionCall || in.op == spv::OpPtrAccessChain) {
            for (size_t w = 2; w < in.w.size(); ++w)
                if (derived.count(in.w[w])) return spirv;  // a pointer argument: left alone
        }
    }

    const size_t declared = decls.size();  // (none may be added below)
    std::vector<Ins> out;
    out.reserve(ins.size() + 64);
    bool inEntry = false, atEntryStart = false;
    auto copyInputs = [&]() {
        for (uint32_t var : vars) {
            if (varStorage[var] != spv::StorageClassInput) continue;
            const uint32_t type = varType[var];
            const uint32_t loaded = emit(out, spv::OpLoad, iface[type], {replacement[var]});
            out.push_back({spv::OpStore, {var, unpack(out, type, loaded)}});
        }
    };
    for (size_t k = 0; k < ins.size(); ++k) {
        Ins in = ins[k];
        if (k == firstFunction) {
            out.insert(out.end(), decls.begin(), decls.end());
            out.insert(out.end(), globals.begin(), globals.end());
        }
        if (k < firstFunction) {
            if (in.op == spv::OpVariable && in.w.size() >= 3 && replacement.count(in.w[1])) continue;  // moved
            if (in.op == spv::OpEntryPoint) {
                // The name, a literal string, then the interface ids.
                size_t w = 2;
                while (w < in.w.size() && (in.w[w] & 0xff000000u) && (in.w[w] & 0xff0000u) && (in.w[w] & 0xff00u) && (in.w[w] & 0xffu)) ++w;
                for (++w; w < in.w.size(); ++w)
                    if (auto r = replacement.find(in.w[w]); r != replacement.end()) in.w[w] = r->second;
            }
            if ((in.op == spv::OpDecorate || in.op == spv::OpName) && !in.w.empty() && replacement.count(in.w[0]))
                in.w[0] = replacement[in.w[0]];
            out.push_back(in);
            // The new blocks keep their originals' decorations and names.
            if ((in.op == spv::OpDecorate || in.op == spv::OpMemberDecorate || in.op == spv::OpMemberName || in.op == spv::OpName) &&
                !in.w.empty() && newStructs.count(in.w[0])) {
                Ins copy = in;
                copy.w[0] = newStructs[in.w[0]];
                out.push_back(copy);
            }
            continue;
        }
        if (in.op == spv::OpFunction && in.w.size() >= 2) {
            inEntry = in.w[1] == entry;
            atEntryStart = false;
        }
        if (inEntry && atEntryStart && in.op != spv::OpVariable && in.op != spv::OpLine && in.op != spv::OpNoLine) {
            copyInputs();
            atEntryStart = false;
        }
        if (in.op == spv::OpLabel && inEntry && out.back().op == spv::OpFunction) atEntryStart = true;
        if ((in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain || in.op == spv::OpCopyObject) && in.w.size() >= 2)
            if (auto r = retypedPointer.find(in.w[1]); r != retypedPointer.end()) in.w[0] = r->second;
        if (inEntry && in.op == spv::OpReturn)
            for (uint32_t var : vars) {
                if (varStorage[var] != spv::StorageClassOutput) continue;
                const uint32_t type = varType[var];
                const uint32_t loaded = emit(out, spv::OpLoad, type, {var});
                out.push_back({spv::OpStore, {replacement[var], pack(out, type, loaded)}});
            }
        if (in.op == spv::OpFunctionEnd) inEntry = false;
        out.push_back(std::move(in));
    }
    if (decls.size() != declared || firstFunction == ins.size()) return spirv;
    std::vector<uint32_t> result(spirv.begin(), spirv.begin() + 5);
    result[3] = bound;
    for (const Ins& in : out) {
        result.push_back(static_cast<uint32_t>(in.w.size() + 1) << 16 | in.op);
        result.insert(result.end(), in.w.begin(), in.w.end());
    }
    return result;
}

// ------------------------------------------------ per-vertex inputs

bool splitPerVertexInputs(std::vector<uint32_t>& spirv, std::string& log) {
    if (spirv.size() < 5) return true;
    struct Ins {
        uint32_t op;
        std::vector<uint32_t> w;  // the operand words (without the opcode word)
    };
    std::vector<Ins> ins;
    std::set<uint32_t> decorated;  // variables and, for blocks, types with per-vertex members
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return true;
        ins.push_back({op, std::vector<uint32_t>(spirv.begin() + static_cast<long>(i + 1), spirv.begin() + static_cast<long>(i + count))});
        const std::vector<uint32_t>& w = ins.back().w;
        if (op == spv::OpDecorate && w.size() >= 2 && w[1] == spv::DecorationPerVertexKHR) decorated.insert(w[0]);
        if (op == spv::OpMemberDecorate && w.size() >= 3 && w[2] == spv::DecorationPerVertexKHR) decorated.insert(w[0]);
        i += count;
    }
    if (decorated.empty()) return true;
    auto fail = [&](const char* why) {
        log += std::string("error: a pervertexNV input ") + why + "\n";
        return false;
    };

    uint32_t bound = spirv[3], entry = 0, intType = 0;
    std::map<uint32_t, Ins> types;
    std::map<uint32_t, uint32_t> constants, locations, components;
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> memberLocations, memberComponents;
    std::map<uint32_t, uint32_t> vars;  // per-vertex input -> its array type
    size_t firstFunction = ins.size(), firstType = ins.size();
    for (size_t k = 0; k < ins.size(); ++k) {
        const Ins& in = ins[k];
        if (in.op == spv::OpFunction) {
            firstFunction = k;
            break;
        }
        if (in.op == spv::OpEntryPoint && in.w.size() >= 2) entry = in.w[1];
        if (in.op == spv::OpDecorate && in.w.size() >= 3) {
            if (in.w[1] == spv::DecorationLocation) locations[in.w[0]] = in.w[2];
            if (in.w[1] == spv::DecorationComponent) components[in.w[0]] = in.w[2];
        }
        if (in.op == spv::OpMemberDecorate && in.w.size() >= 4) {
            if (in.w[2] == spv::DecorationLocation) memberLocations[{in.w[0], in.w[1]}] = in.w[3];
            if (in.w[2] == spv::DecorationComponent) memberComponents[{in.w[0], in.w[1]}] = in.w[3];
        }
        if (in.op >= spv::OpTypeVoid && in.op < spv::OpTypeForwardPointer && !in.w.empty()) {
            types[in.w[0]] = in;
            if (firstType == ins.size()) firstType = k;
            if (in.op == spv::OpTypeInt && in.w.size() >= 3 && in.w[1] == 32 && (in.w[2] == 1 || !intType)) intType = in.w[0];
        }
        if (in.op == spv::OpConstant && in.w.size() == 3) constants[in.w[1]] = in.w[2];
        if (in.op == spv::OpVariable && in.w.size() >= 3 && in.w[2] == spv::StorageClassInput) {
            const uint32_t array = types[in.w[0]].w.at(2);
            const Ins& t = types[array];
            if (t.op == spv::OpTypeArray && (decorated.count(in.w[1]) || decorated.count(t.w[1]))) vars[in.w[1]] = array;
        }
    }
    if (vars.empty() || firstFunction == ins.size()) return true;

    std::vector<Ins> annotations, decls, globals, start;
    if (!intType) {
        intType = bound++;
        decls.push_back({spv::OpTypeInt, {intType, 32, 1}});
    }
    auto constant = [&](uint32_t value) {
        const uint32_t id = bound++;
        decls.push_back({spv::OpConstant, {intType, id, value}});
        return id;
    };
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> pointers;
    auto pointerTo = [&](uint32_t storage, uint32_t type) {
        uint32_t& id = pointers[{storage, type}];
        if (!id) {
            id = bound++;
            decls.push_back({spv::OpTypePointer, {id, storage, type}});
        }
        return id;
    };
    auto vectorOf = [&](uint32_t component, uint32_t n) {
        if (n == 1) return component;
        for (const auto& [id, t] : types)
            if (t.op == spv::OpTypeVector && t.w[1] == component && t.w[2] == n) return id;
        const uint32_t id = bound++;
        types[id] = {spv::OpTypeVector, {id, component, n}};
        decls.push_back(types[id]);
        return id;
    };
    uint32_t vertices[3];
    for (uint32_t i = 0; i < 3; ++i) vertices[i] = constant(i);

    // The scalars and vectors each input consists of.
    struct Leaf {
        uint32_t type, location, component;
        bool componentGiven;
        std::vector<uint32_t> path;  // constant ids
    };
    std::vector<uint32_t> inputs;  // the new variables
    for (const auto& [var, array] : vars) {
        const uint32_t count = constants[types[array].w[2]];
        if (count > 3) return fail("has more than three vertices");
        std::vector<Leaf> leaves;
        // Returns the locations the type takes; 0: not supported.
        std::function<uint32_t(uint32_t, Leaf)> split = [&](uint32_t type, Leaf leaf) -> uint32_t {
            const Ins t = types[type];
            if (t.op == spv::OpTypeInt || t.op == spv::OpTypeFloat || t.op == spv::OpTypeVector) {
                const uint32_t scalar = t.op == spv::OpTypeVector ? t.w[1] : type;
                if (types[scalar].w.size() < 2 || types[scalar].w[1] > 32) return 0;
                leaf.type = type;
                leaves.push_back(std::move(leaf));
                return 1;
            }
            uint32_t used = 0;
            const uint32_t n = t.op == spv::OpTypeMatrix   ? t.w[2]
                               : t.op == spv::OpTypeArray  ? constants[t.w[2]]
                               : t.op == spv::OpTypeStruct ? static_cast<uint32_t>(t.w.size()) - 1
                                                           : 0;
            const uint32_t base = leaf.location;
            for (uint32_t i = 0; i < n; ++i) {
                Leaf part = leaf;
                part.path.push_back(constant(i));
                part.location = base + used;
                if (t.op == spv::OpTypeStruct) {
                    if (auto l = memberLocations.find({type, i}); l != memberLocations.end()) {
                        part.location = l->second;
                        used = part.location - base;
                    }
                    if (auto c = memberComponents.find({type, i}); c != memberComponents.end()) {
                        part.component = c->second;
                        part.componentGiven = true;
                    }
                }
                const uint32_t taken = split(t.op == spv::OpTypeStruct ? t.w[i + 1] : t.w[1], std::move(part));
                if (!taken) return 0;
                used += taken;
            }
            return used;
        };
        auto component = components.find(var);
        auto location = locations.find(var);
        if (!split(types[array].w[1], {0, location != locations.end() ? location->second : 0,
                                       component != components.end() ? component->second : 0, component != components.end(), {}}))
            return fail("has a type Metal has no per-vertex inputs of");
        for (const Leaf& leaf : leaves) {
            // Where layout(component = n) packs varyings, the vertex stage
            // passes a location's as one vector.
            uint32_t scalar = leaf.type, size = 1;
            if (types[leaf.type].op == spv::OpTypeVector) scalar = types[leaf.type].w[1], size = types[leaf.type].w[2];
            uint32_t passed = size;
            if (leaf.componentGiven)
                for (const Leaf& other : leaves)
                    if (other.location == leaf.location) passed = std::max(passed, other.component + (types[other.type].op == spv::OpTypeVector ? types[other.type].w[2] : 1));
            const uint32_t passedType = vectorOf(scalar, passed);
            const uint32_t arrayType = bound++, input = bound++;
            decls.push_back({spv::OpTypeArray, {arrayType, passedType, types[array].w[2]}});
            globals.push_back({spv::OpVariable, {pointerTo(spv::StorageClassInput, arrayType), input, spv::StorageClassInput}});
            annotations.push_back({spv::OpDecorate, {input, spv::DecorationLocation, leaf.location}});
            annotations.push_back({spv::OpDecorate, {input, spv::DecorationPerVertexKHR}});
            inputs.push_back(input);
            for (uint32_t v = 0; v < count; ++v) {
                const uint32_t from = bound++, to = bound++;
                uint32_t value = bound++;
                start.push_back({spv::OpAccessChain, {pointerTo(spv::StorageClassInput, passedType), from, input, vertices[v]}});
                start.push_back({spv::OpLoad, {passedType, value, from}});
                if (passed != size) {
                    const uint32_t whole = value;
                    value = bound++;
                    if (size == 1) {
                        start.push_back({spv::OpCompositeExtract, {scalar, value, whole, leaf.component}});
                    } else {
                        Ins shuffle{spv::OpVectorShuffle, {leaf.type, value, whole, whole}};
                        for (uint32_t c = 0; c < size; ++c) shuffle.w.push_back(leaf.component + c);
                        start.push_back(std::move(shuffle));
                    }
                }
                Ins chain{spv::OpAccessChain, {pointerTo(spv::StorageClassPrivate, leaf.type), to, var, vertices[v]}};
                chain.w.insert(chain.w.end(), leaf.path.begin(), leaf.path.end());
                start.push_back(std::move(chain));
                start.push_back({spv::OpStore, {to, value}});
            }
        }
    }

    // Pointers into the copies become private ones.
    std::set<uint32_t> derived;
    for (const auto& [var, array] : vars) derived.insert(var);
    for (size_t k = firstFunction; k < ins.size(); ++k) {
        Ins& in = ins[k];
        if ((in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain || in.op == spv::OpCopyObject) &&
            in.w.size() >= 3 && derived.count(in.w[2])) {
            derived.insert(in.w[1]);
            in.w[0] = pointerTo(spv::StorageClassPrivate, types[in.w[0]].w.at(2));
        } else if (in.op == spv::OpFunctionCall) {
            for (size_t w = 3; w < in.w.size(); ++w)
                if (derived.count(in.w[w])) return fail("is passed to a function by reference");
        }
    }

    std::vector<Ins> out;
    bool inEntry = false, atStart = false;
    for (size_t k = 0; k < ins.size(); ++k) {
        Ins in = ins[k];
        if (k == firstType) out.insert(out.end(), annotations.begin(), annotations.end());
        if (k == firstFunction) {
            for (const auto& [var, array] : vars)
                globals.push_back({spv::OpVariable, {pointerTo(spv::StorageClassPrivate, array), var, spv::StorageClassPrivate}});
            out.insert(out.end(), decls.begin(), decls.end());
            out.insert(out.end(), globals.begin(), globals.end());
        }
        if (k < firstFunction) {
            if (in.op == spv::OpVariable && vars.count(in.w[1])) continue;  // declared with the new types
            if (in.op == spv::OpDecorate && vars.count(in.w[0])) continue;
            if (in.op == spv::OpMemberDecorate && in.w[2] == spv::DecorationPerVertexKHR) continue;
            if (in.op == spv::OpEntryPoint) {
                size_t w = 2;  // the name, a literal string, then the interface ids
                while (w < in.w.size() && (in.w[w] & 0xff000000u) && (in.w[w] & 0xff0000u) && (in.w[w] & 0xff00u) && (in.w[w] & 0xffu)) ++w;
                in.w.erase(std::remove_if(in.w.begin() + static_cast<long>(std::min(w + 1, in.w.size())), in.w.end(),
                                          [&](uint32_t id) { return vars.count(id) != 0; }),
                           in.w.end());
                in.w.insert(in.w.end(), inputs.begin(), inputs.end());
            }
            out.push_back(std::move(in));
            continue;
        }
        if (in.op == spv::OpFunction) inEntry = in.w[1] == entry;
        if (inEntry && atStart && in.op != spv::OpVariable && in.op != spv::OpLine && in.op != spv::OpNoLine) {
            out.insert(out.end(), start.begin(), start.end());
            atStart = false;
        }
        if (in.op == spv::OpLabel && inEntry && out.back().op == spv::OpFunction) atStart = true;
        if (in.op == spv::OpFunctionEnd) inEntry = false;
        out.push_back(std::move(in));
    }
    spirv.resize(5);
    spirv[3] = bound;
    for (const Ins& in : out) {
        spirv.push_back(static_cast<uint32_t>(in.w.size() + 1) << 16 | in.op);
        spirv.insert(spirv.end(), in.w.begin(), in.w.end());
    }
    return true;
}

// --------------------------------------------- variable local group size

std::vector<uint32_t> lowerBindlessHandles(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    struct Ins {
        uint32_t op;
        std::vector<uint32_t> w;
    };
    std::vector<Ins> ins;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        ins.push_back({op, std::vector<uint32_t>(spirv.begin() + static_cast<long>(i + 1), spirv.begin() + static_cast<long>(i + count))});
        i += count;
    }
    auto isType = [](uint32_t op) { return op >= spv::OpTypeVoid && op <= spv::OpTypeForwardPointer; };
    size_t firstFunction = ins.size(), firstType = ins.size(), firstAnnotation = ins.size(), lastAnnotation = ins.size();
    for (size_t k = 0; k < ins.size(); ++k) {
        const uint32_t op = ins[k].op;
        if (op == spv::OpFunction) {
            firstFunction = k;
            break;
        }
        if (isType(op) && firstType == ins.size()) firstType = k;
        if (op == spv::OpDecorate || op == spv::OpMemberDecorate || op == spv::OpDecorationGroup ||
            op == spv::OpGroupDecorate || op == spv::OpGroupMemberDecorate || op == spv::OpDecorateId ||
            op == spv::OpDecorateString || op == spv::OpMemberDecorateString) {
            if (firstAnnotation == ins.size()) firstAnnotation = k;
            lastAnnotation = k;
        }
    }
    if (firstType == ins.size() || firstFunction == ins.size()) return spirv;
    uint32_t bound = spirv[3];
    // Types: the handles (sampled images and images), uint and its vectors.
    std::map<uint32_t, size_t> typeAt;
    std::set<uint32_t> handles;
    uint32_t uint32 = 0, uvec2 = 0, uvec4 = 0;
    for (size_t k = firstType; k < firstFunction; ++k) {
        const Ins& in = ins[k];
        if (!isType(in.op) || in.w.empty()) continue;
        typeAt[in.w[0]] = k;
        if (in.op == spv::OpTypeSampledImage) handles.insert(in.w[0]);
        if (in.op == spv::OpTypeImage && in.w.size() >= 8 && in.w[2] != spv::DimSubpassData) handles.insert(in.w[0]);
        if (in.op == spv::OpTypeInt && in.w.size() == 3 && in.w[1] == 32 && in.w[2] == 0 && !uint32) uint32 = in.w[0];
    }
    if (handles.empty()) return spirv;
    for (size_t k = firstType; k < firstFunction; ++k) {
        const Ins& in = ins[k];
        if (in.op == spv::OpTypeVector && in.w.size() == 3 && uint32 && in.w[1] == uint32) {
            if (in.w[2] == 2 && !uvec2) uvec2 = in.w[0];
            if (in.w[2] == 4 && !uvec4) uvec4 = in.w[0];
        }
    }
    // uint and uvec2 lead the types (lowered types declared before the
    // module's uint use them): made when the module has none, else moved
    // there (a type without operands goes anywhere).
    std::vector<Ins> leadTypes;
    if (!uint32) {
        uint32 = bound++;
        leadTypes.push_back({spv::OpTypeInt, {uint32, 32, 0}});
    } else {
        const size_t at = typeAt[uint32];
        leadTypes.push_back(ins[at]);
        ins[at].op = spv::OpNop;
        ins[at].w.clear();
    }
    if (!uvec2) {
        uvec2 = bound++;
        leadTypes.push_back({spv::OpTypeVector, {uvec2, uint32, 2}});
    } else {
        const size_t at = typeAt[uvec2];
        leadTypes.push_back(ins[at]);
        ins[at].op = spv::OpNop;
        ins[at].w.clear();
    }
    // Lowered types, in declaration order: handles become uvec2, arrays of
    // them clones (an array type may also be a bound sampler array's),
    // structs, non-UniformConstant pointers and function types change in place.
    std::map<uint32_t, uint32_t> lowered;      // type -> its lowered type (when it differs)
    std::map<uint32_t, uint32_t> origPointee;  // lowered pointer type -> the pointee it had
    std::map<size_t, std::vector<Ins>> after;  // clones, declared after the type they copy
    std::map<uint32_t, std::vector<Ins>> cloneDecorations;
    for (uint32_t h : handles) lowered[h] = uvec2;
    auto lower = [&](uint32_t type) {
        auto it = lowered.find(type);
        return it == lowered.end() ? type : it->second;
    };
    bool changed = false;
    for (size_t k = firstType; k < firstFunction; ++k) {
        Ins& in = ins[k];
        if ((in.op == spv::OpTypeArray || in.op == spv::OpTypeRuntimeArray) && in.w.size() >= 2 && lower(in.w[1]) != in.w[1]) {
            Ins clone = in;
            clone.w[0] = bound++;
            clone.w[1] = lower(in.w[1]);
            lowered[in.w[0]] = clone.w[0];
            after[k].push_back(clone);
            cloneDecorations[in.w[0]] = {};
        } else if (in.op == spv::OpTypeStruct) {
            for (size_t m = 1; m < in.w.size(); ++m)
                if (lower(in.w[m]) != in.w[m]) {
                    in.w[m] = lower(in.w[m]);
                    changed = true;
                }
        } else if (in.op == spv::OpTypePointer && in.w.size() == 3 && in.w[1] != spv::StorageClassUniformConstant &&
                   lower(in.w[2]) != in.w[2]) {
            origPointee[in.w[0]] = in.w[2];
            in.w[2] = lower(in.w[2]);
            changed = true;
        } else if (in.op == spv::OpTypeFunction) {
            for (size_t m = 1; m < in.w.size(); ++m)
                if (lower(in.w[m]) != in.w[m]) {
                    in.w[m] = lower(in.w[m]);
                    changed = true;
                }
        }
    }
    // Value results: the type of every result, and the handle type of the
    // values now handles.
    std::map<uint32_t, uint32_t> valueType;  // result id -> (lowered) type
    std::map<uint32_t, uint32_t> origType;   // handle value -> the sampled image or image type it was
    bool anyBitcast = false;
    for (size_t k = 0; k < ins.size(); ++k) {
        Ins& in = ins[k];
        bool hasResult = false, hasType = false;
        spv::HasResultAndType(static_cast<spv::Op>(in.op), &hasResult, &hasType);
        if (!hasResult || !hasType || in.w.size() < 2 || isType(in.op)) continue;
        const uint32_t type = in.w[0];
        bool keep = handles.count(type) && (in.op == spv::OpImage || in.op == spv::OpSampledImage);
        if (in.op == spv::OpLoad && in.w.size() >= 3)
            if (auto p = valueType.find(in.w[2]); p != valueType.end() && typeAt.count(p->second)) {
                const Ins& pointer = ins[typeAt[p->second]];
                keep = keep || (pointer.op == spv::OpTypePointer && pointer.w[1] == spv::StorageClassUniformConstant);
            }
        if (!keep && lower(type) != type) {
            if (handles.count(type)) origType[in.w[1]] = type;
            in.w[0] = lower(type);
            changed = true;
        }
        valueType[in.w[1]] = in.w[0];
        if (in.op == spv::OpBitcast) anyBitcast = true;
    }
    if (!changed && !anyBitcast) return spirv;
    // The heap: a storage block of { texture, sampler } resource ID pairs.
    std::vector<Ins> heapTypes, names, decorations;
    const uint32_t heap = bound++;
    auto ensureUvec4 = [&]() {
        if (!uvec4) {
            uvec4 = bound++;
            heapTypes.push_back({spv::OpTypeVector, {uvec4, uint32, 4}});
        }
    };
    ensureUvec4();
    const uint32_t heapArray = bound++, heapStruct = bound++, heapPointer = bound++;
    heapTypes.push_back({spv::OpTypeRuntimeArray, {heapArray, uvec4}});
    heapTypes.push_back({spv::OpTypeStruct, {heapStruct, heapArray}});
    heapTypes.push_back({spv::OpTypePointer, {heapPointer, spv::StorageClassStorageBuffer, heapStruct}});
    heapTypes.push_back({spv::OpVariable, {heapPointer, heap, spv::StorageClassStorageBuffer}});
    auto nameWords = [](uint32_t id, const std::string& text, int member = -1) {
        std::vector<uint32_t> w = {id};
        if (member >= 0) w.push_back(static_cast<uint32_t>(member));
        const size_t start = w.size();
        w.resize(start + text.size() / 4 + 1, 0);
        for (size_t c = 0; c < text.size(); ++c) w[start + c / 4] |= static_cast<uint32_t>(static_cast<unsigned char>(text[c])) << (8 * (c % 4));
        return w;
    };
    names.push_back({spv::OpName, nameWords(heapStruct, kBindlessHeapBlock)});
    names.push_back({spv::OpMemberName, nameWords(heapStruct, "entries", 0)});
    names.push_back({spv::OpName, nameWords(heap, "wmgl_bindless")});
    decorations.push_back({spv::OpDecorate, {heapArray, spv::DecorationArrayStride, 16}});
    decorations.push_back({spv::OpDecorate, {heapStruct, spv::DecorationBlock}});
    decorations.push_back({spv::OpMemberDecorate, {heapStruct, 0, spv::DecorationOffset, 0}});
    decorations.push_back({spv::OpMemberDecorate, {heapStruct, 0, spv::DecorationNonWritable}});
    decorations.push_back({spv::OpDecorate, {heap, spv::DecorationDescriptorSet, 0}});
    decorations.push_back({spv::OpDecorate, {heap, spv::DecorationBinding, 0}});
    // Array clones keep the array stride.
    for (size_t k = 0; k < ins.size(); ++k) {
        const Ins& in = ins[k];
        if (in.op == spv::OpDecorate && in.w.size() >= 2 && cloneDecorations.count(in.w[0])) {
            Ins copy = in;
            copy.w[0] = lowered[in.w[0]];
            decorations.push_back(copy);
        }
    }
    uint32_t nullUvec2 = 0;
    auto zeroHandle = [&]() {
        if (!nullUvec2) {
            nullUvec2 = bound++;
            heapTypes.push_back({spv::OpConstantNull, {uvec2, nullUvec2}});
        }
        return nullUvec2;
    };
    // Function bodies: conversions before the instructions taking a handle.
    auto takesImage = [](uint32_t op) {
        return (op >= spv::OpImageSampleImplicitLod && op <= spv::OpImageRead) ||
               (op >= spv::OpImage && op <= spv::OpImageQuerySamples) ||
               (op >= spv::OpImageSparseSampleImplicitLod && op <= spv::OpImageSparseRead && op != spv::OpImageSparseTexelsResident);
    };
    std::vector<Ins> body;
    auto convert = [&](uint32_t handle, uint32_t handleType, uint32_t use) {
        const uint32_t id = bound++;
        const bool sampled = typeAt.count(handleType) && ins[typeAt[handleType]].op == spv::OpTypeSampledImage;
        body.push_back({sampled ? spv::OpConvertUToSampledImageNV : spv::OpConvertUToImageNV, {handleType, id, handle, heap}});
        if (!sampled) {
            const bool reads = use == spv::OpImageRead || use == spv::OpImageFetch || use == spv::OpImageSparseRead ||
                               use == spv::OpImageSparseFetch || (use >= spv::OpImageQueryFormat && use <= spv::OpImageQuerySamples);
            if (reads) decorations.push_back({spv::OpDecorate, {id, spv::DecorationNonWritable}});
            if (use == spv::OpImageWrite) decorations.push_back({spv::OpDecorate, {id, spv::DecorationNonReadable}});
        }
        return id;
    };
    for (size_t k = firstFunction; k < ins.size(); ++k) {
        Ins in = ins[k];
        if (takesImage(in.op) && in.w.size() >= 3)
            if (auto o = origType.find(in.w[2]); o != origType.end()) in.w[2] = convert(in.w[2], o->second, in.op);
        if (in.op == spv::OpImageWrite && !in.w.empty())
            if (auto o = origType.find(in.w[0]); o != origType.end()) in.w[0] = convert(in.w[0], o->second, in.op);
        if (in.op == spv::OpImageTexelPointer && in.w.size() >= 3)
            if (auto p = valueType.find(in.w[2]); p != valueType.end())
                if (auto o = origPointee.find(p->second); o != origPointee.end() && handles.count(o->second)) {
                    const uint32_t handle = bound++;
                    body.push_back({spv::OpLoad, {uvec2, handle, in.w[2]}});
                    in.w[2] = convert(handle, o->second, in.op);
                }
        if (in.op == spv::OpBitcast && in.w.size() == 3) {
            // sampler2D(uvec2) and uvec2(sampler2D): the handle itself;
            // uvec2() of a bound sampler (a unit, no handle) is 0.
            const auto from = valueType.find(in.w[2]);
            if (from != valueType.end() && from->second == in.w[0]) {
                in.op = spv::OpCopyObject;
            } else if (from != valueType.end() && handles.count(from->second) && in.w[0] == uvec2) {
                in.op = spv::OpCopyObject;
                in.w[2] = zeroHandle();
            }
        }
        body.push_back(std::move(in));
    }
    // Names go before the annotations, decorations after them (before the
    // types when the module has no annotations).
    const size_t namesAt = std::min(firstAnnotation, firstType);
    std::vector<Ins> out;
    for (size_t k = 0; k < firstFunction; ++k) {
        if (k == namesAt) out.insert(out.end(), names.begin(), names.end());
        if (k == firstType && lastAnnotation == ins.size()) out.insert(out.end(), decorations.begin(), decorations.end());
        if (k == firstType) out.insert(out.end(), leadTypes.begin(), leadTypes.end());
        if (ins[k].op != spv::OpNop) out.push_back(ins[k]);  // (moved types leave OpNop)
        if (k == lastAnnotation) out.insert(out.end(), decorations.begin(), decorations.end());
        if (auto a = after.find(k); a != after.end()) out.insert(out.end(), a->second.begin(), a->second.end());
    }
    out.insert(out.end(), heapTypes.begin(), heapTypes.end());
    out.insert(out.end(), body.begin(), body.end());
    std::vector<uint32_t> result(spirv.begin(), spirv.begin() + 5);
    result[3] = bound;
    for (const Ins& in : out) {
        result.push_back(static_cast<uint32_t>(in.w.size() + 1) << 16 | in.op);
        result.insert(result.end(), in.w.begin(), in.w.end());
    }
    return result;
}

std::vector<uint32_t> variableGroupSizeAsBuiltin(std::vector<uint32_t> spirv, const std::string& name) {
    if (spirv.size() < 5) return spirv;
    struct Ins {
        uint32_t op;
        std::vector<uint32_t> w;
    };
    std::vector<Ins> ins;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        ins.push_back({op, std::vector<uint32_t>(spirv.begin() + static_cast<long>(i + 1), spirv.begin() + static_cast<long>(i + count))});
        i += count;
    }
    auto stringOf = [](const std::vector<uint32_t>& w, size_t from) {
        std::string out;
        for (size_t k = from; k < w.size(); ++k)
            for (int b = 0; b < 4; ++b) {
                const char c = static_cast<char>((w[k] >> (8 * b)) & 0xff);
                if (!c) return out;
                out += c;
            }
        return out;
    };
    // The uniform: a member of the default uniform block, or a variable.
    uint32_t structType = 0, member = 0, variable = 0;
    for (const Ins& in : ins) {
        if (in.op == spv::OpMemberName && in.w.size() >= 3 && stringOf(in.w, 2) == name) {
            structType = in.w[0];
            member = in.w[1];
        }
        if (in.op == spv::OpName && in.w.size() >= 2 && stringOf(in.w, 1) == name) variable = in.w[0];
    }
    std::map<uint32_t, std::vector<uint32_t>> types;
    std::map<uint32_t, uint32_t> constants, varPointee;
    size_t firstFunction = ins.size(), lastAnnotation = 0;
    for (size_t k = 0; k < ins.size(); ++k) {
        const Ins& in = ins[k];
        if (in.op == spv::OpFunction) {
            firstFunction = k;
            break;
        }
        if (in.op == spv::OpDecorate || in.op == spv::OpMemberDecorate) lastAnnotation = k;
        if (in.op >= spv::OpTypeVoid && in.op <= spv::OpTypeForwardPointer && !in.w.empty()) types[in.w[0]] = in.w;
        if (in.op == spv::OpConstant && in.w.size() == 3) constants[in.w[1]] = in.w[2];
        if (in.op == spv::OpVariable && in.w.size() >= 3 && types.count(in.w[0]) && types[in.w[0]].size() >= 3)
            varPointee[in.w[1]] = types[in.w[0]][2];
    }
    uint32_t block = 0;  // the default block's variable
    if (structType)
        for (const auto& [var, pointee] : varPointee)
            if (pointee == structType) block = var;
    if ((!block && !variable) || firstFunction == ins.size() || !lastAnnotation) return spirv;
    uint32_t bound = spirv[3];
    // The input, uvec3: the type the uniform has.
    uint32_t uvec3 = 0;
    if (block) {
        const std::vector<uint32_t>& t = types[structType];
        if (member + 1 >= t.size()) return spirv;
        uvec3 = t[member + 1];
    } else {
        uvec3 = varPointee[variable];
    }
    std::vector<Ins> decls;
    std::map<uint32_t, uint32_t> inputPointers;  // pointee -> Input pointer type
    auto inputPointer = [&](uint32_t pointee) {
        if (auto it = inputPointers.find(pointee); it != inputPointers.end()) return it->second;
        const uint32_t id = bound++;
        decls.push_back({spv::OpTypePointer, {id, spv::StorageClassInput, pointee}});
        return inputPointers[pointee] = id;
    };
    const uint32_t input = bound++;
    decls.push_back({spv::OpVariable, {inputPointer(uvec3), input, spv::StorageClassInput}});
    // Pointers into it: access chains of the block whose first index is the
    // member (or of the variable), now of the input.
    auto ofInput = [&](const Ins& in) {
        const bool ofMember = block && in.w[2] == block && in.w.size() >= 4 && constants.count(in.w[3]) && constants[in.w[3]] == member;
        return (ofMember || (variable && in.w[2] == variable)) && types.count(in.w[0]) && types[in.w[0]].size() >= 3;
    };
    for (size_t k = firstFunction; k < ins.size(); ++k) {
        const Ins& in = ins[k];
        if ((in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain) && in.w.size() >= 3 && ofInput(in))
            inputPointer(types[in.w[0]][2]);
    }
    std::vector<Ins> out;
    std::map<uint32_t, uint32_t> aliases;
    for (size_t k = 0; k < ins.size(); ++k) {
        Ins in = ins[k];
        if (k == firstFunction) out.insert(out.end(), decls.begin(), decls.end());
        if (in.op == spv::OpEntryPoint) in.w.push_back(input);  // (the interface ends the instruction)
        // Pointers to the input itself (a chain of no further indices, which
        // SPIRV-Cross's analyses do not take) are the input.
        if (k > firstFunction && (in.op == spv::OpLoad || in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain ||
                                  in.op == spv::OpCopyObject) && in.w.size() >= 3)
            if (auto a = aliases.find(in.w[2]); a != aliases.end()) in.w[2] = a->second;
        if (k > firstFunction && (in.op == spv::OpAccessChain || in.op == spv::OpInBoundsAccessChain) && in.w.size() >= 3) {
            if (ofInput(in)) {
                const bool ofMember = block && in.w[2] == block;
                const size_t rest = ofMember ? 4 : 3;
                if (in.w.size() == rest) {
                    aliases[in.w[1]] = input;
                    continue;
                }
                std::vector<uint32_t> w = {inputPointer(types[in.w[0]][2]), in.w[1], input};
                w.insert(w.end(), in.w.begin() + static_cast<long>(rest), in.w.end());
                in.w = w;
            }
        }
        if (k > firstFunction && in.op == spv::OpLoad && in.w.size() >= 3 && variable && in.w[2] == variable) in.w[2] = input;
        // glslang's gl_WorkGroupSize constant (the fixed size of 1) is no built-in now.
        const bool constantSize =
            in.op == spv::OpDecorate && in.w.size() >= 3 && in.w[1] == spv::DecorationBuiltIn && in.w[2] == spv::BuiltInWorkgroupSize;
        if (!constantSize) out.push_back(std::move(in));
        if (k == lastAnnotation) out.push_back({spv::OpDecorate, {input, spv::DecorationBuiltIn, spv::BuiltInWorkgroupSize}});
    }
    std::vector<uint32_t> result(spirv.begin(), spirv.begin() + 5);
    result[3] = bound;
    for (const Ins& in : out) {
        result.push_back(static_cast<uint32_t>(in.w.size() + 1) << 16 | in.op);
        result.insert(result.end(), in.w.begin(), in.w.end());
    }
    return result;
}

}  // namespace wmgl::shader

namespace wmgl::shader {
namespace {

constexpr uint32_t kOpTypeIntOp = 21, kOpTypeArray = 28, kOpTypePointer = 32, kOpConstantOp = 43,
                   kOpVariable = 59, kOpDecorate = 71, kOpAccessChain = 65, kOpInBoundsAccessChain = 66, kOpIAdd = 128,
                   kOpIMul = 132, kOpFunctionOp = 54, kOpEntryPointOp = 15;
constexpr uint32_t kUniformConstant = 0, kInput = 1, kOutput = 3, kDecorationBuiltIn = 11;
constexpr uint32_t kExecutionModelMeshExt = 5365;

}  // namespace

std::vector<uint32_t> flattenArraysOfArrays(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    struct ArrayType { uint32_t element, length; };
    std::map<uint32_t, ArrayType> arrays;
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> pointers;  // id -> (storage, pointee)
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> constants;  // id -> (type, value)
    std::map<uint32_t, bool> intTypes;                             // 32-bit int type -> signed
    std::map<uint32_t, size_t> variables;                          // id -> instruction index
    std::set<uint32_t> builtIns;
    size_t firstFunction = 0;
    bool mesh = false;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        if (op == kOpEntryPointOp && count >= 3 && spirv[i + 1] == kExecutionModelMeshExt) mesh = true;
        if (op == kOpTypeArray && count == 4) arrays[spirv[i + 1]] = {spirv[i + 2], spirv[i + 3]};
        if (op == kOpTypePointer && count == 4) pointers[spirv[i + 1]] = {spirv[i + 2], spirv[i + 3]};
        if (op == kOpConstantOp && count == 4) constants[spirv[i + 2]] = {spirv[i + 1], spirv[i + 3]};
        if (op == kOpTypeIntOp && count == 4 && spirv[i + 2] == 32) intTypes[spirv[i + 1]] = spirv[i + 3] != 0;
        if (op == kOpVariable && count >= 4 && !firstFunction) variables[spirv[i + 2]] = i;
        if (op == kOpDecorate && count >= 4 && spirv[i + 2] == kDecorationBuiltIn) builtIns.insert(spirv[i + 1]);
        if (op == kOpFunctionOp && !firstFunction) firstFunction = i;
        i += count;
    }
    if (!firstFunction) return spirv;
    // Candidates: arrays of arrays of opaque types (UniformConstant) or of
    // stage inputs and outputs, which MSL cannot declare. A mesh shader's
    // outputs are arrays by vertex or primitive, as SPIRV-Cross takes them:
    // their first dimension is kept (`keep`), the others flattened.
    struct Candidate { std::vector<uint32_t> dims; uint32_t element; uint32_t keep = 0; };
    std::map<uint32_t, Candidate> candidates;
    for (const auto& [id, at] : variables) {
        const uint32_t storage = spirv[at + 3];
        if ((storage != kUniformConstant && storage != kInput && storage != kOutput) || builtIns.count(id)) continue;
        auto pointer = pointers.find(spirv[at + 1]);
        if (pointer == pointers.end()) continue;
        Candidate c;
        uint32_t type = pointer->second.second;
        while (arrays.count(type)) {
            auto length = constants.find(arrays[type].length);
            if (length == constants.end()) break;
            c.dims.push_back(length->second.second);
            type = arrays[type].element;
        }
        c.keep = mesh && storage == kOutput ? 1 : 0;
        if (c.dims.size() < 2 + c.keep || arrays.count(type)) continue;
        c.element = type;
        candidates[id] = c;
    }
    if (candidates.empty()) return spirv;
    // Every use in code must be an access chain through all the dimensions.
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        const bool chain = op == kOpAccessChain || op == kOpInBoundsAccessChain;
        for (uint32_t w = 1; w < count; ++w) {
            auto c = candidates.find(spirv[i + w]);
            if (c == candidates.end()) continue;
            if (!(chain && w == 3 && count - 4 >= c->second.dims.size())) candidates.erase(c);
        }
        i += count;
    }
    if (candidates.empty()) return spirv;
    uint32_t bound = spirv[3];
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> constantIds;  // (type, value) -> id
    for (const auto& [id, c] : constants) constantIds[{c.first, c.second}] = id;
    uint32_t uintType = 0;
    for (const auto& [id, isSigned] : intTypes)
        if (!isSigned) uintType = id;
    std::vector<uint32_t> declarations;  // new types and constants, before the first variable
    auto constant = [&](uint32_t type, uint32_t value) {
        auto it = constantIds.find({type, value});
        if (it != constantIds.end()) return it->second;
        const uint32_t id = bound++;
        declarations.insert(declarations.end(), {(4u << 16) | kOpConstantOp, type, id, value});
        constantIds[{type, value}] = id;
        return id;
    };
    if (!uintType) {
        uintType = bound++;
        declarations.insert(declarations.end(), {(4u << 16) | kOpTypeIntOp, uintType, 32u, 0u});
    }
    std::map<uint32_t, uint32_t> newPointer;  // variable -> flattened pointer type
    for (const auto& [id, c] : candidates) {
        uint32_t total = 1;
        for (size_t d = c.keep; d < c.dims.size(); ++d) total *= c.dims[d];
        uint32_t array = bound++;
        const uint32_t length = constant(uintType, total);
        declarations.insert(declarations.end(), {(4u << 16) | kOpTypeArray, array, c.element, length});
        if (c.keep) {
            const uint32_t outer = bound++;
            declarations.insert(declarations.end(), {(4u << 16) | kOpTypeArray, outer, array, constant(uintType, c.dims[0])});
            array = outer;
        }
        const uint32_t pointer = bound++;
        declarations.insert(declarations.end(), {(4u << 16) | kOpTypePointer, pointer, spirv[variables[id] + 3], array});
        newPointer[id] = pointer;
    }
    // Result types of code values (for the index arithmetic).
    std::map<uint32_t, uint32_t> valueType;
    for (const auto& [id, c] : constants) valueType[id] = c.first;
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16;
        if (count >= 3) valueType[spirv[i + 2]] = spirv[i + 1];
        i += count;
    }
    std::vector<uint32_t> code;
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        auto c = (op == kOpAccessChain || op == kOpInBoundsAccessChain) ? candidates.find(spirv[i + 3]) : candidates.end();
        if (c == candidates.end()) {
            code.insert(code.end(), spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
            i += count;
            continue;
        }
        // ((i0 * d1 + i1) * d2 + i2) ... in the first index's integer type
        // (after the kept index, if any).
        const std::vector<uint32_t>& dims = c->second.dims;
        const uint32_t keep = c->second.keep;
        uint32_t linear = spirv[i + 4 + keep];
        uint32_t type = valueType.count(linear) ? valueType[linear] : uintType;
        if (!intTypes.count(type)) type = uintType;
        for (size_t d = keep + 1; d < dims.size(); ++d) {
            const uint32_t scaled = bound++, sum = bound++;
            code.insert(code.end(), {(5u << 16) | kOpIMul, type, scaled, linear, constant(type, dims[d])});
            code.insert(code.end(), {(5u << 16) | kOpIAdd, type, sum, scaled, spirv[i + 4 + d]});
            linear = sum;
        }
        std::vector<uint32_t> words = {spirv[i + 1], spirv[i + 2], spirv[i + 3]};
        if (keep) words.push_back(spirv[i + 4]);
        words.push_back(linear);
        words.insert(words.end(), spirv.begin() + static_cast<long>(i + 4 + dims.size()), spirv.begin() + static_cast<long>(i + count));
        code.push_back((static_cast<uint32_t>(words.size() + 1) << 16) | op);
        code.insert(code.end(), words.begin(), words.end());
        i += count;
    }
    // The global section, then the new declarations, then the flattened
    // variables (moved after them, with their new pointer types).
    std::vector<uint32_t> out(spirv.begin(), spirv.begin() + 5), moved;
    for (size_t i = 5; i < firstFunction;) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        auto p = op == kOpVariable ? newPointer.find(spirv[i + 2]) : newPointer.end();
        if (p != newPointer.end()) {
            const size_t start = moved.size();
            moved.insert(moved.end(), spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
            moved[start + 1] = p->second;
        } else {
            out.insert(out.end(), spirv.begin() + static_cast<long>(i), spirv.begin() + static_cast<long>(i + count));
        }
        i += count;
    }
    out.insert(out.end(), declarations.begin(), declarations.end());
    out.insert(out.end(), moved.begin(), moved.end());
    out.insert(out.end(), code.begin(), code.end());
    out[3] = bound;
    return out;
}

namespace {

constexpr uint32_t kOpTypeImageOp = 25, kOpTypeArrayOp = 28, kOpTypeRuntimeArray = 29, kOpTypePointerOp = 32,
                   kOpFunctionFirst = 54, kOpVariableOp = 59, kOpLoadOp = 61,
                   kOpAccessChainOp = 65, kOpInBoundsAccessChainOp = 66, kOpDecorateOp = 71, kOpMemberDecorate = 72,
                   kOpDecorationGroup = 73, kOpGroupDecorate = 74, kOpGroupMemberDecorate = 75, kOpCopyObject = 83,
                   kOpImageRead = 98, kOpImageWrite = 99, kOpImageQuerySizeLod = 103, kOpImageQuerySizeOp = 104,
                   kOpImageQueryLod = 105, kOpImageQueryLevels = 106, kOpImageQuerySamples = 107,
                   kOpImageSparseRead = 320, kOpDecorateId = 332, kOpDecorateString = 5632,
                   kOpMemberDecorateString = 5633;
constexpr uint32_t kDecorationNonWritable = 24, kDecorationNonReadable = 25;
constexpr uint32_t kRead = 1, kWrite = 2;

bool isAnnotation(uint32_t op) {
    return (op >= kOpDecorateOp && op <= kOpGroupMemberDecorate) || op == kOpDecorateId || op == kOpDecorateString ||
           op == kOpMemberDecorateString;
}

}  // namespace

std::vector<uint32_t> inferStorageImageAccess(std::vector<uint32_t> spirv) {
    if (spirv.size() < 5) return spirv;
    std::set<uint32_t> imageTypes, pointerTypes;
    std::map<uint32_t, uint32_t> access;   // storage image variable -> kRead | kWrite
    std::map<uint32_t, uint32_t> origin;   // loads and access chains of one -> the variable
    std::map<uint32_t, std::set<uint32_t>> decorations;
    size_t firstFunction = 0, annotationsEnd = 0, firstType = 0;
    for (size_t i = 5; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        if (op == kOpFunctionFirst) {
            firstFunction = i;
            break;
        }
        if (isAnnotation(op)) annotationsEnd = i + count;
        if (op == kOpDecorateOp && count >= 3) decorations[spirv[i + 1]].insert(spirv[i + 2]);
        if (op == kOpTypeImageOp && count >= 9 && spirv[i + 7] == 2) imageTypes.insert(spirv[i + 1]);
        if ((op == kOpTypeArrayOp || op == kOpTypeRuntimeArray) && count >= 3 && imageTypes.count(spirv[i + 2]))
            imageTypes.insert(spirv[i + 1]);
        if (op == kOpTypePointerOp && count >= 4 && imageTypes.count(spirv[i + 3])) pointerTypes.insert(spirv[i + 1]);
        if (op == kOpVariableOp && count >= 4 && pointerTypes.count(spirv[i + 1])) access[spirv[i + 2]] = 0;
        if (!firstType && op >= 19 && op <= 39) firstType = i;
        i += count;
    }
    if (access.empty() || !firstFunction) return spirv;
    for (auto& [variable, mask] : access) origin[variable] = variable;
    auto mark = [&](uint32_t id, uint32_t bits) {
        if (auto it = origin.find(id); it != origin.end()) access[it->second] |= bits;
    };
    for (size_t i = firstFunction; i < spirv.size();) {
        const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
        if (!count || i + count > spirv.size()) return spirv;
        switch (op) {
        case kOpLoadOp:
        case kOpAccessChainOp:
        case kOpInBoundsAccessChainOp:
        case kOpCopyObject:
            if (count >= 4) {
                if (auto it = origin.find(spirv[i + 3]); it != origin.end()) origin[spirv[i + 2]] = it->second;
                for (uint32_t w = 4; w < count; ++w) mark(spirv[i + w], kRead | kWrite);
            }
            break;
        case kOpImageRead:
        case kOpImageSparseRead:
            if (count >= 4) mark(spirv[i + 3], kRead);
            break;
        case kOpImageWrite:
            if (count >= 2) mark(spirv[i + 1], kWrite);
            break;
        case kOpImageQuerySizeLod:
        case kOpImageQuerySizeOp:
        case kOpImageQueryLod:
        case kOpImageQueryLevels:
        case kOpImageQuerySamples:
            break;
        default:
            // Atomics (OpImageTexelPointer), function arguments and anything
            // else: read and written, as without this pass.
            for (uint32_t w = 1; w < count; ++w) mark(spirv[i + w], kRead | kWrite);
            break;
        }
        i += count;
    }
    std::vector<uint32_t> added;
    for (const auto& [variable, mask] : access) {
        const std::set<uint32_t>& has = decorations[variable];
        if (!(mask & kWrite) && !has.count(kDecorationNonWritable))
            added.insert(added.end(), {(3u << 16) | kOpDecorateOp, variable, kDecorationNonWritable});
        else if (!(mask & kRead) && !has.count(kDecorationNonReadable))
            added.insert(added.end(), {(3u << 16) | kOpDecorateOp, variable, kDecorationNonReadable});
    }
    if (added.empty()) return spirv;
    const size_t at = annotationsEnd ? annotationsEnd : firstType;
    if (!at) return spirv;
    spirv.insert(spirv.begin() + static_cast<long>(at), added.begin(), added.end());
    return spirv;
}

namespace {

// A module's declarations (before its first function), for flatVaryingSources.
struct Declarations {
    std::map<uint32_t, std::string> names;
    std::map<uint32_t, std::map<uint32_t, uint32_t>> decorations;  // id -> decoration -> its first operand
    std::map<uint32_t, std::vector<uint32_t>> types;               // type -> its instruction's words
    std::map<uint32_t, uint32_t> constants;                        // 32-bit scalar constants
    struct Variable {
        uint32_t type, storage, initializer;
    };
    std::map<uint32_t, Variable> variables;  // module-scope variables
    uint32_t vertexEntry = 0, vertexEntryCount = 0;
    size_t firstFunction = 0;

    bool read(const std::vector<uint32_t>& spirv) {
        if (spirv.size() < 5) return false;
        for (size_t i = 5; i < spirv.size();) {
            const uint32_t count = spirv[i] >> 16, op = spirv[i] & 0xffff;
            if (!count || i + count > spirv.size()) return false;
            const uint32_t* w = &spirv[i];
            if (op == spv::OpFunction) {
                if (!firstFunction) firstFunction = i;
            } else if (firstFunction) {
            } else if (op == spv::OpEntryPoint && count >= 3 && w[1] == spv::ExecutionModelVertex) {
                vertexEntry = w[2];
                ++vertexEntryCount;
            } else if (op == spv::OpName && count >= 3) {
                const char* name = reinterpret_cast<const char*>(w + 2);
                names[w[1]] = std::string(name, strnlen(name, (count - 2) * 4));
            } else if (op == spv::OpDecorate && count >= 3) {
                decorations[w[1]][w[2]] = count > 3 ? w[3] : 0;
            } else if (op >= spv::OpTypeVoid && op < spv::OpTypeForwardPointer) {
                types[w[1]].assign(w, w + count);
            } else if (op == spv::OpConstant && count == 4) {
                constants[w[2]] = w[3];
            } else if (op == spv::OpVariable && count >= 4) {
                variables[w[2]] = {w[1], w[3], count > 4 ? w[4] : 0};
            }
            i += count;
        }
        return firstFunction != 0;
    }
    const uint32_t* decoration(uint32_t id, spv::Decoration which) const {
        auto it = decorations.find(id);
        if (it == decorations.end()) return nullptr;
        auto found = it->second.find(which);
        return found == it->second.end() ? nullptr : &found->second;
    }
    uint32_t opcode(uint32_t type) const {
        auto it = types.find(type);
        return it == types.end() ? 0 : it->second[0] & 0xffff;
    }
    // The type a variable of pointer type `pointer` holds.
    uint32_t pointee(uint32_t pointer) const {
        auto it = types.find(pointer);
        return it != types.end() && opcode(pointer) == spv::OpTypePointer && it->second.size() >= 4 ? it->second[3] : 0;
    }
    // The type under `type`'s vectors, matrices and arrays.
    uint32_t element(uint32_t type) const {
        for (int depth = 0; depth < 16; ++depth) {
            const uint32_t op = opcode(type);
            if (op != spv::OpTypeVector && op != spv::OpTypeMatrix && op != spv::OpTypeArray) return type;
            type = types.at(type)[2];
        }
        return 0;
    }
    // The locations a varying of `type` takes; 0 when not known here
    // (structures, 64-bit types).
    uint32_t locations(uint32_t type) const {
        auto it = types.find(type);
        if (it == types.end()) return 0;
        const std::vector<uint32_t>& t = it->second;
        switch (t[0] & 0xffff) {
        case spv::OpTypeBool:
            return 1;
        case spv::OpTypeInt:
        case spv::OpTypeFloat:
            return t.size() >= 3 && t[2] <= 32 ? 1 : 0;
        case spv::OpTypeVector:
            return t.size() >= 4 ? locations(t[2]) : 0;
        case spv::OpTypeMatrix:
            return t.size() >= 4 ? t[3] * locations(t[2]) : 0;
        case spv::OpTypeArray: {
            auto length = t.size() >= 4 ? constants.find(t[3]) : constants.end();
            return length != constants.end() ? length->second * locations(t[2]) : 0;
        }
        default:
            return 0;
        }
    }
};

// A function's blocks and their control dependences: the branches that
// decide whether a block runs, which are those with the block on a path
// from one of their targets to their immediate post-dominator.
struct ControlFlow {
    struct Block {
        uint32_t condition = 0;         // the OpBranchConditional condition or OpSwitch selector
        std::vector<uint32_t> targets;  // labels; none: the block leaves the function
        std::vector<int> successors;    // -1: the function's exit
        std::vector<int> predecessors;
        std::vector<int> controlledBy;  // blocks whose branch decides whether this one runs
        size_t begin = 0, end = 0;
        bool returns = false;
    };
    std::vector<Block> blocks;
    std::map<uint32_t, int> index;  // label -> block
    // A block that never reaches the exit (an endless loop): every branch
    // is taken to control every block.
    bool everywhere = false;

    bool analyze() {
        const int n = static_cast<int>(blocks.size()), exit = n;
        for (int b = 0; b < n; ++b) {
            for (uint32_t label : blocks[b].targets) {
                auto it = index.find(label);
                if (it == index.end()) return false;
                blocks[b].successors.push_back(it->second);
                blocks[it->second].predecessors.push_back(b);
            }
            if (blocks[b].successors.empty()) blocks[b].successors.push_back(-1);
        }
        // Blocks that reach the exit, walking predecessors back from it.
        std::vector<bool> reaches(n, false);
        std::vector<int> work;
        for (int b = 0; b < n; ++b)
            if (blocks[b].successors[0] == -1) reaches[b] = true, work.push_back(b);
        while (!work.empty()) {
            const int b = work.back();
            work.pop_back();
            for (int p : blocks[b].predecessors)
                if (!reaches[p]) reaches[p] = true, work.push_back(p);
        }
        if (std::find(reaches.begin(), reaches.end(), false) != reaches.end()) {
            everywhere = true;
            return true;
        }
        // Post-dominator sets, one bit per block and the exit.
        const size_t words = static_cast<size_t>(n + 1 + 63) / 64;
        std::vector<std::vector<uint64_t>> pdom(static_cast<size_t>(n + 1), std::vector<uint64_t>(words, ~uint64_t{0}));
        auto set = [](std::vector<uint64_t>& bits, int b) { bits[static_cast<size_t>(b) / 64] |= uint64_t{1} << (b % 64); };
        auto has = [](const std::vector<uint64_t>& bits, int b) { return (bits[static_cast<size_t>(b) / 64] >> (b % 64)) & 1; };
        pdom[static_cast<size_t>(exit)].assign(words, 0);
        set(pdom[static_cast<size_t>(exit)], exit);
        for (bool changed = true; changed;) {
            changed = false;
            for (int b = n - 1; b >= 0; --b) {
                std::vector<uint64_t> meet(words, ~uint64_t{0});
                for (int s : blocks[b].successors)
                    for (size_t w = 0; w < words; ++w) meet[w] &= pdom[static_cast<size_t>(s < 0 ? exit : s)][w];
                set(meet, b);
                if (meet != pdom[static_cast<size_t>(b)]) pdom[static_cast<size_t>(b)] = std::move(meet), changed = true;
            }
        }
        std::vector<int> sizes(static_cast<size_t>(n));
        for (int b = 0; b < n; ++b)
            for (uint64_t w : pdom[static_cast<size_t>(b)]) sizes[static_cast<size_t>(b)] += __builtin_popcountll(w);
        for (int b = 0; b < n; ++b) {
            if (!blocks[b].condition) continue;
            // The immediate post-dominator: the strict post-dominator that
            // every other one post-dominates.
            const std::vector<uint64_t>& mine = pdom[static_cast<size_t>(b)];
            int ipdom = exit;
            for (int p = 0; p < n; ++p)
                if (p != b && has(mine, p) && sizes[static_cast<size_t>(p)] == sizes[static_cast<size_t>(b)] - 1) ipdom = p;
            std::vector<bool> seen(n, false);
            for (int s : blocks[b].successors)
                if (s >= 0 && s != ipdom && !seen[s]) seen[s] = true, work.push_back(s);
            while (!work.empty()) {
                const int c = work.back();
                work.pop_back();
                blocks[c].controlledBy.push_back(b);
                for (int s : blocks[c].successors)
                    if (s >= 0 && s != ipdom && !seen[s]) seen[s] = true, work.push_back(s);
            }
        }
        return true;
    }
};

// Storage a store makes visible to other invocations.
bool sharedStorage(uint32_t storage) {
    switch (storage) {
    case spv::StorageClassUniform:  // BufferBlock storage blocks
    case spv::StorageClassStorageBuffer:
    case spv::StorageClassPhysicalStorageBuffer:
    case spv::StorageClassImage:
    case spv::StorageClassWorkgroup:
    case spv::StorageClassCrossWorkgroup:
    case spv::StorageClassAtomicCounter:
    case spv::StorageClassGeneric:
        return true;
    default:
        return false;
    }
}

}  // namespace

FlatSources flatVaryingSources(const std::vector<uint32_t>& vertex, const std::vector<uint32_t>& fragment,
                               const std::function<bool(const std::string& name, uint32_t& locations)>& attribute) {
    const FlatSources varies;
    Declarations fs, vs;
    if (!fs.read(fragment) || !vs.read(vertex)) return varies;

    // The locations of the fragment stage's flat inputs (integers are flat
    // whatever their declaration).
    std::set<uint32_t> flat;
    for (const auto& [id, v] : fs.variables) {
        if (v.storage != spv::StorageClassInput) continue;
        if (const uint32_t* builtin = fs.decoration(id, spv::DecorationBuiltIn)) {
            if (*builtin == spv::BuiltInBaryCoordKHR || *builtin == spv::BuiltInBaryCoordNoPerspKHR) return varies;
            continue;
        }
        const uint32_t type = fs.pointee(v.type), element = fs.element(type);
        // Blocks may have flat members (OpMemberDecorate, not read here).
        if (!element || fs.opcode(element) == spv::OpTypeStruct || fs.decoration(id, spv::DecorationPerVertexKHR))
            return varies;
        if (!fs.decoration(id, spv::DecorationFlat) && fs.opcode(element) != spv::OpTypeInt) continue;
        const uint32_t* location = fs.decoration(id, spv::DecorationLocation);
        const uint32_t count = fs.locations(type);
        if (!location || !count) return varies;
        for (uint32_t l = 0; l < count; ++l) flat.insert(*location + l);
    }
    if (flat.empty()) return varies;

    // The vertex stage's outputs at those locations (the linker matched
    // varyings by name and gave both stages the same locations).
    std::set<uint32_t> outputs;
    for (const auto& [id, v] : vs.variables) {
        if (v.storage != spv::StorageClassOutput || vs.decoration(id, spv::DecorationBuiltIn)) continue;
        const uint32_t type = vs.pointee(v.type);
        const uint32_t* location = vs.decoration(id, spv::DecorationLocation);
        if (!location) {
            auto name = vs.names.find(type);
            if (vs.opcode(type) == spv::OpTypeStruct && name != vs.names.end() && name->second == "gl_PerVertex") continue;
            return varies;
        }
        const uint32_t count = vs.locations(type);
        if (!count) {
            if (*location <= *flat.rbegin()) return varies;
            continue;
        }
        if (flat.lower_bound(*location) != flat.lower_bound(*location + count)) outputs.insert(id);
    }

    // What reaches each variable's contents and each value: attribute
    // locations, or kVaries for anything that differs between vertices.
    // Iterated to a fixed point (loops store after they load).
    constexpr uint64_t kVaries = uint64_t{1} << 63;
    std::map<uint32_t, uint64_t> content, value, address;  // address: the indices of an access chain
    std::map<uint32_t, uint32_t> root;                     // pointer -> its variable
    for (const auto& [id, v] : vs.variables) {
        uint64_t bits = 0;
        if (v.storage == spv::StorageClassInput) {
            if (const uint32_t* builtin = vs.decoration(id, spv::DecorationBuiltIn)) {
                const bool perInstance = *builtin == spv::BuiltInInstanceId || *builtin == spv::BuiltInInstanceIndex ||
                                         *builtin == spv::BuiltInBaseVertex || *builtin == spv::BuiltInBaseInstance ||
                                         *builtin == spv::BuiltInDrawIndex;
                bits = perInstance ? 0 : kVaries;
            } else {
                uint32_t locations = 0;
                auto name = vs.names.find(id);
                bits = name != vs.names.end() && attribute(name->second, locations) ? locations : kVaries;
            }
        } else if (v.storage != spv::StorageClassUniformConstant && v.storage != spv::StorageClassUniform &&
                   v.storage != spv::StorageClassPushConstant && v.storage != spv::StorageClassStorageBuffer &&
                   v.storage != spv::StorageClassOutput && v.storage != spv::StorageClassPrivate) {
            bits = kVaries;
        }
        content[id] = bits;
    }
    // Functions' parameters, in order. glslang passes most arguments as
    // pointers: such a parameter is a variable of its own, which takes the
    // contents of every argument and gives its own back (out parameters).
    std::map<uint32_t, std::vector<uint32_t>> parameters;
    std::map<uint32_t, uint64_t> returned;  // function -> what its return values carry
    std::map<uint32_t, uint64_t> called;    // function -> the conditions deciding whether it runs
    std::map<uint32_t, ControlFlow> flows;
    {
        uint32_t function = 0;
        ControlFlow* flow = nullptr;
        for (size_t i = vs.firstFunction; i < vertex.size(); i += vertex[i] >> 16) {
            const uint32_t count = vertex[i] >> 16, op = vertex[i] & 0xffff;
            const uint32_t* w = &vertex[i];
            ControlFlow::Block* block = flow && !flow->blocks.empty() ? &flow->blocks.back() : nullptr;
            if (op == spv::OpFunction && count >= 3) {
                function = w[2];
                flow = &flows[function];
            } else if (op == spv::OpFunctionParameter && count >= 3) {
                parameters[function].push_back(w[2]);
                if (vs.opcode(w[1]) == spv::OpTypePointer) root[w[2]] = w[2];
            } else if (op == spv::OpVariable && count >= 4) {
                root[w[2]] = w[2];  // a function's variable
            } else if (op == spv::OpLabel && count >= 2 && flow) {
                if (block) block->end = i;
                flow->index[w[1]] = static_cast<int>(flow->blocks.size());
                flow->blocks.emplace_back();
                flow->blocks.back().begin = i + count;
            } else if (op == spv::OpBranch && count >= 2 && block) {
                block->targets = {w[1]};
            } else if (op == spv::OpBranchConditional && count >= 4 && block) {
                block->condition = w[1];
                block->targets = {w[2], w[3]};
            } else if (op == spv::OpSwitch && count >= 3 && block) {
                // 32-bit selectors: (literal, label) pairs.
                block->condition = w[1];
                block->targets = {w[2]};
                for (uint32_t k = 4; k < count; k += 2) block->targets.push_back(w[k]);
            } else if ((op == spv::OpReturn || op == spv::OpReturnValue) && block) {
                block->returns = true;
            } else if (op == spv::OpFunctionEnd && flow) {
                if (block) block->end = i;
                if (!flow->analyze()) return varies;
                flow = nullptr;
            }
        }
    }
    auto get = [](const std::map<uint32_t, uint64_t>& bits, uint32_t id) {
        auto it = bits.find(id);
        return it == bits.end() ? uint64_t{0} : it->second;
    };
    auto rootOf = [&](uint32_t pointer) {
        auto it = root.find(pointer);
        return it == root.end() ? pointer : it->second;
    };
    auto isPointer = [&](uint32_t id) { return root.count(id) || vs.variables.count(id); };
    auto storageOf = [&](uint32_t variable) {
        auto it = vs.variables.find(variable);
        return it == vs.variables.end() ? static_cast<uint32_t>(spv::StorageClassFunction) : it->second.storage;
    };
    bool changed = true;
    auto merge = [&](std::map<uint32_t, uint64_t>& bits, uint32_t id, uint64_t add) {
        uint64_t& at = bits[id];
        if ((at | add) != at) {
            at |= add;
            changed = true;
        }
    };
    for (int pass = 0; changed; ++pass) {
        if (pass == 64) return varies;
        changed = false;
        uint32_t function = 0;
        const ControlFlow* flow = nullptr;
        int block = -1;
        // What decides whether block `b` of the current function runs: the
        // conditions of the branches it depends on, and its function's calls.
        auto controlOf = [&](int b) {
            uint64_t bits = get(called, function);
            if (!flow || b < 0) return bits | kVaries;
            const ControlFlow::Block& at = flow->blocks[static_cast<size_t>(b)];
            if (flow->everywhere) {
                for (const ControlFlow::Block& other : flow->blocks)
                    if (other.condition) bits |= get(value, other.condition);
                return bits;
            }
            for (int c : at.controlledBy) bits |= get(value, flow->blocks[static_cast<size_t>(c)].condition);
            return bits;
        };
        for (size_t i = vs.firstFunction; i < vertex.size();) {
            const uint32_t count = vertex[i] >> 16, op = vertex[i] & 0xffff;
            const uint32_t* w = &vertex[i];
            if ((op >= spv::OpAtomicLoad && op <= spv::OpAtomicXor) || op == spv::OpAtomicFlagTestAndSet ||
                op == spv::OpAtomicFlagClear || op == spv::OpAtomicFMinEXT || op == spv::OpAtomicFMaxEXT ||
                op == spv::OpAtomicFAddEXT || op == spv::OpImageWrite || op == spv::OpImageTexelPointer)
                return varies;
            const uint64_t control = op == spv::OpStore || op == spv::OpCopyMemory || op == spv::OpFunctionCall ||
                                             op == spv::OpReturnValue || op == spv::OpExtInst
                                         ? controlOf(block)
                                         : 0;
            switch (op) {
            case spv::OpFunction:
                if (count >= 3) {
                    function = w[2];
                    flow = &flows[function];
                    block = -1;
                }
                break;
            case spv::OpLabel:
                if (count >= 2 && flow) {
                    auto it = flow->index.find(w[1]);
                    block = it == flow->index.end() ? -1 : it->second;
                }
                break;
            case spv::OpFunctionCall: {
                if (count < 4) return varies;
                auto callee = parameters.find(w[3]);
                const size_t arguments = count - 4;
                if (arguments && (callee == parameters.end() || callee->second.size() != arguments)) return varies;
                for (size_t k = 0; k < arguments; ++k) {
                    const uint32_t argument = w[4 + k], parameter = callee->second[k];
                    if (root.count(parameter) && !isPointer(argument)) return varies;
                    if (!isPointer(argument)) {
                        merge(value, parameter, get(value, argument));
                        continue;
                    }
                    if (!root.count(parameter) || sharedStorage(storageOf(rootOf(argument)))) return varies;
                    merge(content, parameter, get(content, rootOf(argument)) | get(address, argument));
                    merge(content, rootOf(argument), get(content, parameter) | get(address, argument) | control);
                }
                merge(called, w[3], control);
                merge(value, w[2], get(returned, w[3]));
                break;
            }
            case spv::OpReturnValue:
                if (count >= 2) merge(returned, function, get(value, w[1]) | control);
                break;
            case spv::OpFunctionParameter:  // takes its call sites' arguments
                break;
            case spv::OpVariable:
                if (count > 4) merge(content, w[2], get(value, w[4]));
                break;
            case spv::OpAccessChain:
            case spv::OpInBoundsAccessChain:
            case spv::OpPtrAccessChain:
            case spv::OpInBoundsPtrAccessChain: {
                if (count < 4) return varies;
                root[w[2]] = rootOf(w[3]);
                uint64_t bits = get(address, w[3]);
                for (uint32_t k = 4; k < count; ++k) bits |= get(value, w[k]);
                merge(address, w[2], bits);
                break;
            }
            case spv::OpLoad:
                if (count < 4) return varies;
                merge(value, w[2], get(content, rootOf(w[3])) | get(address, w[3]));
                break;
            case spv::OpStore:
            case spv::OpCopyMemory: {
                if (count < 3) return varies;
                const uint32_t target = rootOf(w[1]);
                if (sharedStorage(storageOf(target))) return varies;
                const uint64_t source =
                    op == spv::OpStore ? get(value, w[2]) : get(content, rootOf(w[2])) | get(address, w[2]);
                merge(content, target, source | get(address, w[1]) | control);
                break;
            }
            case spv::OpPhi: {
                // Which value arrives depends on the branches that decide
                // which predecessor ran, and on those ending in a branch.
                if (vs.opcode(w[1]) == spv::OpTypePointer) return varies;
                uint64_t bits = 0;
                for (uint32_t k = 3; k + 1 < count; k += 2) {
                    bits |= get(value, w[k]);
                    auto parent = flow ? flow->index.find(w[k + 1]) : std::map<uint32_t, int>::const_iterator();
                    if (!flow || parent == flow->index.end()) return varies;
                    bits |= controlOf(parent->second) | get(value, flow->blocks[static_cast<size_t>(parent->second)].condition);
                }
                merge(value, w[2], bits);
                break;
            }
            default: {
                bool hasResult = false, hasType = false;
                spv::HasResultAndType(static_cast<spv::Op>(op), &hasResult, &hasType);
                if (!hasResult || !hasType || count < 3) break;
                // A pointer from anything else (OpSelect, a conversion)
                // has no known variable.
                if (op != spv::OpCopyObject && vs.opcode(w[1]) == spv::OpTypePointer) return varies;
                // Every operand that is a value or a pointer; a literal that
                // happens to equal an id only adds sources.
                uint64_t bits = 0;
                for (uint32_t k = 3; k < count; ++k)
                    bits |= get(value, w[k]) | (isPointer(w[k]) ? get(content, rootOf(w[k])) | get(address, w[k]) : 0);
                if (op == spv::OpCopyObject && count >= 4 && isPointer(w[3])) {
                    root[w[2]] = rootOf(w[3]);
                    merge(address, w[2], get(address, w[3]));
                }
                // Extended instructions (modf, frexp) may write through a pointer operand.
                if (op == spv::OpExtInst)
                    for (uint32_t k = 5; k < count; ++k)
                        if (isPointer(w[k])) {
                            if (sharedStorage(storageOf(rootOf(w[k])))) return varies;
                            merge(content, rootOf(w[k]), bits | control);
                        }
                merge(value, w[2], bits);
                break;
            }
            }
            i += count;
        }
    }
    // Refine flat outputs flow-sensitively so unconditional whole-variable
    // overwrites (including across helper calls) kill dead earlier stores.
    // kKeep marks whether a caller's incoming value of an output can survive to
    // function exit; a direct whole-variable store clears it.
    uint64_t bits = 0;
    if (!outputs.empty() && vs.vertexEntryCount == 1) {
        constexpr uint64_t kKeep = uint64_t{1} << 62;
        const std::vector<uint32_t> outList(outputs.begin(), outputs.end());
        const size_t nOut = outList.size();
        std::map<uint32_t, size_t> outIndex;
        std::vector<uint64_t> fallback(nOut);
        for (size_t o = 0; o < nOut; ++o) {
            outIndex[outList[o]] = o;
            fallback[o] = kKeep | get(content, outList[o]);
        }
        std::map<uint32_t, std::vector<uint64_t>> summaries;
        std::set<uint32_t> visiting;
        std::function<const std::vector<uint64_t>&(uint32_t)> summarize = [&](uint32_t fn) -> const std::vector<uint64_t>& {
            if (auto it = summaries.find(fn); it != summaries.end()) return it->second;
            auto flIt = flows.find(fn);
            if (visiting.count(fn) || flIt == flows.end() || flIt->second.blocks.empty() || flIt->second.everywhere ||
                !flIt->second.blocks[0].predecessors.empty())
                return fallback;
            visiting.insert(fn);
            const ControlFlow& fl = flIt->second;
            const size_t nBlocks = fl.blocks.size();
            std::vector<bool> vis(nBlocks, false);
            std::vector<int> stack = {0};
            vis[0] = true;
            while (!stack.empty()) {
                const int b = stack.back();
                stack.pop_back();
                for (int s : fl.blocks[static_cast<size_t>(b)].successors)
                    if (s >= 0 && !vis[static_cast<size_t>(s)]) vis[static_cast<size_t>(s)] = true, stack.push_back(s);
            }
            std::vector<std::vector<uint64_t>> outTaint(nBlocks, std::vector<uint64_t>(nOut, 0));
            for (int bPass = 0;; ++bPass) {
                if (bPass == 64) {
                    visiting.erase(fn);
                    return fallback;
                }
                bool blockChanged = false;
                for (size_t b = 0; b < nBlocks; ++b) {
                    if (!vis[b]) continue;
                    std::vector<uint64_t> cur(nOut, b == 0 ? kKeep : 0);
                    if (b != 0)
                        for (int p : fl.blocks[b].predecessors)
                            if (p >= 0 && vis[static_cast<size_t>(p)])
                                for (size_t o = 0; o < nOut; ++o) cur[o] |= outTaint[static_cast<size_t>(p)][o];
                    uint64_t control = get(called, fn);
                    for (int c : fl.blocks[b].controlledBy) control |= get(value, fl.blocks[static_cast<size_t>(c)].condition);
                    for (size_t i = fl.blocks[b].begin; i < fl.blocks[b].end; i += vertex[i] >> 16) {
                        const uint32_t count = vertex[i] >> 16, op = vertex[i] & 0xffff;
                        const uint32_t* w = &vertex[i];
                        if ((op == spv::OpStore || op == spv::OpCopyMemory) && count >= 3) {
                            if (auto it = outIndex.find(rootOf(w[1])); it != outIndex.end()) {
                                const uint64_t src = op == spv::OpStore ? get(value, w[2])
                                                                        : get(content, rootOf(w[2])) | get(address, w[2]);
                                if (w[1] == outList[it->second]) cur[it->second] = src | control;
                                else cur[it->second] |= src | get(address, w[1]) | control;
                            }
                        } else if (op == spv::OpFunctionCall && count >= 4) {
                            const std::vector<uint64_t>& sub = summarize(w[3]);
                            std::vector<uint8_t> passed(nOut, 0);
                            for (uint32_t k = 4; k < count; ++k)
                                if (isPointer(w[k]))
                                    if (auto it = outIndex.find(rootOf(w[k])); it != outIndex.end())
                                        passed[it->second] = 1, cur[it->second] |= get(content, outList[it->second]) | control;
                            for (size_t o = 0; o < nOut; ++o)
                                if (!passed[o])
                                    cur[o] = ((sub[o] & kKeep) ? cur[o] : 0) | (sub[o] & ~kKeep) | (sub[o] != kKeep ? control : 0);
                        } else if (op == spv::OpExtInst && count >= 5) {
                            for (uint32_t k = 5; k < count; ++k)
                                if (isPointer(w[k]))
                                    if (auto it = outIndex.find(rootOf(w[k])); it != outIndex.end())
                                        cur[it->second] |= get(content, outList[it->second]) | control;
                        }
                    }
                    if (cur != outTaint[b]) outTaint[b] = std::move(cur), blockChanged = true;
                }
                if (!blockChanged) break;
            }
            std::vector<uint64_t> fnOut(nOut, 0);
            bool hasReturn = false;
            for (size_t b = 0; b < nBlocks; ++b)
                if (vis[b] && fl.blocks[b].returns) {
                    hasReturn = true;
                    for (size_t o = 0; o < nOut; ++o) fnOut[o] |= outTaint[b][o];
                }
            visiting.erase(fn);
            return summaries[fn] = hasReturn ? std::move(fnOut) : fallback;
        };
        for (uint64_t s : summarize(vs.vertexEntry)) bits |= s & ~kKeep;
    } else {
        for (uint32_t id : outputs) bits |= get(content, id);
    }
    if (bits & kVaries) return varies;
    return {false, static_cast<uint32_t>(bits)};
}

uint32_t taskPayloadBytes(const std::vector<uint32_t>& spirv) {
    if (spirv.size() < 5) return 0;
    // Type id -> its instruction's words; constants for array lengths.
    std::unordered_map<uint32_t, std::vector<uint32_t>> types;
    std::unordered_map<uint32_t, uint32_t> constants;
    std::vector<uint32_t> payloadTypes;  // pointer type ids of the payload variables
    for (size_t at = 5; at < spirv.size();) {
        const uint32_t count = spirv[at] >> 16, op = spirv[at] & 0xffffu;
        if (!count || at + count > spirv.size()) break;
        const uint32_t* w = &spirv[at];
        switch (op) {
        case spv::OpTypeBool: case spv::OpTypeInt: case spv::OpTypeFloat: case spv::OpTypeVector: case spv::OpTypeMatrix:
        case spv::OpTypeArray: case spv::OpTypeStruct: case spv::OpTypePointer:
            types[w[1]].assign(w, w + count);
            break;
        case spv::OpConstant: case spv::OpSpecConstant:  // (a specialization constant's default, as SPIRV-Cross sizes it)
            if (count >= 4) constants[w[2]] = w[3];
            break;
        case spv::OpVariable:
            if (count >= 4 && w[3] == spv::StorageClassTaskPayloadWorkgroupEXT) payloadTypes.push_back(w[1]);
            break;
        default: break;
        }
        at += count;
    }
    struct Layout { uint64_t size = 0, align = 1; };
    std::function<Layout(uint32_t, int)> layout = [&](uint32_t id, int depth) -> Layout {
        auto it = types.find(id);
        if (it == types.end() || depth > 32) return {};
        const std::vector<uint32_t>& w = it->second;
        switch (w[0] & 0xffffu) {
        case spv::OpTypeBool: return {2, 2};  // (SPIRV-Cross keeps a payload's booleans as short)
        case spv::OpTypeInt: case spv::OpTypeFloat: return {w[2] / 8, w[2] / 8};
        case spv::OpTypeVector: {
            const Layout c = layout(w[2], depth + 1);
            const uint64_t n = w[3] == 3 ? 4 : w[3];
            return {c.size * n, c.size * n};
        }
        case spv::OpTypeMatrix: {
            const Layout c = layout(w[2], depth + 1);
            return {c.size * w[3], c.align};
        }
        case spv::OpTypeArray: {
            const Layout e = layout(w[2], depth + 1);
            const uint64_t stride = (e.size + e.align - 1) / e.align * e.align;
            return {stride * constants[w[3]], e.align};
        }
        case spv::OpTypeStruct: {
            Layout s;
            for (size_t m = 2; m < w.size(); ++m) {
                const Layout e = layout(w[m], depth + 1);
                s.size = (s.size + e.align - 1) / e.align * e.align + e.size;
                s.align = std::max(s.align, e.align);
            }
            s.size = (s.size + s.align - 1) / s.align * s.align;
            return s;
        }
        default: return {};
        }
    };
    uint64_t bytes = 0;
    for (uint32_t pointer : payloadTypes) {
        auto it = types.find(pointer);
        if (it == types.end() || it->second.size() < 4) continue;
        const Layout l = layout(it->second[3], 0);
        bytes = (bytes + l.align - 1) / l.align * l.align + l.size;
    }
    return static_cast<uint32_t>(std::min<uint64_t>(bytes, UINT32_MAX));
}

}  // namespace wmgl::shader
