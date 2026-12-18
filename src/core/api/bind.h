// What the glBind* commands share with direct state access (dsa.mm, dsa_ext.mm).
#pragma once

#include <utility>

#include "core/context.h"

namespace wmgl::api {

// Puts `value` in `slot` until the end of the scope.
template <class T>
class BindingSwap {
public:
    BindingSwap(T& slot, T value) : slot_(slot), saved_(slot) { slot_ = std::move(value); }
    ~BindingSwap() { slot_ = std::move(saved_); }
    BindingSwap(const BindingSwap&) = delete;
    BindingSwap& operator=(const BindingSwap&) = delete;

private:
    T& slot_;
    T saved_;
};

// The object a glBind* of `name` binds: made if the name has none yet, null
// for buffer, framebuffer and renderbuffer 0, the default texture for
// texture 0. `ok` is false after an error. Names glGen* did not give are
// used too, except in core profile contexts (`createUnused` for the two
// whose EXT commands have no such exception).
RefPtr<Buffer> bufferForBind(Context& ctx, GLuint name, bool& ok);
RefPtr<Texture> textureForBind(Context& ctx, GLenum target, GLuint name, bool& ok);
RefPtr<Framebuffer> framebufferForBind(Context& ctx, GLuint name, bool createUnused, bool& ok);
RefPtr<Renderbuffer> renderbufferForBind(Context& ctx, GLuint name, bool createUnused, bool& ok);
RefPtr<VertexArray> vertexArrayForBind(Context& ctx, GLuint name, bool& ok);

}  // namespace wmgl::api
