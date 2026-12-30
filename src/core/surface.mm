#include "core/surface.h"

#import <CoreGraphics/CoreGraphics.h>
// The iOS Simulator's SDK has no MetalFX: there, back buffers are stretched.
#if __has_include(<MetalFX/MetalFX.h>)
#import <MetalFX/MetalFX.h>
#define WMGL_METALFX 1
#else
#define WMGL_METALFX 0
#endif
#include <dlfcn.h>
#include <mach/mach_time.h>

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>

#include "core/metal/command_stream.h"
#include "core/metal/device.h"
#include "core/stats.h"
#include "core/util/log.h"
#include "core/util/metalfx_config.h"
#include "core/util/thread_qos.h"

namespace wmgl {

namespace {

bool metalFxSupported() {
#if WMGL_METALFX
    return [MTLFXSpatialScalerDescriptor supportsDevice:Device::get().mtl()];
#else
    return false;
#endif
}

// Draws a grown back buffer from the frame it replaces: the old texel where it
// overlaps, the nearest edge texel beyond it. Both sides are read and written
// as stored bytes (RGBA8Unorm), so an sRGB back buffer is not converted twice.
id<MTLRenderPipelineState> extendPipeline() {
    static id<MTLRenderPipelineState> pipeline = nil;
    static std::once_flag once;
    std::call_once(once, [] {
        id<MTLLibrary> library = Device::get().utilityLibrary();
        MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
        desc.vertexFunction = [library newFunctionWithName:@"wmgl_clear_vs"];
        desc.fragmentFunction = [library newFunctionWithName:@"wmgl_extend_fs"];
        desc.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA8Unorm;
        NSError* error = nil;
        pipeline = [Device::get().mtl() newRenderPipelineStateWithDescriptor:desc error:&error];
        if (!pipeline) WMGL_ERR(Pipeline, "resize fill pipeline: %s", error.localizedDescription.UTF8String);
    });
    return pipeline;
}

// The stored bytes of an RGBA8 texture, sRGB or not.
id<MTLTexture> storedBytes(id<MTLTexture> texture) {
    return texture.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB
               ? [texture newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm]
               : texture;
}

}  // namespace

namespace {

std::string readFile(const char* path) {
    std::string text;
    if (FILE* f = std::fopen(path, "rb")) {
        char buffer[4096];
        size_t n;
        while ((n = std::fread(buffer, 1, sizeof(buffer), f)) > 0) text.append(buffer, n);
        std::fclose(f);
    }
    return text;
}

// The MetalFX upscale factor of window back buffers (1: off); see
// metalFxFactor. The Wine installation's etc/dxmt.conf is next to the lib
// directory holding the core (lib/wine/<arch>-unix/libwinemetalgl.dylib).
// MetalSharp Wine decides it itself: it shows a game with MetalFX on a
// display of the main display's size divided by the factor, and its ntdll
// says by how much (1 for no MetalFX), so the back buffers upscale to the
// display.
float windowUpscale() {
    static const float factor = [] {
        MetalFxSettings settings;
        settings.winemetalgl = std::getenv("WINEMETALGL_METALFX");
#if TARGET_OS_OSX  // (Wine runs on macOS; iOS has no CGDisplay.)
        using MetalFxScale = double (*)();
        using MetalFxSize = int (*)(unsigned, unsigned, unsigned*, unsigned*);
        if (auto wine = reinterpret_cast<MetalFxScale>(dlsym(RTLD_DEFAULT, "ntdll_get_metalfx_scale"))) {
            settings.wine = wine();
            // The display Wine shows keeps the main display's exact aspect
            // ratio, so its size is near the factor's; upscale by the ratio
            // it took.
            auto size = reinterpret_cast<MetalFxSize>(dlsym(RTLD_DEFAULT, "ntdll_metalfx_size"));
            if (CGDisplayModeRef mode = settings.wine > 1 && size ? CGDisplayCopyDisplayMode(CGMainDisplayID()) : nullptr) {
                const unsigned width = static_cast<unsigned>(CGDisplayModeGetWidth(mode));
                const unsigned height = static_cast<unsigned>(CGDisplayModeGetHeight(mode));
                unsigned shownWidth = 0, shownHeight = 0;
                if (size(width, height, &shownWidth, &shownHeight) && shownWidth)
                    settings.wine = static_cast<double>(width) / shownWidth;
                CGDisplayModeRelease(mode);
            }
        }
#endif
        settings.swapchain = std::getenv("DXMT_METALFX_SPATIAL_SWAPCHAIN");
        settings.config = std::getenv("DXMT_CONFIG");
        if (const char* file = std::getenv("DXMT_CONFIG_FILE")) {
            settings.configFile = readFile(file);
        } else {
            Dl_info info;
            char resolved[PATH_MAX];
            if (dladdr(reinterpret_cast<const void*>(&readFile), &info) && info.dli_fname &&
                realpath(info.dli_fname, resolved)) {
                std::string path = resolved;
                for (int up = 0; up < 4; ++up) path = path.substr(0, path.find_last_of('/'));
                settings.configFile = readFile((path + "/etc/dxmt.conf").c_str());
            }
        }
        const float f = metalFxFactor(settings);
        if (f <= 1.0f) return 1.0f;
        if (!metalFxSupported()) {
            WMGL_WARN(Surface, "MetalFX spatial upscaling (x%.2f) is not supported on this device", f);
            return 1.0f;
        }
        WMGL_INFO(Surface, "MetalFX spatial upscaling of window back buffers: x%.2f", f);
        return f;
    }();
    return factor;
}

}  // namespace

const std::vector<wmgl_pixel_format>& pixelFormats() {
    static const std::vector<wmgl_pixel_format> formats = [] {
        std::vector<wmgl_pixel_format> list;
        struct DepthStencil { int depth, stencil; };
        const DepthStencil depthStencil[] = {{24, 8}, {24, 0}, {32, 8}, {0, 0}, {16, 0}};
        const int samples[] = {0, 2, 4};
        // Window formats first (win32u requires on-screen formats to precede the rest).
        for (int pbuffer = 0; pbuffer < 2; ++pbuffer) {
            for (int srgb = 0; srgb < 2; ++srgb)
                for (int ms : samples)
                    for (const DepthStencil& ds : depthStencil)
                        for (int doubleBuffer = 1; doubleBuffer >= 0; --doubleBuffer) {
                            if (pbuffer && doubleBuffer) continue;
                            wmgl_pixel_format f = {};
                            f.draw_to_window = !pbuffer;
                            f.draw_to_pbuffer = pbuffer;
                            f.double_buffer = doubleBuffer;
                            // RGBA8: 32 with its alpha, as Windows drivers count it (and WGL_COLOR_BITS_ARB 32,
                            // which Minecraft asks for, matches).
                            f.color_bits = 32;
                            f.red_bits = f.green_bits = f.blue_bits = f.alpha_bits = 8;
                            f.red_shift = 16; f.green_shift = 8; f.blue_shift = 0; f.alpha_shift = 24;
                            f.depth_bits = ds.depth;
                            f.stencil_bits = ds.stencil;
                            f.sample_buffers = ms ? 1 : 0;
                            f.samples = ms;
                            f.srgb_capable = srgb;
                            f.max_pbuffer_width = f.max_pbuffer_height = 16384;
                            f.max_pbuffer_pixels = 16384 * 16384;
                            list.push_back(f);
                        }
            // RGB565 without depth, stencil or samples (OpenGL ES's
            // rgb565d0s0ms0 configuration): RGBA8 storage, alpha one.
            for (int doubleBuffer = 1; doubleBuffer >= 0; --doubleBuffer) {
                if (pbuffer && doubleBuffer) continue;
                wmgl_pixel_format f = {};
                f.draw_to_window = !pbuffer;
                f.draw_to_pbuffer = pbuffer;
                f.double_buffer = doubleBuffer;
                f.color_bits = 16;
                f.red_bits = 5;
                f.green_bits = 6;
                f.blue_bits = 5;
                f.red_shift = 11; f.green_shift = 5; f.blue_shift = 0;
                f.max_pbuffer_width = f.max_pbuffer_height = 16384;
                f.max_pbuffer_pixels = 16384 * 16384;
                list.push_back(f);
            }
        }
        return list;
    }();
    return formats;
}

unsigned onscreenPixelFormatCount() {
    static const unsigned count = [] {
        unsigned n = 0;
        for (const auto& f : pixelFormats()) n += f.draw_to_window;
        return n;
    }();
    return count;
}

Surface::Surface(CAMetalLayer* layer, int format, int width, int height)
    : layer_(layer), format_(format), width_(std::max(1, width)), height_(std::max(1, height)) {
    if (format_ < 1 || format_ > static_cast<int>(pixelFormats().size())) format_ = 1;
    samples_ = std::max(1, pixelFormat().samples);
    if (layer_) {
        layer_.device = Device::get().mtl();
        layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
        layer_.framebufferOnly = YES;
        layer_.maximumDrawableCount = 3;
#if TARGET_OS_OSX
        layer_.displaySyncEnabled = YES;
#endif
    }
    if (layer_) upscale_ = windowUpscale();
    sizeDrawable();
    allocate();
}

// Swap interval 0 (see surface.h).
struct Surface::Mailbox {
    static constexpr int kSlots = 3;
    static constexpr int kMaxPending = 2;
    enum State { Free, Pending, Ready, Presenting };
    std::mutex mutex;
    std::condition_variable changed;
    NSUInteger width = 0, height = 0;
    MTLPixelFormat pixelFormat = MTLPixelFormatInvalid;
    id<MTLTexture> slots[kSlots] = {};
    State state[kSlots] = {Free, Free, Free};
    uint64_t sequence[kSlots] = {};
    uint64_t nextSequence = 1;
    bool stop = false;
    id<MTLCommandQueue> queue = nil;
    std::thread thread;
};

Surface::~Surface() {
    if (pendingBlitStream_) {
        pendingBlitStream_->clearSurfaceBlit();
        pendingBlitStream_ = nullptr;
        pendingBlit_ = nil;
    }
    stopMailbox();
}

void Surface::stopMailbox() {
    if (!mailbox_) return;
    {
        std::lock_guard<std::mutex> lock(mailbox_->mutex);
        mailbox_->stop = true;
    }
    mailbox_->changed.notify_all();
    if (mailbox_->thread.joinable()) mailbox_->thread.join();
    // Wait for presents still running on the GPU (their handlers touch the mailbox).
    std::unique_lock<std::mutex> lock(mailbox_->mutex);
    mailbox_->changed.wait(lock, [&] {
        for (Mailbox::State st : mailbox_->state)
            if (st == Mailbox::Presenting || st == Mailbox::Pending) return false;
        return true;
    });
    lock.unlock();
    mailbox_.reset();
}

void Surface::allocate() {
    id<MTLDevice> device = Device::get().mtl();
    const wmgl_pixel_format& pf = pixelFormat();
    MTLTextureDescriptor* desc = [MTLTextureDescriptor
        texture2DDescriptorWithPixelFormat:pf.srgb_capable ? MTLPixelFormatRGBA8Unorm_sRGB : MTLPixelFormatRGBA8Unorm
                                     width:width_
                                    height:height_
                                 mipmapped:NO];
    desc.storageMode = MTLStorageModePrivate;
    // Only sRGB views of these (linearColor): no format views, which would
    // turn off lossless compression of the back buffer.
    desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
    if (samples_ > 1) {
        MTLTextureDescriptor* ms = [desc copy];
        ms.textureType = MTLTextureType2DMultisample;
        ms.sampleCount = samples_;
        ms.usage = MTLTextureUsageRenderTarget;
        color_ = [device newTextureWithDescriptor:ms];
        resolve_ = [device newTextureWithDescriptor:desc];
    } else {
        color_ = [device newTextureWithDescriptor:desc];
        resolve_ = nil;
    }
    color_.label = @"default framebuffer";
    depthStencil_ = depthResolve_ = nil;
    freshDepthStencil_ = true;
    if (pf.depth_bits || pf.stencil_bits) {
        MTLPixelFormat dsFormat = pf.stencil_bits ? MTLPixelFormatDepth32Float_Stencil8
                                  : pf.depth_bits == 16 ? MTLPixelFormatDepth16Unorm
                                                        : MTLPixelFormatDepth32Float;
        if (!pf.depth_bits) dsFormat = MTLPixelFormatStencil8;
        MTLTextureDescriptor* ds = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:dsFormat
                                                                                       width:width_
                                                                                      height:height_
                                                                                   mipmapped:NO];
        ds.storageMode = MTLStorageModePrivate;
        ds.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        if (samples_ > 1) {
            ds.textureType = MTLTextureType2DMultisample;
            ds.sampleCount = samples_;
        }
        depthStencil_ = [device newTextureWithDescriptor:ds];
        depthStencil_.label = @"default depth/stencil";
    }
}

