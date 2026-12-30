// Window and pbuffer surfaces: the default framebuffer.
//
// The default framebuffer is an offscreen back buffer in GL row order (row 0
// is the bottom). Swapping draws it, flipped, into the CAMetalLayer's
// drawable (or directly from a deferred full-surface FBO blit). Reads of
// GL_FRONT/GL_BACK therefore never depend on the drawable.
//
// With a swap interval of 1 or more, SwapBuffers waits for a drawable, which
// paces the application at the display rate (divided by the interval: each
// frame is presented after the previous one has been shown for the interval's
// refreshes, see Surface::swap). With interval 0 it must not
// wait for the window server: frames go through a mailbox. The swap rotates
// the back buffer into a free slot (or copies a deferred blit source) and
// returns; a presenter thread shows the newest finished slot and drops older ones.
#pragma once

#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "core/gl/types.h"
#include "core/util/ref.h"
#include "winemetalgl/driver.h"

namespace wmgl {

class CommandStream;
struct RenderTargetDesc;

// The pixel formats WineMetalGL offers (1-based index = WGL pixel format).
const std::vector<wmgl_pixel_format>& pixelFormats();
unsigned onscreenPixelFormatCount();

class Surface : public RefCounted {
public:
    Surface(CAMetalLayer* layer, int format, int width, int height);
    ~Surface() override;

    bool isWindow() const { return layer_ != nil; }
    int format() const { return format_; }
    const wmgl_pixel_format& pixelFormat() const { return pixelFormats()[format_ - 1]; }
    int width() const { return width_; }
    int height() const { return height_; }
    uint32_t samples() const { return samples_; }

    // Resizes the buffers (contents become undefined, as GL allows).
    // `stream`: the current context's stream when it renders to this
    // surface, so the copy of the old contents is ordered after its work.
    void resize(int width, int height, CommandStream* stream = nullptr);
    // The size the back buffer is shown at, in the window's pixels (0: its
    // own): UpscaleGL's games render smaller than their window, and MetalFX
    // scales the frame up to it (see the Wine module's upscalegl.c).
    void setOutputSize(int width, int height);
    void setSwapInterval(int interval);
    // The refresh period of the screen the window is on, in seconds (0:
    // unknown), from the host (wmgl_surface_set_refresh): the screen's own,
    // not Wine's whole-hertz display mode, which reads 59 for 59.94 Hz.
    void setRefreshPeriod(double seconds);

    id<MTLTexture> color() const { return color_; }          // what draws render into (MSAA if samples > 1)
    id<MTLTexture> resolvedColor() const { return resolve_ ? resolve_ : color_; }
    id<MTLTexture> depthStencil() const { return depthStencil_; }
    // Non-sRGB view of the colour buffer, for rendering with GL_FRAMEBUFFER_SRGB disabled.
    id<MTLTexture> linearColor();
    bool hasDepth() const { return pixelFormat().depth_bits > 0; }
    bool hasStencil() const { return pixelFormat().stencil_bits > 0; }
    bool srgbCapable() const { return pixelFormat().srgb_capable; }
    // The GL format of the color buffer: RGB565 pixel formats (stored as
    // RGBA8, alpha reading one) for OpenGL ES's rgb565 configurations.
    // `srgb`: whether an sRGB-capable buffer counts as sRGB (OpenGL ES
    // contexts treat it as linear; see Context::windowSrgb).
    GLenum colorFormat(bool srgb) const {
        return srgb && srgbCapable() ? GL_SRGB8_ALPHA8 : pixelFormat().red_bits == 5 ? GL_RGB565 : GL_RGBA8;
    }
    // The GL format of the depth/stencil buffer (32-bit depth is DEPTH32F).
    GLenum depthStencilFormat() const {
        const int depth = pixelFormat().depth_bits;
        if (hasStencil()) return depth == 32 ? GL_DEPTH32F_STENCIL8 : depth ? GL_DEPTH24_STENCIL8 : GL_STENCIL_INDEX8;
        return depth == 16 ? GL_DEPTH_COMPONENT16 : depth == 32 ? GL_DEPTH_COMPONENT32F : GL_DEPTH_COMPONENT24;
    }
    void describe(RenderTargetDesc& target) const;

