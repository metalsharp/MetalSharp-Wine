// GL_ARB_bindless_texture: texture and image handles.
//
// A handle is an index into its share group's handle heap, a Metal buffer of
// 16-byte entries: the resource IDs of the handle's texture view and sampler
// state. Shaders read handles as uvec2 (shader/spirv_passes.h
// lowerBindlessHandles) and index the heap, which every stage that uses
// handles finds in its storage argument buffer (StageOutput::StorageArg
// bindlessHeap). Zero is never a handle.
//
// The heap is replaced, never written in place, when an entry changes (a new
// handle, or rebuilt storage under one): draws already recorded keep the
// snapshot they were given. Draws make the views of the handles resident in
// their context (and of the program's bound-mode handle uniforms) resident
// on the encoder.
#pragma once

#import <Metal/Metal.h>

#include <map>
#include <memory>
#include <mutex>
#include <tuple>
#include <vector>

#include "core/objects.h"

namespace wmgl {

class Context;

struct BindlessHandle {
    enum class Kind : uint8_t {
        Texture,      // glGetTextureHandleARB, glGetTextureSamplerHandleARB
        Image,        // glGetImageHandleARB
        UnitTexture,  // a bound-mode sampler uniform's texture unit contents (never given out)
        UnitImage,    // a bound-mode image uniform's image unit contents (never given out)
    };
    Kind kind = Kind::Texture;
    RefPtr<Texture> texture;  // null: an incomplete unit's dummy texture
    RefPtr<Sampler> sampler;  // glGetTextureSamplerHandleARB's sampler object
    RefPtr<Buffer> buffer;    // a buffer texture's buffer when the handle was made
    // Images: the level, layers and format the handle names, and the GL
    // image type its view has. Unit handles: the uniform's GL type.
    GLint level = 0;
    bool layered = false;
    GLint layer = 0;
    GLenum format = 0;
    GLenum type = 0;
    // The heap entry, and the storage it was made from (a texture's, or a
    // buffer texture's buffer): rebuilt storage remakes the entry.
    id<MTLTexture> view = nil;
    id<MTLSamplerState> samplerState = nil;
    id source = nil;
    int residentContexts = 0;
    // Its texture or sampler name was deleted: it goes when no context has it resident.
    bool orphaned = false;
    bool isUnit() const { return kind == Kind::UnitTexture || kind == Kind::UnitImage; }
    bool isImage() const { return kind == Kind::Image || kind == Kind::UnitImage; }
};

class BindlessRegistry {
public:
    BindlessRegistry();
    ~BindlessRegistry();

    // The handle of `texture` sampled with its own parameters or `sampler`'s,
    // made on first use; 0 (with the GL error set) when it cannot be.
    uint64_t textureHandle(Context& ctx, Texture& texture, Sampler* sampler);
    uint64_t imageHandle(Context& ctx, Texture& texture, GLint level, bool layered, GLint layer, GLenum format);
    // The handle of `value`, if it is one the application was given.
    BindlessHandle* find(uint64_t value, bool image);

    // Residency in one context (Context::residentHandles).
    void makeResident(Context& ctx, uint64_t value, GLenum access);
    void makeNonResident(Context& ctx, uint64_t value);
    void contextGone(Context& ctx);

    // A texture or sampler name was deleted: its handles go (once no context has them resident).
    void deleted(const Texture* texture);
    void deleted(const Sampler* sampler);
    // Whether a buffer texture with handles reads `buffer` (glBufferData is
    // then an error).
    bool referencesBuffer(const Buffer* buffer);

    // Draws. The entry of a bound-mode uniform: `texture` (null for an
    // incomplete unit) with `sampler`, as the draw resolved the unit; the
    // view and sampler state are what it samples.
    struct UnitKey {
        const void* texture;
        const void* sampler;
        GLenum type;
        GLint level;
        GLint layer;
        bool layered;
        GLenum format;
        auto tie() const { return std::tie(texture, sampler, type, level, layer, layered, format); }
        bool operator<(const UnitKey& o) const { return tie() < o.tie(); }
    };
    uint32_t unitHandle(const UnitKey& key, Texture* texture, Sampler* sampler, bool image, id<MTLTexture> view,
                        id<MTLSamplerState> samplerState);
    // Brings the entries of `ctx`'s resident handles up to date (storage may
    // be rebuilt: not while an encoder is open), records their use by the
    // command buffer being recorded, and returns the heap with the views the
    // draw makes resident: read (`read`) or written (`written`). `units` are
    // the draw's bound-mode handles, with their image units' access.
    id<MTLBuffer> prepare(Context& ctx, const std::vector<std::pair<uint32_t, GLenum>>& units,
                          std::vector<id<MTLTexture>>& read, std::vector<id<MTLTexture>>& written);

private:
    bool refresh(Context& ctx, BindlessHandle& handle);  // true if the entry changed
    uint32_t add(std::unique_ptr<BindlessHandle> handle);
    void remove(uint32_t index);
    void use(Context& ctx, BindlessHandle& handle, GLenum access, std::vector<id<MTLTexture>>& read,
             std::vector<id<MTLTexture>>& written);

    std::mutex mutex_;
    std::vector<std::unique_ptr<BindlessHandle>> handles_;  // by index; [0] stays empty
    std::vector<uint32_t> free_;
    std::map<std::pair<const Texture*, const Sampler*>, uint32_t> textureHandles_;
    std::map<std::tuple<const Texture*, GLint, bool, GLint, GLenum>, uint32_t> imageHandles_;
    std::map<UnitKey, uint32_t> unitHandles_;
    std::map<const Buffer*, int> bufferHandles_;  // handles of buffer textures, by buffer
    id<MTLBuffer> heap_ = nil;
    bool dirty_ = true;
    uint64_t heapLastUse_ = 0;
    // Replaced heaps, until the command buffers that read them complete.
    std::vector<std::pair<id<MTLBuffer>, uint64_t>> retired_;
};

// The handle heap's GL image type for an image handle of `texture`
// (GetImageHandleARB names no image type: the view follows the texture).
GLenum bindlessImageType(const Texture& texture, bool layered);

}  // namespace wmgl
