#include "core/gpu_family.h"
#include "test.h"

using namespace wmgl;

namespace {

GpuProfile profile(int appleFamily, bool macos26) {
    GpuProfile gpu;
    gpu.appleFamily = appleFamily;
    gpu.metal3 = appleFamily >= 7;
    gpu.macos26 = macos26;
    return gpu;
}

}  // namespace

// Every Apple family on macOS 15 and 26: the features of a later family are
// off on earlier ones, whatever the OS. 4.7.0 took depth bounds from the OS
// alone, and M1 to M4 Macs on macOS 26 crashed at the first draw (#141).
TEST(gpu_family_features_per_family) {
    for (int family = 0; family <= 11; ++family) {
        for (bool macos26 : {false, true}) {
            const FamilyCaps caps = familyCaps(profile(family, macos26));
            const bool apple10 = macos26 && family >= 10;
            CHECK_EQ(caps.depthBounds, apple10);
            CHECK_EQ(caps.samplerLodBias, apple10);
            CHECK_EQ(caps.samplerReduction, apple10);
            CHECK_EQ(caps.nativeAtomic64MinMax, family >= 8);
            CHECK_EQ(caps.unalignedVertexFetch, family >= 4);
            CHECK_EQ(caps.metal3, family >= 7);
            CHECK_EQ(caps.meshGridThreadgroups, family >= 10 ? (1u << 22) - 1 : family == 9 ? (1u << 20) - 1 : 1024u);
        }
    }
}

// The Macs of #141's report and its fix, by name.
TEST(gpu_family_macos26_before_apple10) {
    for (int family : {7, 8, 9}) {  // M1, M2, M3 and M4
        const FamilyCaps caps = familyCaps(profile(family, true));
        CHECK(!caps.depthBounds);
        CHECK(!caps.samplerLodBias);
        CHECK(!caps.samplerReduction);
        CHECK(caps.metal3);
    }
    const FamilyCaps m5 = familyCaps(profile(10, true));
    CHECK(m5.depthBounds && m5.samplerLodBias && m5.samplerReduction);
    const FamilyCaps m5macos15 = familyCaps(profile(10, false));
    CHECK(!m5macos15.depthBounds && !m5macos15.samplerLodBias && !m5macos15.samplerReduction);
}

// A GPU that is not Apple's: Metal 3 from the device, no Apple family features.
TEST(gpu_family_not_apple) {
    GpuProfile gpu;
    gpu.metal3 = true;
    gpu.macos26 = true;
    const FamilyCaps caps = familyCaps(gpu);
    CHECK(caps.metal3);
    CHECK(!caps.depthBounds && !caps.nativeAtomic64MinMax && !caps.unalignedVertexFetch);
    CHECK_EQ(caps.meshGridThreadgroups, 1024u);
}

// WINEMETALGL_GPU_FAMILY lowers the family and never raises it.
TEST(gpu_family_limit) {
    CHECK_EQ(gpuFamilyLimit(nullptr), 0);
    CHECK_EQ(gpuFamilyLimit(""), 0);
    CHECK_EQ(gpuFamilyLimit("9"), 9);
    CHECK_EQ(gpuFamilyLimit("10"), 10);
    CHECK_EQ(gpuFamilyLimit("9x"), 0);
    CHECK_EQ(gpuFamilyLimit("-1"), 0);
    CHECK_EQ(gpuFamilyLimit("apple9"), 0);

    const GpuProfile m5 = profile(10, true);
    const GpuProfile asM3 = limitToFamily(m5, 9);
    CHECK_EQ(asM3.appleFamily, 9);
    CHECK(asM3.metal3 && asM3.macos26);
    CHECK(!familyCaps(asM3).depthBounds);
    const GpuProfile asM1 = limitToFamily(m5, 7);
    CHECK(!familyCaps(asM1).nativeAtomic64MinMax && familyCaps(asM1).metal3);
    CHECK(!limitToFamily(m5, 6).metal3);
    CHECK_EQ(limitToFamily(m5, 0).appleFamily, 10);

    const GpuProfile m3 = profile(9, true);
    CHECK_EQ(limitToFamily(m3, 10).appleFamily, 9);
    CHECK(!familyCaps(limitToFamily(m3, 10)).depthBounds);
}
