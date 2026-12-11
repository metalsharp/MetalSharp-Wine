#include "core/bindless.h"

#include <algorithm>
#include <cstring>

#include "core/context.h"
#include "core/format/formats.h"
#include "core/metal/device.h"
#include "core/metal/pipeline_cache.h"
#include "core/share_group.h"
#include "core/state.h"
#include "core/texture_storage.h"
#include "core/util/log.h"

namespace wmgl {

namespace {

constexpr size_t kEntryBytes = 16;  // shader/border.cpp spvBindlessEntry: texture and sampler resource IDs

// The storage a handle's view is made of.
id storageOf(const Texture& tex) {
    if (tex.target == GL_TEXTURE_BUFFER) return tex.buffer ? tex.buffer->mtl : nil;
    return tex.root().mtl;
}

// Whether a texture handle samples with depth comparisons: the shader's
// sampler type is not known when the handle is made, and GL leaves sampling a
// depth texture whose compare mode does not match its sampler type undefined.
bool compares(const Texture& tex, const SamplerParams& params) {
    const FormatInfo* format = tex.baseImage().format;
    return params.compareMode == GL_COMPARE_REF_TO_TEXTURE && format && format->isDepth() &&
           tex.depthStencilMode != GL_STENCIL_INDEX;
}

}  // namespace

GLenum bindlessImageType(const Texture& texture, bool layered) {
    switch (texture.target) {
    case GL_TEXTURE_1D: return GL_IMAGE_1D;
    case GL_TEXTURE_1D_ARRAY: return layered ? GL_IMAGE_1D_ARRAY : GL_IMAGE_1D;
    case GL_TEXTURE_2D: return GL_IMAGE_2D;
    case GL_TEXTURE_RECTANGLE: return GL_IMAGE_2D_RECT;
    case GL_TEXTURE_3D: return layered ? GL_IMAGE_3D : GL_IMAGE_2D;
    case GL_TEXTURE_2D_ARRAY: return layered ? GL_IMAGE_2D_ARRAY : GL_IMAGE_2D;
    case GL_TEXTURE_CUBE_MAP: return layered ? GL_IMAGE_CUBE : GL_IMAGE_2D;
    case GL_TEXTURE_CUBE_MAP_ARRAY: return layered ? GL_IMAGE_CUBE_MAP_ARRAY : GL_IMAGE_2D;
    case GL_TEXTURE_BUFFER: return GL_IMAGE_BUFFER;
    case GL_TEXTURE_2D_MULTISAMPLE: return GL_IMAGE_2D_MULTISAMPLE;
    case GL_TEXTURE_2D_MULTISAMPLE_ARRAY: return layered ? GL_IMAGE_2D_MULTISAMPLE_ARRAY : GL_IMAGE_2D_MULTISAMPLE;
    default: return GL_IMAGE_2D;
    }
}

BindlessRegistry::BindlessRegistry() {
    handles_.emplace_back();
    generations_.push_back(0);
}

BindlessRegistry::~BindlessRegistry() = default;

uint32_t BindlessRegistry::add(std::unique_ptr<BindlessHandle> handle) {
    // A buffer texture's buffer may not be respecified while handles name it
    // (its texture's glTexBuffer may not change it either).
    if (!handle->isUnit() && handle->texture && handle->texture->target == GL_TEXTURE_BUFFER && handle->texture->buffer) {
        handle->buffer = handle->texture->buffer;
        ++bufferHandles_[handle->buffer.get()];
    }
    uint32_t index;
    if (!free_.empty()) {
        index = free_.back();
        free_.pop_back();
        handles_[index] = std::move(handle);
        ++generations_[index];
    } else {
        index = static_cast<uint32_t>(handles_.size());
        handles_.push_back(std::move(handle));
        generations_.push_back(1);
    }
    dirty_ = true;
    return index;
}

void BindlessRegistry::remove(uint32_t index) {
    BindlessHandle& h = *handles_[index];
    if (h.kind == BindlessHandle::Kind::Texture) {
        textureHandles_.erase({h.texture.get(), h.sampler.get()});
        if (h.texture) --h.texture->handleRefs;
        if (h.sampler) --h.sampler->handleRefs;
    } else if (h.kind == BindlessHandle::Kind::Image) {
        imageHandles_.erase({h.texture.get(), h.level, h.layered, h.layer, h.format});
        if (h.texture) --h.texture->handleRefs;
    }
    if (!h.isUnit() && h.buffer) {
        auto it = bufferHandles_.find(h.buffer.get());
        if (it != bufferHandles_.end() && --it->second == 0) bufferHandles_.erase(it);
    }
    handles_[index].reset();
    free_.push_back(index);
    dirty_ = true;
}

bool BindlessRegistry::refresh(Context& ctx, BindlessHandle& h) {
    if (h.isUnit()) return false;  // the draw resolves units itself (unitHandle)
    Texture& tex = *h.texture;
    if (h.view && storageOf(tex) == h.source && !tex.storageDirty && !tex.root().storageDirty) return false;
    id<MTLTexture> view = nil;
    id<MTLSamplerState> sampler = nil;
    if (h.kind == BindlessHandle::Kind::Texture) {
        const SamplerParams& params = h.sampler ? h.sampler->params : tex.sampler;
        if (textureComplete(ctx, tex, &params)) {
            view = samplingView(ctx, tex, params.srgbDecode == GL_SKIP_DECODE_EXT);
            sampler = samplerState(ctx, tex, params, compares(tex, params));
        }
        if (!view) {
            view = dummyTexture(GL_SAMPLER_2D);
            sampler = samplerState(ctx, SamplerParams(), false);
        }
        sampler = ctx.share().pipelines().argumentSampler(sampler);
    } else {
        ImageUnit unit;
        unit.texture = h.texture;
        unit.level = h.level;
        unit.layered = h.layered;
        unit.layer = h.layer;
        unit.access = GL_READ_WRITE;
        unit.format = h.format;
        view = imageView(ctx, unit, h.type, 0, &h.shadow);
        if (!view) view = dummyImage(h.type);
    }
    h.source = storageOf(tex);
    const bool changed = view != h.view || sampler != h.samplerState;
    h.view = view;
    h.samplerState = sampler;
    return changed;
}

uint64_t BindlessRegistry::textureHandle(Context& ctx, Texture& texture, Sampler* sampler) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = textureHandles_.find({&texture, sampler});
    if (it != textureHandles_.end()) return valueOf(it->second);
    auto h = std::make_unique<BindlessHandle>();
    h->kind = BindlessHandle::Kind::Texture;
    h->texture = &texture;
    h->sampler = sampler;
    refresh(ctx, *h);
    ++texture.handleRefs;
    if (sampler) ++sampler->handleRefs;
    const uint32_t index = add(std::move(h));
    textureHandles_[{&texture, sampler}] = index;
    return valueOf(index);
}

