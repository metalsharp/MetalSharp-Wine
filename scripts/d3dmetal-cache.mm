// SPDX-License-Identifier: GPL-3.0-only
// Adapted from Mathias Kowoll's MacGameFix PR 393 (including tlzxsun's PR 392),
// fixes/pbz-pipeline-cache/rosetta_pipeline_cache.mm. See d3dmetal-cache.mk.
// Wine sets the Unix environment and program name after starting its inner loader.
// Check both here, when D3DMetal has actually obtained a device.
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>

extern "C" void pbz_pipeline_cache_configure(const char *prefix, const char *off, const char *cap, const char *root);
extern "C" void pbz_pipeline_cache_identify(const void *d3dmetal, const char *path);
extern "C" void pbz_pipeline_cache_start(const char *game);
extern "C" void pbz_pipeline_cache_finish_within(const char *why, double seconds);

namespace {

std::atomic<bool> started;

void finish_at_exit()
{
    // The wineserver allows little time for the last writes.
    pbz_pipeline_cache_finish_within("the game ended", 0.3);
}

void start_for(const void *caller)
{
    if (started.load()) return;
    // The upstream archive setup uses the macOS 26 Metal APIs.
    if (!__builtin_available(macOS 26.0, *)) return;
    const char *lane = std::getenv("GRAPHICS_BACKEND");
    const char *mode = std::getenv("METALSHARP_PIPELINE_CACHE");
    if (!lane || strcasecmp(lane, "d3dmetal") || !mode) return;
    const bool classic = !std::strcmp(mode, "1");
    if (!classic && std::strcmp(mode, "full")) return;

    Dl_info info;
    if (!dladdr(caller, &info) || !info.dli_fname) return;
    const char *name = std::strrchr(info.dli_fname, '/');
    if (!name || std::strcmp(name, "/D3DMetal") || started.exchange(true)) return;

    // Keep the default path private to MetalSharp. Never take a deletion root from launch.env.
    const char *root = "metalsharp-wine";
#ifdef METALSHARP_CACHE_TEST
    root = std::getenv("METALSHARP_CACHE_TEST_ROOT");
    if (!root || *root != '/') std::abort();
#endif
    pbz_pipeline_cache_configure("metalsharp", "METALSHARP_PIPELINE_CACHE",
                                 "METALSHARP_PIPELINE_CACHE_MAX_MB", root);
    pbz_pipeline_cache_identify(info.dli_fbase, info.dli_fname);
    pbz_pipeline_cache_start(getprogname());
    std::atexit(finish_at_exit);
}

id<MTLDevice> interposed_create_device(void)
{
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (device) start_for(__builtin_return_address(0));
    return device;
}

NSArray<id<MTLDevice>> *interposed_copy_devices(void)
{
    NSArray<id<MTLDevice>> *devices = MTLCopyAllDevices();
    if (devices.count) start_for(__builtin_return_address(0));
    return devices;
}

} // namespace

/* dyld's interposing: every other image's calls come here; this image's own go to Metal. */
__attribute__((used, section("__DATA,__interpose"))) static const struct
{
    const void *replacement;
    const void *original;
} interposers[] = {
    {reinterpret_cast<const void *>(interposed_create_device), reinterpret_cast<const void *>(MTLCreateSystemDefaultDevice)},
    {reinterpret_cast<const void *>(interposed_copy_devices), reinterpret_cast<const void *>(MTLCopyAllDevices)},
};
