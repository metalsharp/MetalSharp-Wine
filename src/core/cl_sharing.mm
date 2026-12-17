// Objects shared with OpenCL (driver.h, "Objects shared with OpenCL"): MetalCL
// uses their Metal storage itself, in turns with OpenGL.

#include "winemetalgl/driver.h"

#include "core/context.h"
#include "core/metal/device.h"
#include "core/texture_storage.h"
#include "core/util/log.h"

#define WMGL_EXPORT extern "C" __attribute__((visibility("default")))

using namespace wmgl;

struct wmgl_share_group {
    RefPtr<ShareGroup> share;
};

struct wmgl_shared_object {
    RefPtr<ShareGroup> share;
    RefPtr<Buffer> buffer;  // also a buffer texture's
    RefPtr<Texture> texture;
    RefPtr<Renderbuffer> renderbuffer;
    id<MTLResource> storage = nil;

    id<MTLResource> current() const {
        if (buffer) return buffer->mtl;
        return texture ? texture->mtl : renderbuffer->mtl;
    }
};

namespace {

// The calling thread's context, if it is one of the group's.
Context* contextOf(const ShareGroup* share) {
    Context* ctx = currentContext();
    return ctx && &ctx->share() == share ? ctx : nullptr;
}

// Whether the stored texels are the format's channels in order, as OpenCL reads them.
bool plainFormat(const FormatInfo* f) {
    return f && !f->compressed && !f->isDepthOrStencil() && !f->storedAlphaIsOne && f->storage != Storage::RGB9E5Float &&
           (f->baseFormat == GL_RED || f->baseFormat == GL_RG || f->baseFormat == GL_RGBA);
}

int shareBuffer(wmgl_shared_object& object, GLuint name, wmgl_shared_info& info) {
    object.buffer = object.share->buffers.getRef(name);
    if (!object.buffer || !object.buffer->mtl) return WMGL_SHARE_NO_OBJECT;
    object.buffer->pinned = true;  // the storage is never replaced behind OpenCL's back
    object.buffer->shadowValid = false;
    info.size = static_cast<unsigned long long>(object.buffer->size);
    return 0;
}

int shareTexture(wmgl_shared_object& object, GLenum target, GLuint name, int level, wmgl_shared_info& info) {
    const bool face = target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
    switch (target) {
    case GL_TEXTURE_1D: case GL_TEXTURE_1D_ARRAY: case GL_TEXTURE_2D: case GL_TEXTURE_2D_ARRAY: case GL_TEXTURE_3D:
    case GL_TEXTURE_RECTANGLE: case GL_TEXTURE_BUFFER: break;
    case GL_TEXTURE_2D_MULTISAMPLE: case GL_TEXTURE_2D_MULTISAMPLE_ARRAY: return WMGL_SHARE_MULTISAMPLE;
    default:
        if (!face) return WMGL_SHARE_BAD_TARGET;
    }
    object.texture = object.share->textures.getRef(name);
    if (!object.texture || !object.texture->target) return WMGL_SHARE_NO_OBJECT;
    Texture& tex = *object.texture;
    if (tex.target != (face ? static_cast<GLenum>(GL_TEXTURE_CUBE_MAP) : target)) return WMGL_SHARE_BAD_TARGET;

    if (target == GL_TEXTURE_BUFFER) {
        if (level) return WMGL_SHARE_BAD_LEVEL;
        const FormatInfo* f = formatInfo(tex.bufferFormat);
        if (!tex.buffer || !tex.buffer->mtl) return WMGL_SHARE_NO_OBJECT;
        if (!plainFormat(f)) return WMGL_SHARE_BAD_FORMAT;
        object.buffer = tex.buffer;
        object.buffer->pinned = true;
        object.buffer->shadowValid = false;
        info.internal_format = tex.bufferFormat;
        info.offset = static_cast<unsigned long long>(tex.bufferOffset);
        const GLsizeiptr rest = object.buffer->size - tex.bufferOffset;
        info.size = static_cast<unsigned long long>(tex.bufferSize < 0 ? rest : std::min(tex.bufferSize, rest));
        return 0;
    }

    const int f = face ? static_cast<int>(target - GL_TEXTURE_CUBE_MAP_POSITIVE_X) : 0;
    if (level < 0 || level >= Texture::kMaxLevels) return WMGL_SHARE_BAD_LEVEL;
    if (tex.immutable && level >= tex.immutableLevels) return WMGL_SHARE_BAD_LEVEL;
    const TextureImage& image = tex.image(f, level);
    if (!image.defined()) return tex.image(f, 0).defined() || level ? WMGL_SHARE_BAD_LEVEL : WMGL_SHARE_NO_OBJECT;
    if (image.width <= 0 || image.height <= 0 || image.depth <= 0) return WMGL_SHARE_NO_OBJECT;
    if (!plainFormat(image.format)) return WMGL_SHARE_BAD_FORMAT;

    Texture& root = tex.root();
    Context* ctx = contextOf(object.share.get());
    if (!root.clShared) {
        if (!ctx) return WMGL_SHARE_NO_CONTEXT;
        root.clShared = root.shaderWrite = root.formatViews = root.storageDirty = tex.storageDirty = true;
        ctx->markDirty(kDirtyTextures | kDirtyFramebuffer);
    }
    if (!tex.mtl || tex.storageDirty || root.storageDirty) {
        if (!ctx) return WMGL_SHARE_NO_CONTEXT;
        if (!ensureTextureStorage(*ctx, root) || !ensureTextureStorage(*ctx, tex)) return WMGL_SHARE_NO_OBJECT;
        // The copy keeps the storage before it: committed now, or a program that
        // shares many large textures before it flushes runs out of memory.
        ctx->stream().flush(true);
    }
    if (ctx && !imageHasStorage(*ctx, tex, f, level)) return WMGL_SHARE_BAD_LEVEL;
    info.internal_format = image.internalFormat;
    info.level = static_cast<unsigned>(level);
    info.levels = static_cast<unsigned>(tex.mtlLevels);
    info.slice = static_cast<unsigned>(f);
    info.width = static_cast<unsigned>(image.width);
    info.height = static_cast<unsigned>(image.height);
    info.depth = static_cast<unsigned>(image.depth);
    return 0;
}

int shareRenderbuffer(wmgl_shared_object& object, GLuint name, wmgl_shared_info& info) {
    object.renderbuffer = object.share->renderbuffers.getRef(name);
    if (!object.renderbuffer || !object.renderbuffer->mtl) return WMGL_SHARE_NO_OBJECT;
    Renderbuffer& rb = *object.renderbuffer;
    if (rb.samples) return WMGL_SHARE_MULTISAMPLE;
    if (!plainFormat(rb.format)) return WMGL_SHARE_BAD_FORMAT;
    if (rb.mtl.storageMode != MTLStorageModeShared) {
        Context* ctx = contextOf(object.share.get());
        if (!ctx) return WMGL_SHARE_NO_CONTEXT;
        MTLTextureDescriptor* desc = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:rb.mtl.pixelFormat
                                                                                         width:rb.mtl.width
                                                                                        height:rb.mtl.height
                                                                                     mipmapped:NO];
        desc.storageMode = MTLStorageModeShared;
        desc.allowGPUOptimizedContents = NO;
        desc.usage = rb.mtl.usage | MTLTextureUsageShaderRead | MTLTextureUsageShaderWrite | MTLTextureUsagePixelFormatView;
        id<MTLTexture> texture = [Device::get().mtl() newTextureWithDescriptor:desc];
        if (!texture) return WMGL_SHARE_NO_OBJECT;
        ctx->stream().resolvePendingClearFor(rb.mtl);
        id<MTLBlitCommandEncoder> blit = ctx->stream().uploadBlit(true);
        [blit copyFromTexture:rb.mtl toTexture:texture];
        rb.mtl = texture;
        rb.linearView = nil;
        ctx->markDirty(kDirtyFramebuffer);
    }
    info.internal_format = rb.format->internalFormat;
    info.levels = info.depth = 1;
    info.width = static_cast<unsigned>(rb.width);
    info.height = static_cast<unsigned>(rb.height);
    return 0;
}

}  // namespace

