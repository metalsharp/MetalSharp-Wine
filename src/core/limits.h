// Implementation limits reported through glGet and enforced by validation.
#pragma once

#include <atomic>

#include "core/gl/types.h"

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif

namespace wmgl::limits {

// The iOS simulator's Metal refuses a texture wider than 8192 (it aborts in
// descriptor validation); every Apple GPU WineMetalGL runs on takes 16384.
#if defined(__APPLE__) && TARGET_OS_SIMULATOR
constexpr GLint kMaxTextureSize = 8192;
#else
constexpr GLint kMaxTextureSize = 16384;
#endif
constexpr GLint kMax3DTextureSize = 2048, kMaxArrayLayers = 2048;
// Combined limits cover the five graphics stages of GL 4.0 (5 x per stage).
constexpr GLint kMaxDrawBuffers = 8, kMaxVertexAttribs = 16, kMaxTextureUnitsPerStage = 16, kMaxCombinedTextureUnits = 96;
// Fragment and compute stages: 16 more in an argument buffer (shader/compiler.h),
// on a device whose argument buffers hold textures (Metal 3: not the
// paravirtual GPU of a macOS 15 virtual machine, which stays at 16).
constexpr GLint kMaxFragmentTextureUnits = 32;
inline std::atomic<bool>& argumentSamplers() {
    static std::atomic<bool> supported{true};
    return supported;
}
// GL_ARB_sparse_buffer's page: the largest the extension allows (sparse
// storage is allocated whole, see BufferStorage).
constexpr GLint kSparseBufferPageSize = 65536;
// 64-bit unsigned atomic min and max on device buffers (Apple8 and later):
// the shader compiler uses them for 64-bit atomics instead of locks where it
// can (GL_NV_shader_atomic_int64).
// A Metal 3 GPU (DeviceCaps::metal3): shaders may use the extensions only
// those offer (GL_NV_shader_atomic_int64, GL_ARB_bindless_texture).
inline std::atomic<bool>& metal3() {
    static std::atomic<bool> supported{true};
    return supported;
}
// GL_NV_fragment_shader_barycentric (DeviceCaps::perVertexInputs).
inline std::atomic<bool>& perVertexInputs() {
    static std::atomic<bool> supported{true};
    return supported;
}
// GL_ARB_sparse_texture2 and GL_ARB_sparse_texture_clamp (DeviceCaps::placementSparse).
inline std::atomic<bool>& placementSparse() {
    static std::atomic<bool> supported{true};
    return supported;
}
inline std::atomic<bool>& nativeAtomic64MinMax() {
    static std::atomic<bool> supported{false};
    return supported;
}
inline GLint maxFragmentTextureUnits() { return argumentSamplers().load() ? kMaxFragmentTextureUnits : kMaxTextureUnitsPerStage; }
// Varying components per stage interface (GL_MAX_*_INPUT/OUTPUT_COMPONENTS;
// four per location): the vertex outputs and geometry inputs at GL's
// minimum, the rest at 128.
constexpr GLint kMaxVertexOutputComponents = 64, kMaxGeometryInputComponents = 64, kMaxInterfaceComponents = 128;
constexpr GLint kMaxUniformBlocksPerStage = 14, kMaxCombinedUniformBlocks = 70, kMaxUniformBufferBindings = 84;
constexpr GLint kMaxUniformBlockSize = 65536, kMaxDefaultUniformComponents = 4096;
constexpr GLint kMaxTextureBufferSize = 1 << 27;
// GL 4.3 glTexBufferRange: the largest alignment GL allows, which every Metal
// texel buffer alignment divides.
constexpr GLint kTextureBufferOffsetAlignment = 256;
// Metal clamps a sampler's LOD bias just below 16, so 15 is the largest
// whole value it represents exactly (GL requires at least 2).
// GL_ARB_compute_shader (the values glslang's default resources declare).
constexpr GLint kMaxComputeWorkGroupCount = 65535, kMaxComputeWorkGroupInvocations = 1024;
constexpr GLint kMaxComputeWorkGroupSize[3] = {1024, 1024, 64};
// GL_ARB_compute_variable_group_size: the same bounds (a variable-size
// kernel's pipeline is made to fit 1024 threads, program.mm).
constexpr GLint kMaxComputeVariableGroupInvocations = 1024;
constexpr GLint kMaxComputeSharedMemorySize = 32768;
// What a compute shader's shared variables may take all the same, as on the
// desktop drivers that do not enforce the limit: past Metal's 32768 bytes of
// threadgroup memory they live in a buffer (shader/compiler.h,
// kSlotSharedMemory).
constexpr GLint kMaxComputeSharedMemoryAccepted = 1 << 20;
// GL_EXT_mesh_shader: Metal object and mesh functions, as MetalVulkan's
// VK_EXT_mesh_shader reports them. Task work groups (Metal's object grid)
// are as many as compute's. The mesh work groups a task work group launches
// are bounded per GPU family (DeviceCaps::meshGridThreadgroups); a draw
// without a task stage takes the extension's minimums, launched through an
// object function of the driver's own past Metal's mesh grid
// (shader::meshLaunched). The payload is object memory (16 KiB); SPIRV-Cross
// keeps a mesh's outputs, their counts and the triangle indices (16 bytes
// each) in threadgroup memory beside its shared variables, which split what
// is left; Metal takes 16 bytes of an object function's threadgroup memory.
constexpr GLint kMaxTaskWorkGroupCount = kMaxComputeWorkGroupCount;
constexpr GLint kMaxTaskWorkGroupTotalCount = 1 << 22;
constexpr GLint kMaxMeshWorkGroupCount = 65535, kMaxMeshWorkGroupTotalCount = 1 << 22;
constexpr GLint kMaxMeshWorkGroupInvocations = kMaxComputeWorkGroupInvocations;
constexpr GLint kMaxTaskPayloadSize = 16384;
constexpr GLint kMaxMeshOutputVertices = 256, kMaxMeshOutputPrimitives = 512;
constexpr GLint kMaxTaskSharedMemorySize = kMaxComputeSharedMemorySize - 16;
constexpr GLint kMaxMeshSharedMemorySize = (kMaxComputeSharedMemorySize - 8 - kMaxMeshOutputPrimitives * 16) / 2;
constexpr GLint kMaxPreferredMeshWorkGroupInvocations = 32;  // a SIMD-group
// Tessellation (GL 4.0): Metal allows 32 control points and factors up to 64.
constexpr GLint kMaxPatchVertices = 32, kMaxTessGenLevel = 64;
// GL 4.2 image load/store and atomic counters. Counters live in fragment,
// geometry (a compute kernel) and compute functions, whose Metal buffer
// slots have room for 8 counter buffers, and in vertex functions, which keep
// theirs in the storage block argument buffer (shader/compiler.h). Image
// units are binding points only; a stage takes 8 images that it reads and
// writes (Metal's read_write textures), and more that it only reads or only
// writes (shader/compiler.h), so the per-stage limits stay at 8.
constexpr GLint kMaxImageUnits = 16, kMaxImageUniformsPerStage = 8, kMaxCombinedImageUniforms = 48;
constexpr GLint kMaxAtomicCounterBufferBindings = 8, kMaxStageAtomicCounterBuffers = 8, kMaxStageAtomicCounters = 8;
constexpr GLint kMaxVertexAtomicCounterBuffers = 8;
constexpr GLint kMaxAtomicCounterBufferSize = 16384;
// GL 4.3 shader storage blocks: an argument buffer per stage function,
// emulated geometry and tessellation stages included (shader/compiler.h).
// kMaxShaderStorageBlockSize is the GL 4.3 / ES 3.1 minimum and the 32-bit
// address-space cap; 64-bit contexts report up to INT32_MAX bounded by
// DeviceCaps::maxBufferLength (api/get.mm).
constexpr GLint kMaxShaderStorageBufferBindings = 16, kMaxStageStorageBlocks = 16, kMaxCombinedStorageBlocks = 48;
constexpr GLint kMaxShaderStorageBlockSize = 1 << 27, kShaderStorageBufferOffsetAlignment = 16;
constexpr GLint kMaxCombinedShaderOutputResources = kMaxCombinedStorageBlocks + kMaxImageUniformsPerStage + kMaxDrawBuffers;
constexpr GLint kMaxUniformLocations = 1024;  // GL 4.3 explicit uniform locations
// GL 4.3 vertex attribute bindings (GL_MAX_VERTEX_ATTRIB_RELATIVE_OFFSET), GL 4.4 stride limit.
constexpr GLint kMaxVertexAttribRelativeOffset = 2047, kMaxVertexAttribStride = 2048;
constexpr GLint kMaxViewports = 16, kMaxGeometryShaderInvocations = 32;
constexpr GLfloat kMaxTextureLodBias = 15.0f, kMaxAnisotropy = 16.0f;

}  // namespace wmgl::limits
