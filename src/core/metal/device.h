// The Metal device shared by every WineMetalGL context, plus the device
// capabilities that decide GL limits and format support.
#pragma once

#import <Metal/Metal.h>

#include <cstdint>

namespace wmgl {

struct DeviceCaps {
    bool bcTextures = false;            // BC1-7 (S3TC, RGTC, BPTC); without it they are decoded on upload
    bool astcTextures = false;          // ASTC LDR (Apple GPUs)
    bool bcAsAstc = true;               // without bcTextures: S3TC kept as ASTC (WINEMETALGL_BC_TEXTURES=rgba: as RGBA8)
    int bcAstcDifference = 3;            // how far (of 255) BC2 and BC3 kept as ASTC may be off (WINEMETALGL_BC_ASTC_DIFFERENCE)
    bool depth24Stencil8 = false;       // never on Apple GPUs; emulated with D32F_S8
    bool meshShaders = false;           // Metal 3 mesh pipelines (geometry-shader emulation)
    // A Metal 3 GPU: resource IDs (bindless handles) and MSL 3.2's device
    // fences (64-bit atomics). Not the GPU of macOS 15 virtual machines.
    bool metal3 = false;
    bool perVertexInputs = false;  // GL_NV_fragment_shader_barycentric (FamilyCaps)
    // The newest Apple GPU family (7 M1 ... 10 M5; core/gpu_family.h), after
    // WINEMETALGL_GPU_FAMILY.
    int appleFamily = 0;
    // Threadgroups an object function may launch in one mesh grid
    // (maxTotalThreadgroupsPerMeshGrid; GL_EXT_mesh_shader's mesh work groups per task work group).
    uint32_t meshGridThreadgroups = 1024;
    bool framebufferFetch = false;      // programmable blending (logic op emulation)
    // What every GPU the driver runs on has but the iOS simulator's, which
    // aborts the process where one is used: without one the driver refuses
    // or takes another path.
    bool tessellation = true;           // Metal's tessellator (without: every patch on the CPU)
    bool cubeArrays = true;             // cube map array textures
    bool astc3D = true;                 // 3D textures of ASTC blocks
    bool bufferTextures = true;         // textures over a shared buffer's memory (texture buffers, buffer images)
    bool hostMemoryBuffers = true;      // buffers over memory the driver did not allocate
    bool emptyPipelines = true;         // render pipelines with no attachment
    // Views of multisample textures as R32Uint or RG32Uint (macOS; iOS GPUs
    // do not multisample those: glClearTexImage views them as RGBA8Uint or
    // RGBA16Uint there).
    bool uint32Multisample = false;
    bool samplerBorderColor = false;
    // MTLSamplerDescriptor.lodBias that works (macOS 26, Apple10). Without it, samplers with a
    // TEXTURE_LOD_BIAS are filtered in the shader (core/shader/border.h).
    // WINEMETALGL_SAMPLER_LOD_BIAS=0 turns it off, to test that path.
    bool samplerLodBias = false;
    // Metal keeps only 16 bits of a draw's vertex start and base vertex:
    // "Apple Paravirtual device", the GPU of macOS virtual machines (CI
    // runners) on macOS 15, measured (vertexStart 65536 and base vertices
    // -32769 or 65536 draw from the wrong vertices). Draws past that take
    // their vertex numbers from indices (DrawState::issue).
    // WINEMETALGL_VERTEX_OFFSETS16=1 turns it on, to test that path.
    bool drawOffsets16 = false;
    bool unalignedVertexFetch = false;  // 1-byte vertex stride and attribute offset alignment (Apple4+)
    bool primitiveId = false;
    bool rasterOrderGroups = false;     // fragment shader interlock (GL_ARB_fragment_shader_interlock)
    bool samplerReduction = false;      // MTLSamplerDescriptor.reductionMode (macOS 26, Apple10)
    bool depthBounds = false;           // setDepthTestMinBound:maxBound: (macOS 26, Apple10)
    bool programmableSamplePositions = false;  // render passes' setSamplePositions:count: (GL_ARB_sample_locations)
    // Buffers and textures that take memory page by page (metal/sparse.h):
    // supportsPlacementSparse, which macOS 26.4 has.
    // WINEMETALGL_SPARSE=0 turns it off, to test without.
    bool placementSparse = false;
    uint32_t maxTextureSize2D = 16384;
    uint32_t maxTextureSize3D = 2048;
    uint32_t maxTextureLayers = 2048;
    uint32_t maxColorAttachments = 8;
    uint32_t maxSamples = 4;            // highest power of two supported for colour and depth
    uint64_t workingSetBytes = 0;       // recommendedMaxWorkingSetSize
    uint64_t maxBufferLength = 0;       // MTLDevice.maxBufferLength
    bool sampleCountSupported[9] = {};  // index = sample count (1, 2, 4, 8)
};

class Device {
public:
    // Made by the first call, not when the core initializes: Metal takes a
    // shader cache path only before a process's first device, so a process
    // that never draws must not make one (issue #121).
    static Device& get();
    // Whether get() has been called.
    static bool made();

    id<MTLDevice> mtl() const { return device_; }
    const DeviceCaps& caps() const { return caps_; }
    const char* name() const { return name_; }

    // Compute pipeline / render pipeline helpers for internal utility shaders.
    id<MTLLibrary> utilityLibrary();

private:
    Device();
    id<MTLDevice> device_;
    id<MTLLibrary> utility_ = nil;
    DeviceCaps caps_;
    char name_[128] = {};
};

}  // namespace wmgl
