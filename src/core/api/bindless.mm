// GL_ARB_bindless_texture: texture and image handles, and their residency
// (core/bindless.h). The handle uniform commands are in api/program.mm.

#include <algorithm>
#include <cstring>

#include "core/bindless.h"
#include "core/context.h"
#include "core/share_group.h"
#include "core/texture_storage.h"
#include "gl_api.gen.h"

namespace wmgl::api {
namespace {

bool enabled(Context& ctx, const char* command) {
    if (ctx.hasExtension("GL_ARB_bindless_texture")) return true;
    ctx.unimplemented(command);
    return false;
}

RefPtr<Texture> namedTexture(Context& ctx, GLuint name) {
    if (!name) return nullptr;
    ShareLock lock(ctx);
    return ctx.share().textures.getRef(name);
}

// The border colours a handle's sampling may use: (0,0,0,0), (0,0,0,1),
// (1,1,1,0) or (1,1,1,1) (integers for glTexParameterI* colours).
bool borderAllowed(const SamplerParams& params) {
    float c[4];
    for (int i = 0; i < 4; ++i) c[i] = params.borderIsInteger ? static_cast<float>(params.borderColor.i[i]) : params.borderColor.f[i];
    const auto unit = [](float v) { return v == 0.0f || v == 1.0f; };
    return unit(c[0]) && c[0] == c[1] && c[1] == c[2] && unit(c[3]);
}

GLuint64 textureHandle(Context& ctx, GLuint texture, GLuint sampler) {
    RefPtr<Texture> tex = namedTexture(ctx, texture);
    if (!tex) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    RefPtr<Sampler> object;
    if (sampler != 0) {
        ShareLock lock(ctx);
        object = ctx.share().samplers.getRef(sampler);
    }
    if (sampler != 0 && !object) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    const SamplerParams& params = object ? object->params : tex->sampler;
    if (!textureComplete(ctx, *tex, &params) || !borderAllowed(params)) {
        ctx.setError(GL_INVALID_OPERATION);
        return 0;
    }
    return ctx.share().bindless().textureHandle(ctx, *tex, object.get());
}

// The layers an image handle of `tex`'s level `level` may name.
GLint layersAt(const Texture& tex, GLint level) {
    const TextureImage& image = tex.image(0, level);
    switch (tex.target) {
    case GL_TEXTURE_3D: return std::max(1, image.depth);
    case GL_TEXTURE_1D_ARRAY: return std::max(1, image.height);
    case GL_TEXTURE_2D_ARRAY: case GL_TEXTURE_CUBE_MAP_ARRAY: case GL_TEXTURE_2D_MULTISAMPLE_ARRAY: return std::max(1, image.depth);
    case GL_TEXTURE_CUBE_MAP: return 6;
    default: return 1;
    }
}

bool isImageFormat(GLenum format) {
    switch (format) {
    case GL_RGBA32F: case GL_RGBA16F: case GL_RG32F: case GL_RG16F: case GL_R11F_G11F_B10F: case GL_R32F: case GL_R16F:
    case GL_RGBA32UI: case GL_RGBA16UI: case GL_RGB10_A2UI: case GL_RGBA8UI: case GL_RG32UI: case GL_RG16UI: case GL_RG8UI:
    case GL_R32UI: case GL_R16UI: case GL_R8UI: case GL_RGBA32I: case GL_RGBA16I: case GL_RGBA8I: case GL_RG32I:
    case GL_RG16I: case GL_RG8I: case GL_R32I: case GL_R16I: case GL_R8I: case GL_RGBA16: case GL_RGB10_A2:
    case GL_RGBA8: case GL_RG16: case GL_RG8: case GL_R16: case GL_R8: case GL_RGBA16_SNORM: case GL_RGBA8_SNORM:
    case GL_RG16_SNORM: case GL_RG8_SNORM: case GL_R16_SNORM: case GL_R8_SNORM:
        return true;
    default:
        return false;
    }
}

}  // namespace

GLuint64 GetTextureHandleARB(Context& ctx, GLuint texture) {
    if (!enabled(ctx, "glGetTextureHandleARB")) return 0;
    return textureHandle(ctx, texture, 0);
}

GLuint64 GetTextureSamplerHandleARB(Context& ctx, GLuint texture, GLuint sampler) {
    if (!enabled(ctx, "glGetTextureSamplerHandleARB")) return 0;
    if (sampler == 0) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    return textureHandle(ctx, texture, sampler);
}

void MakeTextureHandleResidentARB(Context& ctx, GLuint64 handle) {
    if (!enabled(ctx, "glMakeTextureHandleResidentARB")) return;
    BindlessRegistry& registry = ctx.share().bindless();
    if (!registry.find(handle, false) || ctx.residentHandles.count(static_cast<uint32_t>(handle)))
        return ctx.setError(GL_INVALID_OPERATION);
    registry.makeResident(ctx, handle, GL_READ_ONLY);
    ctx.markDirty(kDirtyTextures);
}

void MakeTextureHandleNonResidentARB(Context& ctx, GLuint64 handle) {
    if (!enabled(ctx, "glMakeTextureHandleNonResidentARB")) return;
    BindlessRegistry& registry = ctx.share().bindless();
    if (!registry.find(handle, false) || !ctx.residentHandles.count(static_cast<uint32_t>(handle)))
        return ctx.setError(GL_INVALID_OPERATION);
    registry.makeNonResident(ctx, handle);
    ctx.markDirty(kDirtyTextures);
}

GLuint64 GetImageHandleARB(Context& ctx, GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum format) {
    if (!enabled(ctx, "glGetImageHandleARB")) return 0;
    RefPtr<Texture> tex = namedTexture(ctx, texture);
    if (!tex || level < 0 || level >= Texture::kMaxLevels || layer < 0) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    const bool buffer = tex->target == GL_TEXTURE_BUFFER;
    if (!buffer && !tex->image(0, level).defined()) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    if (!layered && !buffer && layer >= layersAt(*tex, level)) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    if (!isImageFormat(format)) {
        ctx.setError(GL_INVALID_VALUE);
        return 0;
    }
    if (buffer ? !tex->buffer : !textureComplete(ctx, *tex, &tex->sampler)) {
        ctx.setError(GL_INVALID_OPERATION);
        return 0;
    }
    if (layered) {
        switch (tex->target) {
        case GL_TEXTURE_3D: case GL_TEXTURE_1D_ARRAY: case GL_TEXTURE_2D_ARRAY: case GL_TEXTURE_CUBE_MAP:
        case GL_TEXTURE_CUBE_MAP_ARRAY: case GL_TEXTURE_2D_MULTISAMPLE_ARRAY:
            break;
        default:
            ctx.setError(GL_INVALID_OPERATION);
            return 0;
        }
    }
    // Images are written by shaders and may read the texels in another
    // format: the storage gains both usages (as glBindImageTexture).
    if (!tex->shaderWrite || !tex->formatViews) {
        tex->shaderWrite = tex->formatViews = true;
        tex->storageDirty = true;
    }
    return ctx.share().bindless().imageHandle(ctx, *tex, level, layered != GL_FALSE, layered ? 0 : layer, format);
}

void MakeImageHandleResidentARB(Context& ctx, GLuint64 handle, GLenum access) {
    if (!enabled(ctx, "glMakeImageHandleResidentARB")) return;
    if (access != GL_READ_ONLY && access != GL_WRITE_ONLY && access != GL_READ_WRITE) return ctx.setError(GL_INVALID_ENUM);
    BindlessRegistry& registry = ctx.share().bindless();
    if (!registry.find(handle, true) || ctx.residentHandles.count(static_cast<uint32_t>(handle)))
        return ctx.setError(GL_INVALID_OPERATION);
    registry.makeResident(ctx, handle, access);
    ctx.markDirty(kDirtyTextures);
}

void MakeImageHandleNonResidentARB(Context& ctx, GLuint64 handle) {
    if (!enabled(ctx, "glMakeImageHandleNonResidentARB")) return;
    BindlessRegistry& registry = ctx.share().bindless();
    if (!registry.find(handle, true) || !ctx.residentHandles.count(static_cast<uint32_t>(handle)))
        return ctx.setError(GL_INVALID_OPERATION);
    registry.makeNonResident(ctx, handle);
    ctx.markDirty(kDirtyTextures);
}

GLboolean IsTextureHandleResidentARB(Context& ctx, GLuint64 handle) {
    if (!enabled(ctx, "glIsTextureHandleResidentARB")) return GL_FALSE;
    if (!ctx.share().bindless().find(handle, false)) {
        ctx.setError(GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    return ctx.residentHandles.count(static_cast<uint32_t>(handle)) ? GL_TRUE : GL_FALSE;
}

GLboolean IsImageHandleResidentARB(Context& ctx, GLuint64 handle) {
    if (!enabled(ctx, "glIsImageHandleResidentARB")) return GL_FALSE;
    if (!ctx.share().bindless().find(handle, true)) {
        ctx.setError(GL_INVALID_OPERATION);
        return GL_FALSE;
    }
    return ctx.residentHandles.count(static_cast<uint32_t>(handle)) ? GL_TRUE : GL_FALSE;
}

}  // namespace wmgl::api