void Surface::resize(int width, int height, CommandStream* stream) {
    width = std::max(1, width);
    height = std::max(1, height);
    std::lock_guard<std::mutex> lock(mutex_);
    if (width == width_ && height == height_) return;
    id<MTLTexture> oldColor = color_;
    if (pendingBlit_) {
        if (pendingBlitStream_) pendingBlitStream_->clearSurfaceBlit();
        oldColor = pendingBlit_;
        pendingBlit_ = nil;
        pendingBlitStream_ = nullptr;
    }
    width_ = width;
    height_ = height;
    sizeDrawable();
    allocate();
    // Keep the overlapping contents: Wine reports a resize right before the
    // swap that presents the frame drawn at the old size.
    if (!oldColor || oldColor.sampleCount != color_.sampleCount) return;
    // A grown buffer has texels the old frame does not cover, and a swap before
    // the application draws at the new size would show them undefined (magenta
    // on Apple GPUs). They get the old frame's nearest edge texels instead.
    const bool grown = color_.width > oldColor.width || color_.height > oldColor.height;
    id<MTLRenderPipelineState> extend = grown && samples_ == 1 ? extendPipeline() : nil;
    if (grown)
        WMGL_TRACE(Surface, "back buffer %lux%lu -> %dx%d, grown area %s", static_cast<unsigned long>(oldColor.width),
                   static_cast<unsigned long>(oldColor.height), width_, height_, extend ? "edge-filled" : "cleared");
    id<MTLTexture> dstColor = oldColor.pixelFormat == color_.pixelFormat ? color_ : linearColor();
    const MTLSize size = MTLSizeMake(std::min<NSUInteger>(oldColor.width, dstColor.width),
                                     std::min<NSUInteger>(oldColor.height, dstColor.height), 1);
    auto copy = [&](CommandStream& s) {
        if (extend) {
            // One pass writes the whole new buffer, the overlap included.
            s.resolvePendingClear();
            s.endEncoder();
            MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = linearColor();
            pass.colorAttachments[0].loadAction = MTLLoadActionDontCare;
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            id<MTLRenderCommandEncoder> encoder = [s.commandBuffer() renderCommandEncoderWithDescriptor:pass];
            [encoder setRenderPipelineState:extend];
            const float depth[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            [encoder setVertexBytes:depth length:sizeof(depth) atIndex:0];
            [encoder setFragmentTexture:storedBytes(oldColor) atIndex:0];
            [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
            [encoder endEncoding];
            return;
        }
        if (grown) {
            // A multisampled buffer cannot be read by a shader: black beyond the old frame.
            s.resolvePendingClear();
            s.endEncoder();
            MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
            pass.colorAttachments[0].texture = color_;
            pass.colorAttachments[0].loadAction = MTLLoadActionClear;
            pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
            pass.colorAttachments[0].storeAction = MTLStoreActionStore;
            [[s.commandBuffer() renderCommandEncoderWithDescriptor:pass] endEncoding];
        }
        [s.blit() copyFromTexture:oldColor sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:size toTexture:dstColor destinationSlice:0 destinationLevel:0
                destinationOrigin:MTLOriginMake(0, 0, 0)];
    };
    if (stream) {
        copy(*stream);
        return;
    }
    static Queue* queue = new Queue();
    CommandStream own(*queue);
    copy(own);
    own.flush();
}

void Surface::setSwapInterval(int interval) {
    interval_ = interval;
#if TARGET_OS_OSX
    if (layer_) layer_.displaySyncEnabled = interval != 0;
#endif  // iOS layers always wait for the display
}

void Surface::setRefreshPeriod(double seconds) {
    if (!(seconds > 0.0 && seconds < 1.0)) seconds = 0.0;
    if (refreshPeriod_.exchange(seconds, std::memory_order_relaxed) != seconds && seconds > 0.0)
        WMGL_INFO(Surface, "%p: on a screen refreshing at %.3f Hz", static_cast<void*>(this), 1.0 / seconds);
}

id<MTLTexture> Surface::linearColor() {
    if (color_.pixelFormat != MTLPixelFormatRGBA8Unorm_sRGB) return color_;
    if (!linearColor_ || linearColor_.parentTexture != color_)
        linearColor_ = [color_ newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
    return linearColor_;
}

void Surface::describe(RenderTargetDesc& target) const {
    target = RenderTargetDesc();
    target.color[0].texture = color_;
    if (depthStencil_) {
        if (hasDepth()) target.depth.texture = depthStencil_;
        if (hasStencil()) target.stencil.texture = depthStencil_;
    }
    target.width = width_;
    target.height = height_;
    target.samples = samples_;
    target.colorResolve = resolve_;
    target.freshDepthStencil = &freshDepthStencil_;
}

void Surface::deferBlit(CommandStream& stream, id<MTLTexture> source) {
    if (!source) return;
    if (pendingBlit_ && pendingBlitStream_ && pendingBlitStream_ != &stream) {
        materializeBlit(*pendingBlitStream_);
    } else if (pendingBlitStream_) {
        pendingBlitStream_->clearSurfaceBlit();
        pendingBlitStream_ = nullptr;
        pendingBlit_ = nil;
    }
    stream.prepareSurfaceBlit(color_, source);
    pendingBlit_ = source;
    pendingBlitStream_ = &stream;
    stream.setSurfaceBlit([this, &stream] { materializeBlit(stream); });
}

void Surface::materializeBlit(CommandStream& stream) {
    if (!pendingBlit_) return;
    id<MTLTexture> src = pendingBlit_;
    CommandStream* owner = pendingBlitStream_;
    pendingBlit_ = nil;
    pendingBlitStream_ = nullptr;
    if (owner) owner->clearSurfaceBlit();
    id<MTLTexture> dst = src.pixelFormat == color_.pixelFormat ? color_ : linearColor();
    const NSUInteger w = std::min(src.width, dst.width), h = std::min(src.height, dst.height);
    if (!w || !h) return;
    [stream.blit() copyFromTexture:src sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                        sourceSize:MTLSizeMake(w, h, 1) toTexture:dst destinationSlice:0
                  destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
}

id<MTLTexture> Surface::consumePendingBlit(CommandStream& stream) {
    if (!pendingBlit_) return nil;
    if (pendingBlitStream_ && pendingBlitStream_ != &stream) {
        materializeBlit(*pendingBlitStream_);
        return nil;
    }
    id<MTLTexture> src = pendingBlit_;
    pendingBlit_ = nil;
    pendingBlitStream_ = nullptr;
    stream.clearSurfaceBlit();
    return src;
}

void Surface::resolveForRead(CommandStream& stream) {
    if (pendingBlit_) materializeBlit(stream);
    if (!resolve_) return;
    // The pass drawing the frame resolves as it ends; else (nothing drawn
    // since: a clear, or an earlier read) an empty pass whose store action
    // resolves into resolve_.
    if (stream.resolveOpenPass(color_)) return;
    stream.resolvePendingClear();
    stream.endEncoder();
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = color_;
    pass.colorAttachments[0].resolveTexture = resolve_;
    pass.colorAttachments[0].loadAction = MTLLoadActionLoad;
    pass.colorAttachments[0].storeAction = MTLStoreActionStoreAndMultisampleResolve;
    [[stream.commandBuffer() renderCommandEncoderWithDescriptor:pass] endEncoding];
}

id<MTLTexture> Surface::resolvedDepthStencil(CommandStream& stream) {
    if (!depthStencil_ || samples_ <= 1) return depthStencil_;
    if (!depthResolve_) {
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:depthStencil_.pixelFormat
                                                                                         width:width_
                                                                                        height:height_
                                                                                     mipmapped:NO];
        desc.storageMode = MTLStorageModePrivate;
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        depthResolve_ = [Device::get().mtl() newTextureWithDescriptor:desc];
        depthResolve_.label = @"default depth/stencil (resolved)";
    }
    stream.resolvePendingClear();
    stream.endEncoder();
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    if (hasDepth()) {
        pass.depthAttachment.texture = depthStencil_;
        pass.depthAttachment.resolveTexture = depthResolve_;
        pass.depthAttachment.loadAction = MTLLoadActionLoad;
        pass.depthAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
        pass.depthAttachment.depthResolveFilter = MTLMultisampleDepthResolveFilterSample0;
    }
    if (hasStencil()) {
        pass.stencilAttachment.texture = depthStencil_;
        pass.stencilAttachment.resolveTexture = depthResolve_;
        pass.stencilAttachment.loadAction = MTLLoadActionLoad;
        pass.stencilAttachment.storeAction = MTLStoreActionStoreAndMultisampleResolve;
        pass.stencilAttachment.stencilResolveFilter = MTLMultisampleStencilResolveFilterSample0;
    }
    [[stream.commandBuffer() renderCommandEncoderWithDescriptor:pass] endEncoding];
    return depthResolve_;
}

namespace {

// WINEMETALGL_DUMP_FRAMES=<dir> writes every swapped back buffer to
// <dir>/frame-<n>.ppm (debugging aid; GL row 0 is the bottom of the image).
void dumpFrame(CommandStream& stream, id<MTLTexture> color, int width, int height) {
    static const char* dir = std::getenv("WINEMETALGL_DUMP_FRAMES");
    if (!dir || !color || color.sampleCount > 1) return;
    static int frame = 0;
    const NSUInteger rowBytes = static_cast<NSUInteger>(width) * 4;
    id<MTLBuffer> staging = [Device::get().mtl() newBufferWithLength:rowBytes * static_cast<NSUInteger>(height)
                                                             options:MTLResourceStorageModeShared];
    [stream.blit() copyFromTexture:color sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                        sourceSize:MTLSizeMake(width, height, 1) toBuffer:staging destinationOffset:0
            destinationBytesPerRow:rowBytes destinationBytesPerImage:rowBytes * static_cast<NSUInteger>(height)];
    stream.finish();
    char path[1024];
    std::snprintf(path, sizeof(path), "%s/frame-%04d.ppm", dir, frame++);
    if (FILE* f = std::fopen(path, "wb")) {
        std::fprintf(f, "P6\n%d %d\n255\n", width, height);
        const uint8_t* p = static_cast<const uint8_t*>(staging.contents);
        for (int y = height - 1; y >= 0; --y)
            for (int x = 0; x < width; ++x) std::fwrite(p + (static_cast<size_t>(y) * width + x) * 4, 1, 3, f);
        std::fclose(f);
    }
}

}  // namespace

void Surface::sizeDrawable() {
    if (!layer_) return;
    const int width = outputWidth_ > 0 ? outputWidth_ : width_, height = outputHeight_ > 0 ? outputHeight_ : height_;
    layer_.drawableSize = CGSizeMake(std::lround(width * upscale_), std::lround(height * upscale_));
}

void Surface::setOutputSize(int width, int height) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (width == outputWidth_ && height == outputHeight_) return;
    WMGL_INFO(Surface, "output %dx%d for a %dx%d back buffer", width, height, width_, height_);
    outputWidth_ = width;
    outputHeight_ = height;
    sizeDrawable();
}

// Called by the thread presenting (the mailbox presenter for interval 0).
id<MTLTexture> Surface::upscale(id<MTLCommandBuffer> commandBuffer, id<MTLTexture> source, NSUInteger outWidth,
                                NSUInteger outHeight) {
    if (upscaleFailed_ || (outWidth == source.width && outHeight == source.height)) return source;
    // MetalFX only scales up.
    if (outWidth < source.width || outHeight < source.height) return source;
    static const bool supported = metalFxSupported();
    if (!supported) {
        WMGL_WARN(Surface, "MetalFX spatial upscaling is not supported on this device; frames are stretched");
        upscaleFailed_ = true;
        return source;
    }
#if WMGL_METALFX
    if (source.mipmapLevelCount > 1) {
        id<MTLTexture> level0 = [source newTextureViewWithPixelFormat:source.pixelFormat
                                                          textureType:MTLTextureType2D
                                                               levels:NSMakeRange(0, 1)
                                                               slices:NSMakeRange(0, 1)];
        if (level0) source = level0;
    }
    id<MTLFXSpatialScaler> scaler = upscaler_;
    if (!scaler || scaler.inputWidth != source.width || scaler.inputHeight != source.height ||
        scaler.colorTextureFormat != source.pixelFormat || scaler.outputWidth != outWidth ||
        scaler.outputHeight != outHeight) {
        MTLFXSpatialScalerDescriptor* desc = [MTLFXSpatialScalerDescriptor new];
        desc.inputWidth = source.width;
        desc.inputHeight = source.height;
        desc.outputWidth = outWidth;
        desc.outputHeight = outHeight;
        desc.colorTextureFormat = source.pixelFormat;
        desc.outputTextureFormat = MTLPixelFormatBGRA8Unorm;
        // The back buffer holds display-encoded colour.
        desc.colorProcessingMode = MTLFXSpatialScalerColorProcessingModePerceptual;
        scaler = [desc newSpatialScalerWithDevice:Device::get().mtl()];
        upscaler_ = scaler;
        upscaled_ = nil;
        if (!scaler) {
            // The present pass stretches the back buffer over the drawable.
            WMGL_WARN(Surface, "MetalFX spatial scaler creation failed (%lux%lu, format %lu); presenting without it",
                      static_cast<unsigned long>(source.width), static_cast<unsigned long>(source.height),
                      static_cast<unsigned long>(source.pixelFormat));
            upscaleFailed_ = true;
            return source;
        }
        MTLTextureDescriptor* out = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                       width:outWidth
                                                                                      height:outHeight
                                                                                   mipmapped:NO];
        out.storageMode = MTLStorageModePrivate;
        out.usage = scaler.outputTextureUsage | MTLTextureUsageShaderRead;
        upscaled_ = [Device::get().mtl() newTextureWithDescriptor:out];
        WMGL_INFO(Surface, "MetalFX spatial scaler %lux%lu -> %lux%lu", static_cast<unsigned long>(source.width),
                  static_cast<unsigned long>(source.height), static_cast<unsigned long>(outWidth),
                  static_cast<unsigned long>(outHeight));
    }
    if (!upscaled_) return source;
    scaler.colorTexture = source;
    scaler.outputTexture = upscaled_;
    scaler.inputContentWidth = source.width;
    scaler.inputContentHeight = source.height;
    [scaler encodeToCommandBuffer:commandBuffer];
    return upscaled_;
#else
    (void)commandBuffer;
    return source;
#endif
}

void Surface::ensurePresentPipeline() {
    std::lock_guard<std::mutex> lock(pipelineMutex_);
    if (presentPipeline_) return;
    id<MTLLibrary> library = Device::get().utilityLibrary();
    MTLRenderPipelineDescriptor* desc = [MTLRenderPipelineDescriptor new];
    desc.vertexFunction = [library newFunctionWithName:@"wmgl_fullscreen_vs"];
    desc.fragmentFunction = [library newFunctionWithName:@"wmgl_copy_fs"];
    desc.colorAttachments[0].pixelFormat = MTLPixelFormatBGRA8Unorm;
    NSError* error = nil;
    presentPipeline_ = [Device::get().mtl() newRenderPipelineStateWithDescriptor:desc error:&error];
    if (!presentPipeline_) WMGL_ERR(Pipeline, "present pipeline: %s", error.localizedDescription.UTF8String);
    MTLSamplerDescriptor* s = [MTLSamplerDescriptor new];
    // Linear: a back buffer MetalFX did not scale is stretched over the
    // drawable (the same pixels when the sizes match).
    s.minFilter = s.magFilter = MTLSamplerMinMagFilterLinear;
    presentSampler_ = [Device::get().mtl() newSamplerStateWithDescriptor:s];
}

void Surface::encodePresent(id<MTLCommandBuffer> commandBuffer, id<MTLTexture> source, id<MTLTexture> target) {
    // The back buffer may be sRGB-encoded; present (and upscale) the stored
    // bytes unchanged.
    if (source.pixelFormat == MTLPixelFormatRGBA8Unorm_sRGB)
        source = [source newTextureViewWithPixelFormat:MTLPixelFormatRGBA8Unorm];
    // Shown at another size (setOutputSize): in the largest rectangle of the
    // back buffer's shape, centred, black around it (a 4:3 mode on a 16:9
    // screen), as a display's scaler keeps a mode's shape.
    const NSUInteger drawableWidth = target.width, drawableHeight = target.height;
    NSUInteger width = drawableWidth, height = drawableHeight;
    if (outputWidth_ > 0 && outputHeight_ > 0 && source.width && source.height) {
        const double shape = static_cast<double>(source.width) / source.height;
        const double screen = static_cast<double>(drawableWidth) / drawableHeight;
        if (std::fabs(shape / screen - 1.0) > 0.01) {
            if (shape < screen) width = static_cast<NSUInteger>(std::lround(drawableHeight * shape));
            else height = static_cast<NSUInteger>(std::lround(drawableWidth / shape));
        }
    }
    source = upscale(commandBuffer, source, width, height);
    MTLRenderPassDescriptor* pass = [MTLRenderPassDescriptor renderPassDescriptor];
    pass.colorAttachments[0].texture = target;
    const bool bars = width != drawableWidth || height != drawableHeight;
    pass.colorAttachments[0].loadAction = bars ? MTLLoadActionClear : MTLLoadActionDontCare;
    pass.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 1.0);
    pass.colorAttachments[0].storeAction = MTLStoreActionStore;
    id<MTLRenderCommandEncoder> encoder = [commandBuffer renderCommandEncoderWithDescriptor:pass];
    if (bars)
        [encoder setViewport:(MTLViewport){static_cast<double>((drawableWidth - width) / 2),
                                           static_cast<double>((drawableHeight - height) / 2), static_cast<double>(width),
                                           static_cast<double>(height), 0.0, 1.0}];
    [encoder setRenderPipelineState:presentPipeline_];
    // No flip in the shader: the drawable's top row samples the back buffer's
    // last row, which is GL's top row (GL row 0 = Metal row 0 = window bottom).
    const float params[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    [encoder setVertexBytes:params length:sizeof(params) atIndex:0];
    [encoder setFragmentTexture:source atIndex:0];
    [encoder setFragmentSamplerState:presentSampler_ atIndex:0];
    [encoder drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
    [encoder endEncoding];
}

static double maxFrameRate();

bool Surface::swap(CommandStream& stream) {
    stats::Timer presentTimer(&stats::Frame::presentNanos);
    static const bool dumping = std::getenv("WINEMETALGL_DUMP_FRAMES") != nullptr;
    id<MTLTexture> direct = (!dumping && layer_) ? consumePendingBlit(stream) : nil;
    stream.discardOpenDepthStencil(depthStencil_);
    if (!direct) {
        resolveForRead(stream);
        dumpFrame(stream, resolvedColor(), width_, height_);
    }
    freshDepthStencil_ = true;
    if (!layer_) {
        stream.flush();
        return true;
    }
    stream.resolvePendingClear();
    stream.endEncoder();
    ensurePresentPipeline();
    if (interval_ == 0) {
        const bool presented = swapMailbox(stream, direct);
        limitFrameRate();
        return presented;
    }
    stopMailbox();
    // The frame's work reaches the GPU before the wait for a drawable (with
    // vsync, nextDrawable blocks until one is free), and the present is a
    // small command buffer of its own after it.
    stream.flush();
    id<CAMetalDrawable> drawable = nil;
    {
        stats::Timer drawableTimer(&stats::Frame::drawableNanos);
        drawable = [layer_ nextDrawable];
    }
    if (!drawable) {
        WMGL_WARN(Surface, "no drawable available");
        stream.flush();
        return false;
    }
    encodePresent(stream.commandBuffer(), direct ? direct : resolvedColor(), drawable.texture);
    // Swap interval N shows each frame for N refreshes (wined3d passes D3D's
    // PRESENT_INTERVAL_TWO to FOUR through as 2 to 4), and so does a frame
    // rate limit that divides the refresh rate (see presentRefreshes). The
    // present waits until the previous frame has been on screen for N - 1/2
    // refreshes, so it lands on the N-th vblank after that one, locked to the
    // display, with half a refresh to spare for vblank jitter or a period
    // slightly off.
    bool timed = true;
    const int refreshes = presentRefreshes(timed);
    const double period = refreshPeriod_.load(std::memory_order_relaxed);
#if !TARGET_OS_SIMULATOR  // (no presented handlers there)
    if (!timed && maxFrameRate() > 0.0) {
        // Only frames that reach a display are paced by it. A layer that is
        // not on screen (a minimized, hidden or covered window, a locked
        // screen) hands its drawables back at once, whatever
        // afterMinimumDuration says, and the limit is then the timer's: a
        // game whose speed follows its frame rate would run at several times
        // the limit there. One frame can go unshown for other reasons, so it
        // takes a few in a row.
        const std::shared_ptr<std::atomic<int>> unshown = unshownFrames_;
        [drawable addPresentedHandler:^(id<MTLDrawable> shown) {
            if (shown.presentedTime > 0.0) unshown->store(0, std::memory_order_relaxed);
            else unshown->fetch_add(1, std::memory_order_relaxed);
        }];
        timed = unshown->load(std::memory_order_relaxed) >= 3;
    }
#endif
    stream.present(drawable, refreshes > 1 ? (refreshes - 0.5) * period : 0.0);
    stream.flush();
    if (timed) limitFrameRate();
    return true;
}

bool Surface::presentToBytes(CommandStream& stream, void* bytes, size_t length, size_t stride, int width, int height) {
    stats::Timer presentTimer(&stats::Frame::presentNanos);
    if (!bytes || width <= 0 || height <= 0 || stride < static_cast<size_t>(width) * 4 ||
        length < stride * static_cast<size_t>(height))
        return false;
    resolveForRead(stream);
    dumpFrame(stream, resolvedColor(), width_, height_);
    stream.resolvePendingClear();
    stream.endEncoder();
    ensurePresentPipeline();
    id<MTLBuffer> buffer = nil;
    for (const BytesTarget& target : bytesTargets_)
        if (target.bytes == bytes && target.length == length) buffer = target.buffer;
    if (!buffer) {
        if (!Device::get().caps().hostMemoryBuffers || !Device::get().caps().bufferTextures) return false;
        buffer = [Device::get().mtl() newBufferWithBytesNoCopy:bytes
                                                        length:length
                                                       options:MTLResourceStorageModeShared
                                                   deallocator:nil];
        if (!buffer) {
            WMGL_WARN(Surface, "cannot present into %p (%zu bytes): not page-aligned memory", bytes, length);
            return false;
        }
        // A window keeps a few buffers; one that went away (a resize) is not presented into again.
        if (bytesTargets_.size() >= 8) bytesTargets_.erase(bytesTargets_.begin());
        bytesTargets_.push_back({bytes, length, buffer});
    }
    MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                                     width:width
                                                                                    height:height
                                                                                 mipmapped:NO];
    desc.storageMode = MTLStorageModeShared;
    desc.usage = MTLTextureUsageRenderTarget;
    id<MTLTexture> target = [buffer newTextureWithDescriptor:desc offset:0 bytesPerRow:stride];
    if (!target) return false;
    id<MTLCommandBuffer> commandBuffer = stream.commandBuffer();
    encodePresent(commandBuffer, resolvedColor(), target);
    stream.flush();
    [commandBuffer waitUntilCompleted];
    limitFrameRate();
    return commandBuffer.status == MTLCommandBufferStatusCompleted;
}

// WINEMETALGL_MAX_FRAME_RATE=<fps> caps how often SwapBuffers returns, as
// DXVK's and DXMT's frame rate limits do: older games tie their physics to
// the frame rate and have no limit of their own but vsync, which runs them at
// 120 fps on a 120 Hz display. 0: no limit.
static double maxFrameRate() {
    static const double fps = [] {
        const char* value = std::getenv("WINEMETALGL_MAX_FRAME_RATE");
        const double rate = value && *value ? std::strtod(value, nullptr) : 0.0;
        if (rate > 0.0) WMGL_INFO(Surface, "frame rate limited to %g fps (WINEMETALGL_MAX_FRAME_RATE)", rate);
        return rate > 0.0 ? rate : 0.0;
    }();
    return fps;
}

// With vsync, the refreshes each frame stays on screen: the swap interval,
// or more for a frame rate limit that divides the screen's refresh rate
// within 1% (30 or 40 fps at 120 Hz, 30 at 59.94 Hz). Such a limit is then
// kept by the display, and nextDrawable's back-pressure, alone: a CPU timer
// beside it beats against the vblanks (a wake-up near one slips a frame to
// the next). A limit at or above the refresh rate is kept by vsync alone.
// `timed`: whether limitFrameRate still has to keep the limit. A limit that
// does not divide the refresh rate (45 fps at 120 Hz, 50 at 60 Hz) keeps
// its average rate with uneven frames (3/3/2 refreshes at 45 fps), rather
// than an even cadence above the limit (60) or well below it (40, 30):
// the games it is for run at the speed of their frame rate. Without the
// screen's refresh period (an older Wine module; iOS hosts that do not set
// it) every interval behaves as 1 and the timer keeps the limit.
int Surface::presentRefreshes(bool& timed) const {
    const double fps = maxFrameRate();
    const double period = refreshPeriod_.load(std::memory_order_relaxed);
    timed = fps > 0.0;
    if (period <= 0.0) return 1;
    int refreshes = std::max(1, interval_);
    if (fps > 0.0) {
        const double perFrame = 1.0 / (fps * period);  // refreshes a frame at the limit
        const double whole = std::max(1.0, std::round(perFrame));
        if (perFrame <= 1.01 || std::fabs(perFrame - whole) <= 0.01 * whole) {
            refreshes = std::max(refreshes, static_cast<int>(whole));
            timed = false;
        }
    }
    return refreshes;
}

// The CPU side of WINEMETALGL_MAX_FRAME_RATE, for presents the display
// does not pace (interval 0, presentToBytes, a window that is not on screen)
// and limits that do not divide the refresh rate. The frame's work is on the GPU before the wait, and a
// frame later than one interval starts the schedule again rather than
// letting the next ones hurry to catch up.
void Surface::limitFrameRate() {
    const double fps = maxFrameRate();
    if (fps <= 0.0) return;
    static const uint64_t interval = [fps] {
        mach_timebase_info_data_t timebase;
        mach_timebase_info(&timebase);
        return static_cast<uint64_t>(1e9 / fps * timebase.denom / timebase.numer);
    }();
    const uint64_t now = mach_absolute_time();
    if (!nextFrameTime_ || now > nextFrameTime_ + interval)
        nextFrameTime_ = now;
    else if (now < nextFrameTime_)
        mach_wait_until(nextFrameTime_);
    nextFrameTime_ += interval;
}

bool Surface::swapMailbox(CommandStream& stream, id<MTLTexture> directSource) {
    id<MTLTexture> back = resolvedColor();
    if (mailbox_ && (mailbox_->width != back.width || mailbox_->height != back.height ||
                     mailbox_->pixelFormat != back.pixelFormat))
        stopMailbox();
    if (!mailbox_) {
        mailbox_ = std::make_unique<Mailbox>();
        Mailbox* box = mailbox_.get();
        box->width = back.width;
        box->height = back.height;
        box->pixelFormat = back.pixelFormat;
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:back.pixelFormat
                                                                                         width:back.width
                                                                                        height:back.height
                                                                                     mipmapped:NO];
        desc.storageMode = MTLStorageModePrivate;
        // Same usage as Surface::allocate (no PixelFormatView, keeping lossless compression).
        desc.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead;
        for (int i = 0; i < Mailbox::kSlots; ++i) {
            box->slots[i] = [Device::get().mtl() newTextureWithDescriptor:desc];
            box->slots[i].label = @"default framebuffer (mailbox)";
        }
        box->queue = [Device::get().mtl() newCommandQueue];
        CAMetalLayer* layer = layer_;
        box->thread = std::thread([this, box, layer] {
            raiseThreadQos("present");  // the render thread waits for its slots
            for (;;) {
                int slot = -1;
                {
                    std::unique_lock<std::mutex> lock(box->mutex);
                    box->changed.wait(lock, [&] {
                        if (box->stop) return true;
                        for (int i = 0; i < Mailbox::kSlots; ++i)
                            if (box->state[i] == Mailbox::Ready) return true;
                        return false;
                    });
                    if (box->stop) return;
                    // The newest finished frame; older finished ones are dropped.
                    for (int i = 0; i < Mailbox::kSlots; ++i)
                        if (box->state[i] == Mailbox::Ready && (slot < 0 || box->sequence[i] > box->sequence[slot])) slot = i;
                    for (int i = 0; i < Mailbox::kSlots; ++i)
                        if (i != slot && box->state[i] == Mailbox::Ready) box->state[i] = Mailbox::Free;
                    box->state[slot] = Mailbox::Presenting;
                }
                box->changed.notify_all();
                @autoreleasepool {
                    id<CAMetalDrawable> drawable = [layer nextDrawable];
                    {
                        // Frames that finished while nextDrawable waited are fresher
                        // than the one reserved above: switch to the newest Ready slot.
                        std::lock_guard<std::mutex> lock(box->mutex);
                        if (box->stop || !drawable) {
                            box->state[slot] = Mailbox::Free;
                            box->changed.notify_all();
                            if (box->stop) return;
                            continue;
                        }
                        int newer = slot;
                        for (int i = 0; i < Mailbox::kSlots; ++i)
                            if (box->state[i] == Mailbox::Ready && box->sequence[i] > box->sequence[newer]) newer = i;
                        if (newer != slot) {
                            box->state[slot] = Mailbox::Free;
                            for (int i = 0; i < Mailbox::kSlots; ++i)
                                if (i != newer && box->state[i] == Mailbox::Ready) box->state[i] = Mailbox::Free;
                            box->state[newer] = Mailbox::Presenting;
                            slot = newer;
                            box->changed.notify_all();
                        }
                    }
                    id<MTLCommandBuffer> commandBuffer = [box->queue commandBuffer];
                    encodePresent(commandBuffer, box->slots[slot], drawable.texture);
                    [commandBuffer presentDrawable:drawable];
                    [commandBuffer addCompletedHandler:^(id<MTLCommandBuffer>) {
                        // Notify under the lock: once it is released, stopMailbox()
                        // may see no work left and free the mailbox.
                        std::lock_guard<std::mutex> lock(box->mutex);
                        box->state[slot] = Mailbox::Free;
                        box->changed.notify_all();
                    }];
                    [commandBuffer commit];
                }
            }
        });
    }
    Mailbox* box = mailbox_.get();
    int slot = -1;
    {
        // A free slot, else the finished frame the presenter has not taken
        // yet (it is dropped). Only a GPU two frames behind makes this wait.
        stats::Timer drawableTimer(&stats::Frame::drawableNanos);
        std::unique_lock<std::mutex> lock(box->mutex);
        box->changed.wait(lock, [&] {
            for (int i = 0; i < Mailbox::kSlots; ++i)
                if (box->state[i] == Mailbox::Free || box->state[i] == Mailbox::Ready) return true;
            return false;
        });
        for (int i = 0; i < Mailbox::kSlots && slot < 0; ++i)
            if (box->state[i] == Mailbox::Free) slot = i;
        for (int i = 0; i < Mailbox::kSlots && slot < 0; ++i)
            if (box->state[i] == Mailbox::Ready) slot = i;
        box->state[slot] = Mailbox::Pending;
        box->sequence[slot] = box->nextSequence++;
    }
    if (directSource) {
        id<MTLTexture> dst = box->slots[slot];
        if (directSource.pixelFormat != dst.pixelFormat)
            dst = [dst newTextureViewWithPixelFormat:directSource.pixelFormat];
        id<MTLBlitCommandEncoder> blit = stream.blit();
        [blit copyFromTexture:directSource sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0)
                   sourceSize:MTLSizeMake(box->width, box->height, 1) toTexture:dst destinationSlice:0
             destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
        stream.endEncoder();
    } else if (resolve_) {
        std::swap(resolve_, box->slots[slot]);
    } else {
        std::swap(color_, box->slots[slot]);
    }
    [stream.commandBuffer() addCompletedHandler:^(id<MTLCommandBuffer>) {
        // Notify under the lock (see the present handler).
        std::lock_guard<std::mutex> lock(box->mutex);
        box->state[slot] = Mailbox::Ready;
        box->changed.notify_all();
    }];
    stream.flush();
    {
        // Keep at most kMaxPending frames in flight on the GPU: wait after
        // flushing so the frame just submitted reaches the GPU before waiting
        // for the oldest one to finish.
        stats::Timer drawableTimer(&stats::Frame::drawableNanos);
        std::unique_lock<std::mutex> lock(box->mutex);
        box->changed.wait(lock, [&] {
            int pending = 0;
            for (int i = 0; i < Mailbox::kSlots; ++i)
                if (box->state[i] == Mailbox::Pending) ++pending;
            return pending <= Mailbox::kMaxPending;
        });
    }
    return true;
}

}  // namespace wmgl
