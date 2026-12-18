#include "core/gpu_family.h"

#include <algorithm>
#include <cstdlib>

namespace wmgl {

FamilyCaps familyCaps(const GpuProfile& gpu) {
    FamilyCaps caps;
    caps.metal3 = gpu.metal3;
    caps.meshGridThreadgroups = gpu.appleFamily >= 10 ? (1u << 22) - 1 : gpu.appleFamily >= 9 ? (1u << 20) - 1 : 1024u;
    caps.nativeAtomic64MinMax = gpu.appleFamily >= 8;
    caps.unalignedVertexFetch = gpu.appleFamily >= 4;
    const bool apple10 = gpu.macos26 && gpu.appleFamily >= 10;
    caps.depthBounds = caps.samplerLodBias = caps.samplerReduction = apple10;
    caps.perVertexInputs = gpu.macos26 && gpu.appleFamily >= 7;
    return caps;
}

int gpuFamilyLimit(const char* value) {
    if (!value || !*value) return 0;
    char* end = nullptr;
    const long family = std::strtol(value, &end, 10);
    if (*end || family < 0 || family > 99) return 0;
    return static_cast<int>(family);
}

GpuProfile limitToFamily(GpuProfile gpu, int family) {
    if (family <= 0) return gpu;
    gpu.appleFamily = std::min(gpu.appleFamily, family);
    // Metal 3 GPUs are Apple7 and later (and Macs' AMD and Intel GPUs).
    if (family < 7) gpu.metal3 = false;
    return gpu;
}

}  // namespace wmgl