    // Resolves (if multisampled) and presents the back buffer. The stream's
    // command buffer is committed.
    bool swap(CommandStream& stream);
    // Draws the back buffer, as swap draws it into a drawable, into `bytes`: BGRA8, `stride` bytes a row, top row
    // first, for a host that shows frames from memory (the Linux engine's window server). `bytes` and `length` are
    // page-aligned; `stride` is a multiple of 256. Returns once the GPU has written the frame.
    bool presentToBytes(CommandStream& stream, void* bytes, size_t length, size_t stride, int width, int height);
    // Defers a full-surface 1:1 colour blit from `source` so swap() presents
    // directly from `source` without writing or reading `color_` unless a
    // later command reads or modifies either texture before SwapBuffers.
    void deferBlit(CommandStream& stream, id<MTLTexture> source);
    // Resolves multisampled colour (and any deferred blit) into the single-sample texture for reads.
    void resolveForRead(CommandStream& stream);
    // The depth/stencil buffer for reads: resolved (sample 0) into a
    // single-sample texture when multisampled.
    id<MTLTexture> resolvedDepthStencil(CommandStream& stream);

private:
    void allocate();
    void materializeBlit(CommandStream& stream);
    id<MTLTexture> consumePendingBlit(CommandStream& stream);
    struct Mailbox;
    bool swapMailbox(CommandStream& stream, id<MTLTexture> directSource);
    void stopMailbox();
    // WINEMETALGL_MAX_FRAME_RATE: waits until the next frame's time (see surface.mm).
    void limitFrameRate();
    // With vsync: the refreshes a frame stays on screen, from the swap
    // interval and the frame rate limit; `timed`: whether limitFrameRate
    // must still keep the limit (see surface.mm).
    int presentRefreshes(bool& timed) const;
    uint64_t nextFrameTime_ = 0;  // mach_absolute_time units; 0 before the first frame
    // Frames in a row that did not reach a display, while it should keep the
    // limit (the presented handlers count, and may outlive the surface).
    std::shared_ptr<std::atomic<int>> unshownFrames_ = std::make_shared<std::atomic<int>>(0);
    void ensurePresentPipeline();
    // Encodes the full-screen copy of `source` into `drawable`.
    void encodePresent(id<MTLCommandBuffer> commandBuffer, id<MTLTexture> source, id<MTLTexture> target);

    std::mutex mutex_;
    CAMetalLayer* layer_ = nil;
    int format_ = 1;
    int width_ = 0, height_ = 0;
    uint32_t samples_ = 1;
    int interval_ = 1;
    std::atomic<double> refreshPeriod_{0.0};  // seconds; 0: unknown (setRefreshPeriod)
    id<MTLTexture> color_ = nil, resolve_ = nil, depthStencil_ = nil, depthResolve_ = nil, linearColor_ = nil;
    mutable bool freshDepthStencil_ = true;
    id<MTLTexture> pendingBlit_ = nil;
    CommandStream* pendingBlitStream_ = nullptr;
    std::mutex pipelineMutex_;
    id<MTLRenderPipelineState> presentPipeline_ = nil;
    id<MTLSamplerState> presentSampler_ = nil;
    // MetalFX spatial upscaling of the back buffer into a drawable `upscale_`
    // times its output size (metalFxFactor; 1: off), through `upscaled_`.
    float upscale_ = 1.0f;
    int outputWidth_ = 0, outputHeight_ = 0;  // setOutputSize
    bool upscaleFailed_ = false;
    [[maybe_unused]] id upscaler_ = nil;  // id<MTLFXSpatialScaler> (none without MetalFX)
    [[maybe_unused]] id<MTLTexture> upscaled_ = nil;
    void sizeDrawable();
    // `source` scaled to `width` x `height` by MetalFX (itself when the sizes
    // match, or MetalFX cannot: the present pass then stretches it).
    id<MTLTexture> upscale(id<MTLCommandBuffer> commandBuffer, id<MTLTexture> source, NSUInteger width, NSUInteger height);
    std::unique_ptr<Mailbox> mailbox_;
    // presentToBytes' targets: the caller's memory, wrapped once per buffer it presents into.
    struct BytesTarget {
        void* bytes;
        size_t length;
        id<MTLBuffer> buffer;
    };
    std::vector<BytesTarget> bytesTargets_;
};

}  // namespace wmgl
