// The device capabilities that depend on the GPU's Apple family and the OS
// version, as a table the host tests check without a GPU. Metal of a newer
// OS can expose a call on GPUs of families that lack the feature: 4.7.0 took
// depth bounds from the OS version alone, and M1 to M4 Macs on macOS 26
// crashed at the first draw (metalsharp/WineMetalGL#141).
#pragma once

#include <cstdint>

namespace wmgl {

struct GpuProfile {
    // The newest MTLGPUFamilyApple<n> the device supports: 7 is M1, 8 M2,
    // 9 M3 and M4, 10 M5. 0: none (a GPU that is not Apple's).
    int appleFamily = 0;
    bool metal3 = false;   // MTLGPUFamilyMetal3
    bool macos26 = false;  // macOS 26 or later
};

struct FamilyCaps {
    // Mesh shaders, resource IDs (GL_ARB_bindless_texture), 64-bit atomics
    // (GL_NV_shader_atomic_int64) and samplers in argument buffers.
    bool metal3 = false;
    // maxTotalThreadgroupsPerMeshGrid: 2^20 - 1 on Apple9, 2^22 - 1 on
    // Apple10, 1024 on earlier GPUs (Metal feature set tables).
    uint32_t meshGridThreadgroups = 1024;
    bool nativeAtomic64MinMax = false;  // 64-bit atomic min and max: Apple8
    // Metal feature set tables: 1-byte alignment for vertex buffer layout
    // strides and attribute offsets from Apple4 on (4 bytes on Apple1-3 and Mac2).
    bool unalignedVertexFetch = false;
    // Metal feature set tables: depth bounds tests, sampler LOD bias and
    // sampler reduction modes need macOS 26 and an Apple10 GPU. Earlier
    // Apple GPUs on macOS 26 have the calls, but ignore the bias and the
    // reduction mode, and stop the process at a depth bounds call.
    bool depthBounds = false;
    bool samplerLodBias = false;
    bool samplerReduction = false;
    // Fragment inputs with a value per vertex of the primitive
    // (vertex_value, Metal shading language 4.0: macOS 26) and barycentric
    // coordinates, which Apple GPUs have from Apple7 on.
    bool perVertexInputs = false;
};

FamilyCaps familyCaps(const GpuProfile& gpu);

// WINEMETALGL_GPU_FAMILY=<n>: the device taken as an Apple<n> GPU, with the
// features of later families off, to test their fallbacks on a newer GPU (CI
// runs the GPU tests once per family). It never turns a feature on: a family
// past the device's leaves the device as it is. 0 (or unset): no limit.
int gpuFamilyLimit(const char* value);
GpuProfile limitToFamily(GpuProfile gpu, int family);

}  // namespace wmgl
