#include "core/metal/device.h"

#include "core/gpu_family.h"
#include "core/limits.h"

#include <cstdlib>
#include <cstring>
#include <atomic>
#include <mutex>

#include "core/metal/utility_shaders.h"
#include "core/util/log.h"

namespace wmgl {

namespace {
std::atomic<bool> g_deviceMade{false};
}

bool Device::made() { return g_deviceMade.load(std::memory_order_acquire); }

Device& Device::get() {
    static Device* device = new Device();
    return *device;
}

Device::Device() {
    device_ = MTLCreateSystemDefaultDevice();
    g_deviceMade.store(true, std::memory_order_release);
    if (!device_) {
        logBannerGpu(nullptr);
        WMGL_ERR(Gpu, "no Metal device");
        return;
    }
    std::strncpy(name_, device_.name.UTF8String, sizeof(name_) - 1);
    logBannerGpu(name_);
    WMGL_INFO(Driver, "WineMetalGL core on %s", name_);
    caps_.bcTextures = device_.supportsBCTextureCompression;
    caps_.astcTextures = [device_ supportsFamily:MTLGPUFamilyApple2];
    if (const char* v = std::getenv("WINEMETALGL_BC_TEXTURES"); v && (v[0] == '0' || !std::strcmp(v, "rgba"))) {
        // As on a GPU without BC: S3TC and RGTC are decoded or transcoded on
        // upload ("rgba": BC1 decoded too, not kept as ASTC).
        caps_.bcTextures = false;
        caps_.bcAsAstc = v[0] == '0';
    }
    if (const char* v = std::getenv("WINEMETALGL_BC_ASTC_DIFFERENCE"); v && *v) caps_.bcAstcDifference = std::clamp(std::atoi(v), 0, 255);
#if TARGET_OS_OSX
    caps_.depth24Stencil8 = device_.depth24Stencil8PixelFormatSupported;
#else
    caps_.depth24Stencil8 = false;  // iOS has no Depth24Unorm_Stencil8
#endif
    // The features that depend on the GPU family and the OS (core/gpu_family.h;
    // MTLGPUFamilyApple<n> by value, 1000 + n: older SDKs lack Apple9 and Apple10).
    GpuProfile gpu;
    for (int n = 10; n >= 1 && !gpu.appleFamily; --n)
        if ([device_ supportsFamily:static_cast<MTLGPUFamily>(1000 + n)]) gpu.appleFamily = n;
    gpu.metal3 = [device_ supportsFamily:MTLGPUFamilyMetal3];
    // macOS 26 reports itself as 16 to binaries built with older SDKs.
    gpu.macos26 = [NSProcessInfo.processInfo isOperatingSystemAtLeastVersion:(NSOperatingSystemVersion){16, 0, 0}];
    if (const int limit = gpuFamilyLimit(std::getenv("WINEMETALGL_GPU_FAMILY"))) {
        gpu = limitToFamily(gpu, limit);
        WMGL_WARN(Gpu, "WINEMETALGL_GPU_FAMILY=%d: the device taken as an Apple%d GPU", limit, gpu.appleFamily);
    }
    caps_.appleFamily = gpu.appleFamily;
    const FamilyCaps family = familyCaps(gpu);
    caps_.metal3 = family.metal3;
    limits::metal3().store(caps_.metal3);
#if !TARGET_OS_SIMULATOR && (defined(__MAC_26_0) || defined(__IPHONE_26_0))
    caps_.perVertexInputs = family.perVertexInputs && device_.supportsShaderBarycentricCoordinates;
#endif
    limits::perVertexInputs().store(caps_.perVertexInputs);
    caps_.meshShaders = caps_.metal3;
    caps_.meshGridThreadgroups = family.meshGridThreadgroups;
    caps_.unalignedVertexFetch = family.unalignedVertexFetch;
#if TARGET_OS_OSX
    caps_.uint32Multisample = true;
#endif
#if TARGET_OS_SIMULATOR
    caps_.tessellation = caps_.cubeArrays = caps_.astc3D = caps_.bufferTextures = caps_.hostMemoryBuffers = caps_.emptyPipelines = false;
    // The simulator reports an Apple GPU family but cannot read a render
    // target in a shader ("reading from a rendertarget is not supported").
    caps_.framebufferFetch = false;
    caps_.unalignedVertexFetch = false;
#else
    caps_.framebufferFetch = [device_ supportsFamily:MTLGPUFamilyApple1];
#endif
    {
        // Textures and samplers written into an argument buffer by their
        // resource ids: a fragment or compute shader's samplers past the
        // 16th (WINEMETALGL_ARGUMENT_SAMPLERS=0: as on a device without).
        const char* v = std::getenv("WINEMETALGL_ARGUMENT_SAMPLERS");
        limits::argumentSamplers().store(caps_.metal3 && !(v && v[0] == '0'));
    }
    limits::nativeAtomic64MinMax().store(family.nativeAtomic64MinMax);
    caps_.samplerBorderColor = true;
    {
        // Sampler LOD bias (setLodBias:), sampler reduction mode
        // (setReductionMode:) and depth bounds tests
        // (setDepthTestMinBound:maxBound:): macOS 26 and an Apple10 GPU
        // (FamilyCaps). Earlier GPUs on macOS 26 have the selectors, but
        // ignore the bias and the mode, and trap on depth bounds.
        MTLSamplerDescriptor* sampler = [MTLSamplerDescriptor new];
        const char* env = std::getenv("WINEMETALGL_SAMPLER_LOD_BIAS");
        caps_.samplerLodBias = family.samplerLodBias &&
                               [sampler respondsToSelector:NSSelectorFromString(@"setLodBias:")] &&
                               !(env && std::strcmp(env, "0") == 0);
#if TARGET_OS_SIMULATOR
        caps_.samplerLodBias = false;  // the simulator's samplers ignore the bias
#endif
        caps_.samplerReduction = family.samplerReduction &&
                                 [sampler respondsToSelector:NSSelectorFromString(@"setReductionMode:")];
        caps_.depthBounds = family.depthBounds;
        const char* offsets = std::getenv("WINEMETALGL_VERTEX_OFFSETS16");
        caps_.drawOffsets16 = std::strstr(name_, "Paravirtual") != nullptr || (offsets && std::strcmp(offsets, "1") == 0);
    }
    caps_.primitiveId = [device_ supportsFamily:MTLGPUFamilyApple7] || [device_ supportsFamily:MTLGPUFamilyMac2];
    caps_.rasterOrderGroups = device_.rasterOrderGroupsSupported;
    caps_.programmableSamplePositions = device_.programmableSamplePositionsSupported;
#if TARGET_OS_SIMULATOR
    caps_.rasterOrderGroups = false;
#endif
#if !TARGET_OS_SIMULATOR && (defined(__MAC_26_0) || defined(__IPHONE_26_0))
    if (@available(macOS 26.0, iOS 26.0, *)) {
        // Earlier SDKs lack the property, and systems before 26.4 do not say.
        const char* env = std::getenv("WINEMETALGL_SPARSE");
        caps_.placementSparse = caps_.metal3 && [device_ respondsToSelector:NSSelectorFromString(@"supportsPlacementSparse")] &&
                                [[(id)device_ valueForKey:@"supportsPlacementSparse"] boolValue] &&
                                !(env && std::strcmp(env, "0") == 0);
    }
#endif
    limits::placementSparse().store(caps_.placementSparse);
    caps_.workingSetBytes = device_.recommendedMaxWorkingSetSize;
    // A device that recommends nothing (the iOS simulator) is taken to have
    // half the memory there is, so no program is told the GPU has none.
    if (!caps_.workingSetBytes) caps_.workingSetBytes = NSProcessInfo.processInfo.physicalMemory / 2;
    caps_.maxBufferLength = device_.maxBufferLength;
    for (uint32_t samples : {1u, 2u, 4u, 8u}) {
        caps_.sampleCountSupported[samples] = [device_ supportsTextureSampleCount:samples];
        if (caps_.sampleCountSupported[samples]) caps_.maxSamples = samples;
    }
    WMGL_INFO(Gpu, "device %s: apple=%d metal3=%d bc=%d mesh=%d samplers=%d fbfetch=%d lodBias=%d depthBounds=%d offsets16=%d maxSamples=%u", name_,
              caps_.appleFamily, caps_.metal3, caps_.bcTextures, caps_.meshShaders, limits::maxFragmentTextureUnits(), caps_.framebufferFetch, caps_.samplerLodBias, caps_.depthBounds, caps_.drawOffsets16, caps_.maxSamples);
}

id<MTLLibrary> Device::utilityLibrary() {
    static std::mutex mutex;
    std::lock_guard<std::mutex> lock(mutex);
    if (!utility_) {
        NSError* error = nil;
        MTLCompileOptions* options = [MTLCompileOptions new];
        options.languageVersion = MTLLanguageVersion3_0;
        utility_ = [device_ newLibraryWithSource:[NSString stringWithUTF8String:kUtilityShaderSource]
                                         options:options
                                           error:&error];
        if (!utility_) WMGL_ERR(Pipeline, "utility shaders failed to compile: %s",
                                error.localizedDescription.UTF8String);
    }
    return utility_;
}

}  // namespace wmgl