uint64_t BindlessRegistry::imageHandle(Context& ctx, Texture& texture, GLint level, bool layered, GLint layer,
                                       GLenum format) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto key = std::make_tuple(static_cast<const Texture*>(&texture), level, layered, layer, format);
    auto it = imageHandles_.find(key);
    if (it != imageHandles_.end()) return valueOf(it->second);
    auto h = std::make_unique<BindlessHandle>();
    h->kind = BindlessHandle::Kind::Image;
    h->texture = &texture;
    h->level = level;
    h->layered = layered;
    h->layer = layer;
    h->format = format;
    h->type = bindlessImageType(texture, layered);
    refresh(ctx, *h);
    ++texture.handleRefs;
    const uint32_t index = add(std::move(h));
    imageHandles_[key] = index;
    return valueOf(index);
}

BindlessHandle* BindlessRegistry::find(uint64_t value, bool image) {
    std::lock_guard<std::mutex> lock(mutex_);
    return findLocked(value, image);
}

BindlessHandle* BindlessRegistry::findLocked(uint64_t value, bool image) {
    const uint32_t index = static_cast<uint32_t>(value);
    if (index == 0 || index >= handles_.size() || value >> 32 != generations_[index]) return nullptr;
    BindlessHandle* h = handles_[index].get();
    if (!h || h->isUnit() || h->isImage() != image) return nullptr;
    return h;
}

bool BindlessRegistry::makeResident(Context& ctx, uint64_t value, bool image, GLenum access) {
    std::lock_guard<std::mutex> lock(mutex_);
    BindlessHandle* h = findLocked(value, image);
    if (!h || !ctx.residentHandles.emplace(static_cast<uint32_t>(value), access).second) return false;
    ++h->residentContexts;
    ++ctx.residentVersion;
    return true;
}

bool BindlessRegistry::makeNonResident(Context& ctx, uint64_t value, bool image) {
    std::lock_guard<std::mutex> lock(mutex_);
    const uint32_t index = static_cast<uint32_t>(value);
    BindlessHandle* h = findLocked(value, image);
    if (!h || !ctx.residentHandles.erase(index)) return false;
    ++ctx.residentVersion;
    if (--h->residentContexts == 0 && h->orphaned) remove(index);
    return true;
}

bool BindlessRegistry::resident(Context& ctx, uint64_t value, bool image, bool& valid) {
    std::lock_guard<std::mutex> lock(mutex_);
    valid = findLocked(value, image) != nullptr;
    return valid && ctx.residentHandles.count(static_cast<uint32_t>(value)) != 0;
}

void BindlessRegistry::contextGone(Context& ctx) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [index, access] : ctx.residentHandles) {
        if (index >= handles_.size() || !handles_[index]) continue;
        BindlessHandle& h = *handles_[index];
        if (--h.residentContexts == 0 && h.orphaned) remove(index);
    }
    ctx.residentHandles.clear();
}

void BindlessRegistry::deleted(Context& ctx, const Texture* texture) {
    std::lock_guard<std::mutex> lock(mutex_);
    deletedLocked(ctx, [&](const BindlessHandle& h) { return h.texture.get() == texture; });
}

void BindlessRegistry::deleted(Context& ctx, const Sampler* sampler) {
    std::lock_guard<std::mutex> lock(mutex_);
    deletedLocked(ctx, [&](const BindlessHandle& h) { return h.sampler.get() == sampler; });
}

