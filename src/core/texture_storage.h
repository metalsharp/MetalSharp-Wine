// Metal storage for GL textures: allocation, completeness, sampling views.
#pragma once

#import <Metal/Metal.h>

#include "core/metal/command_stream.h"
#include "core/metal/transient.h"
#include "core/objects.h"
#include "core/shader/border.h"

namespace wmgl {

class Context;

// Allocates (or reallocates) tex.mtl to match its defined images. Storage
// covers the full mip chain derived from level 0 so later levels fit.
// Returns false if the texture has no base image.
bool ensureTextureStorage(Context& ctx, Texture& tex);
// GL_ARB_sparse_texture: the virtual page of an internal format on a target,
// in texels; width 0 when there are no sparse textures of it. Formats kept in
// another one (RGB with an alpha of one, S3TC a GPU decodes) have none:
// uncommitted texels read zero in what Metal stores.
MTLSize virtualPageSize(GLenum target, GLenum internalformat);
// Gives a 2D texture immutable storage, one level, in an IOSurface that other
// processes find by its ID (GL_RGBA8, GL_SRGB8_ALPHA8 or GL_RGBA16F; MetalVR's
// swapchains). Returns the ID, or 0 if it cannot (always on iOS).
uint32_t allocateIOSurfaceTexture(Context& ctx, GLuint name, GLenum internalformat, GLsizei width, GLsizei height);
// The size of `level` in tex.mtl.
void storageLevelSize(const Texture& tex, int level, GLsizei& w, GLsizei& h, GLsizei& d);
// True if image (face, level) has storage in tex.mtl that matches its size
// (a level defined off the mip chain has none).
bool imageHasStorage(Context& ctx, Texture& tex, int face, int level);
// The storage `tex` keeps images of `storage` in: decodedStorage, but RGBA8
// for the S3TC images of a texture with bcPlain.
Storage keptStorage(const Texture& tex, Storage storage);
// Packed float formats have multiple bit encodings for one value; keep
// uploaded or bit-copied client bits exact (KHR-GL46.copy_image).
inline void requireExactPackedFloatBits(Texture& tex, Storage storage) {
    if (storage != Storage::RG11B10Float && storage != Storage::RGB9E5Float) return;
    Texture& root = tex.root();
    if (!root.formatViews) root.formatViews = root.storageDirty = tex.storageDirty = true;
}

// GL texture completeness (GL 3.3 section 3.8.14) for sampling with `params`.
bool textureComplete(Context& ctx, Texture& tex, const SamplerParams* params);

// Whether sampling `tex` with `params` needs clamp-to-border emulated in the
// shader (shader/border.h): a CLAMP_TO_BORDER axis whose border Metal's
// sampler cannot give. Fills `out` (all but its Metal texture index).
// `always`: every lookup is to be filtered in the shader (a LOD bias Metal's
// sampler cannot apply); false only for targets the shader cannot filter.
bool borderEmulation(const Texture& tex, const SamplerParams& params, bool shadow, shader::BorderSlot& out,
                     bool always = false);

// View for sampling: levels [base, max], composed swizzle, linear view of
// stencil/depth as appropriate, and the undecoded view of an sRGB format
// (GL_SKIP_DECODE_EXT).
id<MTLTexture> samplingView(Context& ctx, Texture& tex, bool skipSrgbDecode = false);

id<MTLSamplerState> samplerState(Context& ctx, Texture& tex, const SamplerParams& params, bool shadow);
id<MTLSamplerState> samplerState(Context& ctx, const SamplerParams& params, bool shadow);

// 1x1 texture returning (0, 0, 0, 1) for incomplete textures of a sampler type.
id<MTLTexture> dummyTexture(GLenum samplerType);
// GL 4.2 image units: the view an image uniform of GL type `imageType` reads
// for `unit` (format, level, layer or all layers), or nil when the unit
// cannot give one (no texture, incompatible format or shape).
struct ImageUnit;
// `format` is the image uniform's format qualifier, which decides how the
// texels are interpreted (the unit's format when it has none).
//
// Some bindings get a shadow texture instead of a view, which the draw
// copies the texels into before it and back after it
// (DrawState::prepareImageShadows):
//  - one slice of a 3D texture bound to a 2D image (Metal has no 2D view of
//    a 3D texture's slice);
//  - an r32i or r32ui image of a texture of another 32-bit format (Metal
//    texture atomics need an R32 texture made for them).
// `shadow`, when given, describes the shadow imageView returns, if any.
struct ImageShadow {
    id<MTLTexture> texture;  // the texture the image unit names
    id<MTLTexture> shadow;   // nil: the binding is a view, not a shadow
    NSUInteger level = 0, firstSlice = 0, slices = 1, firstPlane = 0, planes = 1;
    NSUInteger width = 0, height = 0, texelBytes = 4;
};
id<MTLTexture> imageView(Context& ctx, const ImageUnit& unit, GLenum imageType, GLenum format,
                         ImageShadow* shadow = nullptr);
// Copies a shadow's texels from its texture (toShadow) or back.
void copyImageShadow(Context& ctx, const ImageShadow& shadow, bool toShadow);
// A small writable texture for image uniforms without a usable unit.
id<MTLTexture> dummyImage(GLenum imageType);

// Number of mip levels in a full chain for these dimensions.
GLsizei fullMipCount(GLsizei width, GLsizei height, GLsizei depth);
MTLTextureType mtlTextureType(GLenum target, GLsizei samples);

// Uploads tightly packed texels in `storage` layout to a region of tex.mtl.
void uploadTexels(Context& ctx, Texture& tex, int face, int level, int x, int y, int z, int width, int height,
                  int depth, const void* data, size_t bytesPerRow, size_t bytesPerImage);
// The same from texels already in transient memory (not depth/stencil).
void uploadStaged(Context& ctx, Texture& tex, int face, int level, int x, int y, int z, int width, int height, int depth,
                  const TransientAllocation& staging, size_t bytesPerRow, size_t bytesPerImage);
// uploadStaged from any buffer, at `sourceOffset`. inOrder: the buffer may
// hold GPU writes of the command buffer being recorded (a pixel unpack
// buffer), so the copy never runs ahead of it.
void uploadFromBuffer(Context& ctx, Texture& tex, int face, int level, int x, int y, int z, int width, int height, int depth,
                      id<MTLBuffer> source, NSUInteger sourceOffset, size_t bytesPerRow, size_t bytesPerImage, bool inOrder);

namespace api {
// Gives a buffer that a texture buffer will read ordinary storage, if it is
// sparse (api/buffer.mm).
void makeTextureBufferStorage(Context& ctx, Buffer& buffer);
// glGenerateMipmap of a depth or depth/stencil texture (api/blit.mm).
void generateDepthMipmaps(Context& ctx, Texture& tex, int base, int last);
// glCopyTex(Sub)Image's copy of the w x h rectangle at (sx, sy) of `src` to
// (dx, dy) of `dst` between different formats, on the GPU (api/blit.mm): a
// blit when the stored layouts match but for sRGB, else a render pass
// (colour, or depth into a depth-only image). Stored values copy as the CPU
// conversion copies them: sRGB encodings are kept, channels the source lacks
// read (0, 0, 0, 1), and an RGB destination keeps its stored alpha. False
// when the formats need the CPU conversion (alpha, luminance and intensity
// formats, integer formats, a destination with stencil, 1D images, a
// destination Metal cannot render to).
bool copyRegionGpu(Context& ctx, const RenderTargetDesc::Target& src, const FormatInfo& srcInfo,
                     const RenderTargetDesc::Target& dst, const FormatInfo& dstInfo, int sx, int sy, int dx, int dy, int w,
                     int h);
// Whether a compressed format is exposed in this context (api/texture.mm).
bool compressedFormatSupported(Context& ctx, const FormatInfo* info);
}  // namespace api

}  // namespace wmgl