WMGL_EXPORT wmgl_share_group* wmgl_share_group_of(wmgl_context* handle) {
    Context* ctx = reinterpret_cast<Context*>(handle);
    return ctx ? new wmgl_share_group{RefPtr<ShareGroup>(&ctx->share())} : nullptr;
}

WMGL_EXPORT void wmgl_share_group_release(wmgl_share_group* group) {
    CallPool pool;
    delete group;
}

WMGL_EXPORT wmgl_shared_object* wmgl_shared_create(wmgl_share_group* group, unsigned int target, unsigned int name, int level,
                                                   wmgl_shared_info* info, int* error) {
    CallPool pool;
    auto object = std::make_unique<wmgl_shared_object>();
    object->share = group->share;
    *info = {};
    std::lock_guard<std::recursive_mutex> lock(group->share->mutex);
    *error = !name                             ? WMGL_SHARE_NO_OBJECT
             : target == WMGL_SHARED_BUFFER       ? shareBuffer(*object, name, *info)
             : target == WMGL_SHARED_RENDERBUFFER ? shareRenderbuffer(*object, name, *info)
                                                  : shareTexture(*object, target, name, level, *info);
    if (*error) {
        WMGL_INFO(Driver, "object %u (target 0x%x, level %d) not shared with OpenCL: reason %d", name, target, level, *error);
        return nullptr;
    }
    object->storage = object->current();
    info->storage = (__bridge void*)object->storage;
    info->target = object->texture ? object->texture->target : target;
    return object.release();
}