void BindlessRegistry::deletedLocked(Context& ctx, const std::function<bool(const BindlessHandle&)>& uses) {
    for (uint32_t i = 1; i < handles_.size(); ++i) {
        BindlessHandle* h = handles_[i].get();
        if (!h || !uses(*h)) continue;
        if (h->isUnit()) {
            std::erase_if(unitHandles_, [&](const auto& e) { return e.second == i; });
            remove(i);
            continue;
        }
        // Non-resident in the deleting context (ARB_bindless_texture: "the
        // handles ... are made non-resident in the current context").
        if (ctx.residentHandles.erase(i)) {
            ++ctx.residentVersion;
            --h->residentContexts;
        }
        if (h->residentContexts == 0) remove(i);
        else h->orphaned = true;
    }
}

bool BindlessRegistry::referencesBuffer(const Buffer* buffer) {
    std::lock_guard<std::mutex> lock(mutex_);
    return bufferHandles_.count(buffer) != 0;
}

uint32_t BindlessRegistry::unitHandle(const UnitKey& key, Texture* texture, Sampler* sampler, bool image,
                                      id<MTLTexture> view, id<MTLSamplerState> samplerState) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = unitHandles_.find(key);
    if (it != unitHandles_.end()) {
        BindlessHandle& h = *handles_[it->second];
        if (h.view != view || h.samplerState != samplerState) {
            h.view = view;
            h.samplerState = samplerState;
            dirty_ = true;
        }
        return it->second;
    }
    auto h = std::make_unique<BindlessHandle>();
    h->kind = image ? BindlessHandle::Kind::UnitImage : BindlessHandle::Kind::UnitTexture;
    h->texture = texture;
    h->sampler = sampler;
    h->type = key.type;
    h->view = view;
    h->samplerState = samplerState;
    const uint32_t index = add(std::move(h));
    unitHandles_[key] = index;
    return index;
}

void BindlessRegistry::use(Context& ctx, BindlessHandle& h, GLenum access, std::vector<id<MTLTexture>>& read,
                           std::vector<id<MTLTexture>>& written) {
    if (!h.view) return;
    const bool writes = h.isImage() && access != GL_READ_ONLY;
    (writes ? written : read).push_back(h.view);
    Texture* tex = h.texture.get();
    if (!tex) return;
    const uint64_t serial = ctx.stream().serial();
    tex->lastUseSerial = serial;
    tex->root().touchSerial = serial;
    if (Buffer* buffer = tex->target == GL_TEXTURE_BUFFER ? tex->buffer.get() : nullptr) {
        buffer->lastUseSerial = serial;
        if (writes) {
            // Stores to a buffer image change the buffer: CPU reads and later uploads wait for this work.
            buffer->lastWriteSerial = serial;
            buffer->shadowValid = false;
            ++buffer->version;
        }
    }
    if (writes) ctx.stream().noteShaderWrites();
}

id<MTLBuffer> BindlessRegistry::prepare(Context& ctx, const std::vector<std::pair<uint32_t, GLenum>>& units,
                                        std::vector<id<MTLTexture>>& read, std::vector<id<MTLTexture>>& written,
                                        std::vector<std::pair<ImageShadow, bool>>& shadows) {
    std::lock_guard<std::mutex> lock(mutex_);
    read.clear();
    written.clear();
    shadows.clear();
    for (const auto& [index, access] : ctx.residentHandles) {
        if (index >= handles_.size() || !handles_[index]) continue;
        BindlessHandle& h = *handles_[index];
        if (refresh(ctx, h)) dirty_ = true;
        use(ctx, h, access, read, written);
        if (h.view && h.shadow.shadow == h.view) shadows.emplace_back(h.shadow, access != GL_READ_ONLY);
    }
    for (const auto& [index, access] : units)
        if (index < handles_.size() && handles_[index]) use(ctx, *handles_[index], access, read, written);
    const uint64_t serial = ctx.stream().serial();
    if (dirty_ || !heap_) {
        const size_t count = std::max<size_t>(handles_.size(), 1);
        id<MTLBuffer> heap = [Device::get().mtl() newBufferWithLength:count * kEntryBytes options:MTLResourceStorageModeShared];
        auto* entries = static_cast<uint8_t*>(heap.contents);
        std::memset(entries, 0, count * kEntryBytes);
        for (size_t i = 1; i < handles_.size(); ++i) {
            const BindlessHandle* h = handles_[i].get();
            if (!h) continue;
            if (h->view) std::memcpy(entries + i * kEntryBytes, &(const MTLResourceID&)h->view.gpuResourceID, 8);
            if (h->samplerState) std::memcpy(entries + i * kEntryBytes + 8, &(const MTLResourceID&)h->samplerState.gpuResourceID, 8);
        }
        if (heap_) retired_.emplace_back(heap_, heapLastUse_);
        heap_ = heap;
        dirty_ = false;
    }
    heapLastUse_ = std::max(heapLastUse_, serial);
    Queue& queue = ctx.share().queue;
    std::erase_if(retired_, [&](const auto& r) { return queue.isComplete(r.second); });
    return heap_;
}

}  // namespace wmgl
