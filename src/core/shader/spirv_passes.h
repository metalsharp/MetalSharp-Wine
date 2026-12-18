// Small SPIR-V rewrites applied before SPIRV-Cross translates a stage to MSL.
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

namespace wmgl::shader {

// textureGatherOffsets (GL 4.0, GL_ARB_gpu_shader5): Metal's gather takes a
// single offset, so an OpImage(Dref)Gather with ConstOffsets becomes four
// gathers with one ConstOffset each, keeping the i0j0 texel (component w)
// of each, as GL defines the four-offset form. The sparse forms
// (GL_ARB_sparse_texture2) are resident if all four gathers are.
std::vector<uint32_t> lowerGatherOffsets(std::vector<uint32_t> spirv);

// GL_ARB_sparse_texture2: Metal's residency codes are those of other pages
// for formats whose pages are not square and for multisample textures. Every
// sampler and image uniform (or array of them) a sparse lookup reads gets a
// companion texture of floats, which is one where the texture has memory
// (SparseTexture::residency), loaded next to the lookup for the MSL backend.
struct ResidencyImages {
    std::unordered_map<uint32_t, uint32_t> lookups;    // result of a sparse lookup -> the companion it loads
    std::unordered_map<uint32_t, uint32_t> variables;  // a companion -> the variable of its texture
};
std::vector<uint32_t> addResidencyImages(std::vector<uint32_t> spirv, ResidencyImages& out);

// Storage (image load/store) cube and cube array images become 2D array
// images: Metal has no texture atomics on cubes, and GL addresses cube
// images by (x, y, layer-face) anyway. The draw path binds a 2D array view.
// imageSize results are adjusted back: (w, h) for cubes, (w, h, layers / 6)
// for cube arrays.
std::vector<uint32_t> cubeStorageImagesAs2DArrays(std::vector<uint32_t> spirv);

// Arrays of arrays of opaque types and of stage inputs and outputs, which
// MSL cannot declare, become one-dimensional arrays: access chains through
// every dimension index them at ((i0 * d1 + i1) * d2 + ...). A mesh shader's
// outputs keep their first dimension (the vertex or primitive). A variable
// used any other way (a partial access, a whole copy) is left as it is.
std::vector<uint32_t> flattenArraysOfArrays(std::vector<uint32_t> spirv);

// Storage images a stage only reads get NonWritable, and those it only
// writes NonReadable, so they become access::read or access::write Metal
// textures: a Metal function takes only 8 read_write textures. Atomics,
// images passed to functions and any other use keep both accesses.
std::vector<uint32_t> inferStorageImageAccess(std::vector<uint32_t> spirv);

// GL_NV_shader_atomic_float on images: Metal's texture atomics are on
// integer textures only. An r32f image a float atomic uses becomes an r32ui
// one, read and written through bit casts (the float atomics keep their
// float operands; the MSL backend casts their bits and loops a
// compare-exchange for the add). Its slot binds an R32Uint view of the
// texture (floatAtomicImageVariables names the variables).
// `named`: the names of images float atomics use in other stages of the
// program, retyped here as well (their slots bind R32Uint views). `failed`
// (if given) is set when one of those images is passed to a function: the
// module is left alone.
std::vector<uint32_t> retypeFloatAtomicImages(std::vector<uint32_t> spirv, const std::set<std::string>& named = {},
                                              bool* failed = nullptr);
std::set<uint32_t> floatAtomicImageVariables(const std::vector<uint32_t>& spirv, const std::set<std::string>& named = {});
// The names of the images float atomics use (OpName).
std::set<std::string> floatAtomicImageNames(const std::vector<uint32_t>& spirv);

// GL_ARB_gpu_shader_int64 varyings: Metal's stage inputs and outputs have no
// 64-bit integers. A vertex output or fragment input holding them becomes a
// private copy, passed between the stages as uints (an int64 as a uvec2, a
// 2-vector as a uvec4, 3- and 4-vectors as two uvec4s: the locations GL
// gives each), converted at the vertex shader's return and the fragment
// shader's start.
std::vector<uint32_t> int64VaryingsAsWords(std::vector<uint32_t> spirv);

// GL_NV_fragment_shader_barycentric: a fragment shader's pervertexNV inputs,
// arrays with a value per vertex of the primitive, become private copies
// filled at the shader's start from one input (an array of scalars or
// vectors) per location, which SPIRV-Cross declares as Metal's
// vertex_value<T>. Returns false, with the reason in `log`, for an input Metal has no
// per-vertex form of (64-bit types).
bool splitPerVertexInputs(std::vector<uint32_t>& spirv, std::string& log);

// GL_ARB_bindless_texture: samplers and images that are values (uniform
// and storage block members, the default block's handle uniforms, inputs,
// outputs, locals, parameters) become uvec2 handles, as GL defines them
// (low word in x). A texture or image instruction converts the handle it
// takes right before it (OpConvertUToSampledImageNV, OpConvertUToImageNV,
// with the added heap variable `wmgl_bindless` as a 4th operand, which the
// MSL backend reads); sampler2D(uvec2) and uvec2(sampler2D) become copies.
// An image converted for a read only is NonWritable, for a write only
// NonReadable. kBindlessHeapBlock names the heap's block type.
constexpr const char* kBindlessHeapBlock = "wmgl_BindlessHeap";
std::vector<uint32_t> lowerBindlessHandles(std::vector<uint32_t> spirv);

// GL_ARB_compute_variable_group_size: reads of the uniform `name` (the
// stand-in for gl_LocalGroupSizeARB) read the WorkgroupSize built-in input
// instead, MSL's [[threads_per_threadgroup]]: each dispatch's group size.
std::vector<uint32_t> variableGroupSizeAsBuiltin(std::vector<uint32_t> spirv, const std::string& name);

// Vertex inputs that alias, at the same location (GL allows it for vertex
// shader inputs: each reads the same generic attribute), become one: Metal
// takes an attribute index once. The widest of a location's scalar or vector
// inputs of one component type stays, and the others read its first
// components. SpaceEngine's orbits declare a vec3 and a vec2 at location 0.
std::vector<uint32_t> mergeAliasedVertexInputs(std::vector<uint32_t> spirv);

// What the flat inputs of `fragment` are computed from in `vertex`, the
// stage that feeds them. When nothing that differs between the vertices of
// a primitive reaches them other than vertex attributes, `perVertex` is
// false and `attribs` lists those attributes (bit = GL location). With each
// of them per instance or disabled, the vertices of a primitive then give
// the same flat values, so its provoking vertex makes no difference.
// Uniforms, constants, buffer and texture reads, gl_InstanceID,
// gl_BaseVertex, gl_BaseInstance and gl_DrawID are the same for every
// vertex of a primitive; gl_VertexID or a memory write makes `perVertex`
// true. A branch condition counts as a source of the stores and return
// values whose running it decides (control dependence). `attribute`
// gives the locations (bit = GL location) of the vertex input named
// `name`, false for an unknown name.
struct FlatSources {
    bool perVertex = true;
    uint32_t attribs = 0;
};
FlatSources flatVaryingSources(const std::vector<uint32_t>& vertex, const std::vector<uint32_t>& fragment,
                               const std::function<bool(const std::string& name, uint32_t& locations)>& attribute);

// GL_EXT_mesh_shader: the bytes of a task stage's payload (its
// taskPayloadSharedEXT variables) as MSL lays out the object_data the
// payload becomes (natural alignment, three-component vectors as four), or 0.
uint32_t taskPayloadBytes(const std::vector<uint32_t>& spirv);

}  // namespace wmgl::shader