WMGL_EXPORT void wmgl_shared_release(wmgl_shared_object* object) {
    CallPool pool;
    if (!object) return;
    RefPtr<ShareGroup> share = object->share;  // outlives the lock
    std::lock_guard<std::recursive_mutex> lock(share->mutex);
    delete object;
}

WMGL_EXPORT int wmgl_shared_acquire(wmgl_shared_object* const* objects, unsigned int count) {
    CallPool pool;
    if (!count) return 1;
    ShareGroup* share = objects[0]->share.get();
    // Without a current context the program has flushed its own (glFinish).
    if (Context* ctx = contextOf(share)) {
        ShareLock lock(*ctx);
        ctx->stream().flush();
    }
    share->queue.waitCommitted();
    std::lock_guard<std::recursive_mutex> lock(share->mutex);
    for (unsigned int i = 0; i < count; ++i)
        if (objects[i]->current() != objects[i]->storage) return 0;
    return 1;
}

WMGL_EXPORT unsigned long long wmgl_shared_return(wmgl_shared_object* const* objects, unsigned int count) {
    CallPool pool;
    if (!count) return 0;
    ShareGroup* share = objects[0]->share.get();
    std::lock_guard<std::recursive_mutex> lock(share->mutex);
    Context* ctx = contextOf(share);
    if (ctx) ctx->stream().flush();  // what comes next goes into a command buffer after the gate
    const uint64_t serial = share->queue.beginExternal();
    for (unsigned int i = 0; i < count; ++i) {
        wmgl_shared_object& object = *objects[i];
        if (object.buffer) {
            object.buffer->lastUseSerial = object.buffer->lastWriteSerial = serial;
            object.buffer->shadowValid = false;
            ++object.buffer->version;
        }
        if (object.texture) {
            object.texture->root().touchSerial = object.texture->root().lastUseSerial = serial;
            ++object.texture->version;
        }
    }
    if (ctx) ctx->markDirty(kDirtyVertexInput | kDirtyUniformBuffers | kDirtyTextures);
    return serial;
}

WMGL_EXPORT void wmgl_shared_finished(wmgl_share_group* group, unsigned long long ticket) {
    if (ticket) group->share->queue.endExternal(ticket);
}
