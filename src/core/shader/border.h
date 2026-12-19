// Sampler border colours Metal cannot give (it has three: transparent black,
// opaque black and opaque white), and integer textures' border colours:
// clamp-to-border emulated in the shader.
//
// Every stage is translated with BorderMsl, which wraps each sample and
// gather of a non-arrayed 1D, 2D, 3D or rectangle texture in a macro named
// after the texture's Metal index (wmgl_bcs_N for samples, wmgl_bcg_N for
// gathers). The default definitions (addDefaultBorderMacros) keep only the
// sampled value, so the common path costs nothing. A draw that binds such a
// border uses a variant of the function (mslWithBorders) whose macros for
// those textures substitute the border colour where the filter footprint
// leaves the image along a CLAMP_TO_BORDER axis. The same path filters
// every lookup of a texture whose sampler has a TEXTURE_LOD_BIAS on Metal
// without sampler LOD bias (macOS 15), applying the bias itself (without
// anisotropy; cube maps keep the unbiased lookup).
//
// A depth comparison of such a texture also has a selector, wmgl_bcr_N(r,
// rc): r is the comparison as the shader makes it, rc the same with its
// reference clamped to [0, 1]. GL clamps the reference for fixed-point depth
// formats (GL 4.6 section 8.23.1), which Metal stores as Depth32Float and
// compares unclamped; a draw comparing against one uses a variant that
// selects rc.
#pragma once

#include <spirv_msl.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace wmgl::shader {

class BorderMsl : public spirv_cross::CompilerMSL {
public:
    using CompilerMSL::CompilerMSL;
    // Metal texture index of each non-array sampled image variable.
    std::unordered_map<uint32_t, uint32_t> textureSlots;
    // Renames functions and structs named like Metal standard library class,
    // alias, or variable templates (metal_functional's plus, minus, less, ...
    // and metal_type_traits's disjunction, conjunction, conditional, decay, ...),
    // which MSL finds ambiguous once "using namespace metal" is in effect.
    void renameMetalFunctionObjects();
    // An upper bound of the bytes the stage's shared (Workgroup) variables
    // take in MSL, each rounded up to 32: float3 takes 16 (12 in the arrays
    // SPIRV-Cross packs when the plain ones would not fit threadgroup memory).
    uint64_t sharedMemoryBytes();

protected:
    std::string to_texture_op(const spirv_cross::Instruction& i, bool sparse, bool* forward,
                              spirv_cross::SmallVector<uint32_t>& inherited_expressions) override;
};

// Moves a compute function's shared variables from threadgroup memory into
// buffer `slot` (kSlotSharedMemory), `groupBytes` for each work group. False
// when the MSL is not of the shape this rewrites.
bool sharedVariablesToBuffer(std::string& msl, uint64_t groupBytes, uint32_t slot);

// Defines the wrapping macros the MSL uses (after "using namespace metal;"),
// and the cube-map gradient level function (wmgl_cube_lod) when it is used.
void addDefaultBorderMacros(std::string& msl);

// One texture a draw samples with an emulated border.
struct BorderSlot {
    uint32_t texture = 0;     // Metal texture index in the stage
    char kind = 'f';          // texel type: 'f' (float, depth), 'i', 'u'
    uint32_t axes = 0;        // bits 0-2: S, T, R wrap to the border; 4-6: after mirroring once
                              // (GL_EXT_texture_mirror_clamp); 8-10: MIRROR_CLAMP_EXT's coordinate clamp
    uint32_t wrap = 0;        // 4 bits per axis: 0 border, 1 repeat, 2 mirrored repeat, 3 clamp to edge, 4 mirror clamp to edge,
                              // 5 mirror clamp to border
    bool magLinear = false, minLinear = false;
    int mip = 0;              // 0: no mipmaps, 1: nearest, 2: linear
    int reduction = 0;        // 0: weighted average, 1: minimum, 2: maximum (GL_ARB_texture_filter_minmax)
    bool rect = false;        // unnormalized coordinates
    float minLod = -1000.0f, maxLod = 1000.0f, lodBias = 0.0f;
    uint32_t compare = 0;     // GL compare function of a shadow sampler, 0: none
    bool always = false;      // filter every lookup here, not only at the border: the LOD bias
                              // where Metal's samplers have none (DeviceCaps::samplerLodBias)
    uint32_t border[4] = {};  // the GL border colour after the texture's swizzle (bits)
    bool emulate = true;      // the border or LOD bias is emulated (false: only clampReference)
    bool clampReference = false;  // comparisons against a fixed-point depth format: the reference clamped to [0, 1]
};

// The macro definitions a draw's border textures need in one stage
// (deterministic text: also the variant's cache key).
std::string borderDefinitions(const std::vector<BorderSlot>& slots, bool fragment);

// `msl` with the definitions of `definitions` in place of the defaults, and
// the emulation's helper functions.
std::string mslWithBorders(const std::string& msl, const std::string& definitions);

// Definitions are numbered from 1 as they first appear (pipeline keys hold
// the number); 0 is none.
uint16_t borderVariantId(const std::string& definitions);
std::string borderVariantDefinitions(uint16_t id);
// borderVariantId(borderDefinitions(slots, fragment)), remembered by the
// slots themselves: draws that sample such textures ask every time, and
// writing the definitions out cost more than the rest of the draw's sampler
// setup (Counter-Strike: Global Offensive's shadow maps).
uint16_t borderVariantIdFor(const std::vector<BorderSlot>& slots, bool fragment);

}  // namespace wmgl::shader
