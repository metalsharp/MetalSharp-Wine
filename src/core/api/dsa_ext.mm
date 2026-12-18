// GL_EXT_direct_state_access: the commands of OpenGL 1.0 to 4.x that name
// their object, texture unit or matrix stack. Compatibility profile only, as
// much of it is fixed-function state. (What GL_ARB_direct_state_access took
// over of it is in dsa.mm; glNamedProgram* are in arb_program.mm.)
//
// As there, each command runs the bind-to-edit or selector implementation
// with the object, or the selector, put in place for the call. Unlike there,
// an unused name becomes an object of the kind, and the commands take the
// texture's target, which must be the one it has.
#include "core/api/bind.h"
#include "core/compat/compat_api.h"
#include "core/limits.h"
#include "gl_api.gen.h"

namespace wmgl::api {
namespace {

bool dsaExt(Context& ctx, const char* command) {
    if (ctx.isCompat()) return true;
    ctx.unimplemented(command);
    return false;
}

// The scopes below are false after an error.

// A matrix mode: glMatrixMode's, or a texture unit for its texture matrix.
class MatrixScope {
public:
    MatrixScope(Context& ctx, const char* command, GLenum mode)
        : mode_(ctx.state.fixed.matrixMode, 0), unit_(ctx.state.activeTexture, ctx.state.activeTexture) {
        if (!dsaExt(ctx, command)) return;
        if (mode >= GL_TEXTURE0 && mode <= GL_TEXTURE31) {
            ctx.state.activeTexture = mode - GL_TEXTURE0;
            mode = GL_TEXTURE;
        }
        MatrixMode(ctx, mode);
        ok_ = ctx.state.fixed.matrixMode != 0;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<GLenum> mode_;
    BindingSwap<GLuint> unit_;
    bool ok_ = false;
};

// The active texture unit.
class UnitScope {
public:
    UnitScope(Context& ctx, const char* command, GLenum texunit) : unit_(ctx.state.activeTexture, ctx.state.activeTexture) {
        if (!dsaExt(ctx, command)) return;
        if (texunit - GL_TEXTURE0 >= static_cast<GLuint>(limits::kMaxCombinedTextureUnits)) {
            ctx.setError(GL_INVALID_OPERATION);
            return;
        }
        ctx.state.activeTexture = texunit - GL_TEXTURE0;
        ok_ = true;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<GLuint> unit_;
    bool ok_ = false;
};

// The client active texture unit; past MAX_TEXTURE_COORDS, `error`.
class ClientUnitScope {
public:
    ClientUnitScope(Context& ctx, const char* command, GLuint unit, GLenum error)
        : unit_(ctx.state.fixed.clientActiveTexture, ctx.state.fixed.clientActiveTexture) {
        if (!dsaExt(ctx, command)) return;
        if (unit >= static_cast<GLuint>(FixedState::kTextureUnits)) {
            ctx.setError(error);
            return;
        }
        ctx.state.fixed.clientActiveTexture = unit;
        ok_ = true;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<GLuint> unit_;
    bool ok_ = false;
};

// A texture, at its target on the active unit. Texture 0 is the target's
// default texture, or its proxy.
class TextureScope {
public:
    TextureScope(Context& ctx, const char* command, GLenum target, GLuint texture) {
        if (!dsaExt(ctx, command)) return;
        switch (target) {
        case GL_PROXY_TEXTURE_1D: case GL_PROXY_TEXTURE_2D: case GL_PROXY_TEXTURE_3D: case GL_PROXY_TEXTURE_1D_ARRAY:
        case GL_PROXY_TEXTURE_2D_ARRAY: case GL_PROXY_TEXTURE_RECTANGLE: case GL_PROXY_TEXTURE_CUBE_MAP:
        case GL_PROXY_TEXTURE_CUBE_MAP_ARRAY: case GL_PROXY_TEXTURE_2D_MULTISAMPLE:
        case GL_PROXY_TEXTURE_2D_MULTISAMPLE_ARRAY:
            if (texture) {
                ctx.setError(GL_INVALID_OPERATION);
                return;
            }
            ok_ = true;
            return;
        default: break;
        }
        if (target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) target = GL_TEXTURE_CUBE_MAP;
        RefPtr<Texture> object = textureForBind(ctx, target, texture, ok_);
        if (!ok_) return;
        slot_ = &ctx.state.textureUnits[ctx.state.activeTexture].bound[static_cast<size_t>(textureTargetIndex(target))];
        saved_ = std::move(*slot_);
        *slot_ = std::move(object);
    }
    ~TextureScope() {
        if (slot_) *slot_ = std::move(saved_);
    }
    TextureScope(const TextureScope&) = delete;
    TextureScope& operator=(const TextureScope&) = delete;
    explicit operator bool() const { return ok_; }

private:
    RefPtr<Texture>* slot_ = nullptr;
    RefPtr<Texture> saved_;
    bool ok_ = false;
};

// A buffer, at GL_COPY_WRITE_BUFFER. There is no buffer 0.
class BufferScope {
public:
    BufferScope(Context& ctx, const char* command, GLuint buffer) : bound_(ctx.state.copyWriteBuffer, ctx.state.copyWriteBuffer) {
        if (!dsaExt(ctx, command)) return;
        if (!buffer) {
            ctx.setError(GL_INVALID_OPERATION);
            return;
        }
        RefPtr<Buffer> object = bufferForBind(ctx, buffer, ok_);
        if (ok_) ctx.state.copyWriteBuffer = object;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<RefPtr<Buffer>> bound_;
    bool ok_ = false;
};

// A renderbuffer. (The commands give INVALID_OPERATION for renderbuffer 0.)
class RenderbufferScope {
public:
    RenderbufferScope(Context& ctx, const char* command, GLuint renderbuffer)
        : bound_(ctx.state.renderbuffer, ctx.state.renderbuffer) {
        if (!dsaExt(ctx, command)) return;
        RefPtr<Renderbuffer> object = renderbufferForBind(ctx, renderbuffer, true, ok_);
        if (ok_) ctx.state.renderbuffer = object;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<RefPtr<Renderbuffer>> bound_;
    bool ok_ = false;
};

// A framebuffer, for drawing and for reading; 0 is the default framebuffer.
class FramebufferScope {
public:
    FramebufferScope(Context& ctx, const char* command, GLuint framebuffer)
        : draw_(ctx.state.drawFramebuffer, ctx.state.drawFramebuffer), read_(ctx.state.readFramebuffer, ctx.state.readFramebuffer) {
        if (!dsaExt(ctx, command)) return;
        RefPtr<Framebuffer> object = framebufferForBind(ctx, framebuffer, true, ok_);
        if (ok_) ctx.state.drawFramebuffer = ctx.state.readFramebuffer = object;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<RefPtr<Framebuffer>> draw_, read_;
    bool ok_ = false;
};

// A vertex array of glGenVertexArrays'; not 0.
class VertexArrayScope {
public:
    VertexArrayScope(Context& ctx, const char* command, GLuint vaobj) : bound_(ctx.state.vertexArray, ctx.state.vertexArray) {
        if (!dsaExt(ctx, command)) return;
        if (!vaobj) {
            ctx.setError(GL_INVALID_OPERATION);
            return;
        }
        RefPtr<VertexArray> object = vertexArrayForBind(ctx, vaobj, ok_);
        if (ok_) ctx.state.vertexArray = object;
    }
    explicit operator bool() const { return ok_; }

private:
    BindingSwap<RefPtr<VertexArray>> bound_;
    bool ok_ = false;
};

// A vertex array and the buffer (0: client memory) its pointer is an offset into.
class OffsetScope {
public:
    OffsetScope(Context& ctx, const char* command, GLuint vaobj, GLuint buffer, GLintptr offset)
        : array_(ctx, command, vaobj), bound_(ctx.state.arrayBuffer, ctx.state.arrayBuffer) {
        if (!array_) return;
        RefPtr<Buffer> object = bufferForBind(ctx, buffer, ok_);
        if (!ok_) return;
        if (buffer && offset < 0) {
            ctx.setError(GL_INVALID_VALUE);
            ok_ = false;
            return;
        }
        ctx.state.arrayBuffer = object;
    }
    explicit operator bool() const { return ok_; }

private:
    VertexArrayScope array_;
    BindingSwap<RefPtr<Buffer>> bound_;
    bool ok_ = false;
};

}  // namespace

// ------------------------------------------------------------ matrices

void MatrixLoadfEXT(Context& ctx, GLenum mode, const GLfloat* m) {
    MatrixScope matrix(ctx, "glMatrixLoadfEXT", mode);
    if (matrix) LoadMatrixf(ctx, m);
}

void MatrixLoaddEXT(Context& ctx, GLenum mode, const GLdouble* m) {
    MatrixScope matrix(ctx, "glMatrixLoaddEXT", mode);
    if (matrix) LoadMatrixd(ctx, m);
}

void MatrixMultfEXT(Context& ctx, GLenum mode, const GLfloat* m) {
    MatrixScope matrix(ctx, "glMatrixMultfEXT", mode);
    if (matrix) MultMatrixf(ctx, m);
}

void MatrixMultdEXT(Context& ctx, GLenum mode, const GLdouble* m) {
    MatrixScope matrix(ctx, "glMatrixMultdEXT", mode);
    if (matrix) MultMatrixd(ctx, m);
}

void MatrixLoadIdentityEXT(Context& ctx, GLenum mode) {
    MatrixScope matrix(ctx, "glMatrixLoadIdentityEXT", mode);
    if (matrix) LoadIdentity(ctx);
}

void MatrixRotatefEXT(Context& ctx, GLenum mode, GLfloat angle, GLfloat x, GLfloat y, GLfloat z) {
    MatrixScope matrix(ctx, "glMatrixRotatefEXT", mode);
    if (matrix) Rotatef(ctx, angle, x, y, z);
}

void MatrixRotatedEXT(Context& ctx, GLenum mode, GLdouble angle, GLdouble x, GLdouble y, GLdouble z) {
    MatrixScope matrix(ctx, "glMatrixRotatedEXT", mode);
    if (matrix) Rotated(ctx, angle, x, y, z);
}

void MatrixScalefEXT(Context& ctx, GLenum mode, GLfloat x, GLfloat y, GLfloat z) {
    MatrixScope matrix(ctx, "glMatrixScalefEXT", mode);
    if (matrix) Scalef(ctx, x, y, z);
}

void MatrixScaledEXT(Context& ctx, GLenum mode, GLdouble x, GLdouble y, GLdouble z) {
    MatrixScope matrix(ctx, "glMatrixScaledEXT", mode);
    if (matrix) Scaled(ctx, x, y, z);
}

void MatrixTranslatefEXT(Context& ctx, GLenum mode, GLfloat x, GLfloat y, GLfloat z) {
    MatrixScope matrix(ctx, "glMatrixTranslatefEXT", mode);
    if (matrix) Translatef(ctx, x, y, z);
}

void MatrixTranslatedEXT(Context& ctx, GLenum mode, GLdouble x, GLdouble y, GLdouble z) {
    MatrixScope matrix(ctx, "glMatrixTranslatedEXT", mode);
    if (matrix) Translated(ctx, x, y, z);
}

void MatrixFrustumEXT(Context& ctx, GLenum mode, GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear,
                      GLdouble zFar) {
    MatrixScope matrix(ctx, "glMatrixFrustumEXT", mode);
    if (matrix) Frustum(ctx, left, right, bottom, top, zNear, zFar);
}

void MatrixOrthoEXT(Context& ctx, GLenum mode, GLdouble left, GLdouble right, GLdouble bottom, GLdouble top, GLdouble zNear,
                    GLdouble zFar) {
    MatrixScope matrix(ctx, "glMatrixOrthoEXT", mode);
    if (matrix) Ortho(ctx, left, right, bottom, top, zNear, zFar);
}

void MatrixPopEXT(Context& ctx, GLenum mode) {
    MatrixScope matrix(ctx, "glMatrixPopEXT", mode);
    if (matrix) PopMatrix(ctx);
}

void MatrixPushEXT(Context& ctx, GLenum mode) {
    MatrixScope matrix(ctx, "glMatrixPushEXT", mode);
    if (matrix) PushMatrix(ctx);
}

void MatrixLoadTransposefEXT(Context& ctx, GLenum mode, const GLfloat* m) {
    MatrixScope matrix(ctx, "glMatrixLoadTransposefEXT", mode);
    if (matrix) LoadTransposeMatrixf(ctx, m);
}

void MatrixLoadTransposedEXT(Context& ctx, GLenum mode, const GLdouble* m) {
    MatrixScope matrix(ctx, "glMatrixLoadTransposedEXT", mode);
    if (matrix) LoadTransposeMatrixd(ctx, m);
}

void MatrixMultTransposefEXT(Context& ctx, GLenum mode, const GLfloat* m) {
    MatrixScope matrix(ctx, "glMatrixMultTransposefEXT", mode);
    if (matrix) MultTransposeMatrixf(ctx, m);
}

void MatrixMultTransposedEXT(Context& ctx, GLenum mode, const GLdouble* m) {
    MatrixScope matrix(ctx, "glMatrixMultTransposedEXT", mode);
    if (matrix) MultTransposeMatrixd(ctx, m);
}

// ------------------------------------------------------------ client state

void ClientAttribDefaultEXT(Context& ctx, GLbitfield mask) {
    if (!dsaExt(ctx, "glClientAttribDefaultEXT")) return;
    if (mask & GL_CLIENT_PIXEL_STORE_BIT) {
        ctx.state.pack = ctx.state.unpack = PixelStore();
        ctx.state.pixelPackBuffer = ctx.state.pixelUnpackBuffer = nullptr;
    }
    if (mask & GL_CLIENT_VERTEX_ARRAY_BIT) {
        // Vertex array 0, as new.
        ctx.state.vertexArray = ctx.defaultVertexArray;
        Context::ClientArrays(*makeRef<VertexArray>(0u)).restore(*ctx.defaultVertexArray);
        ctx.state.arrayBuffer = nullptr;
        ctx.state.fixed.clientActiveTexture = 0;
        ctx.markDirty(kDirtyVertexInput);
    }
}

void PushClientAttribDefaultEXT(Context& ctx, GLbitfield mask) {
    if (!dsaExt(ctx, "glPushClientAttribDefaultEXT")) return;
    const size_t depth = ctx.clientAttribStack.size();
    PushClientAttrib(ctx, mask);
    if (ctx.clientAttribStack.size() == depth) return;
    // The defaults go to vertex array 0, which is to come back too.
    if (mask & GL_CLIENT_VERTEX_ARRAY_BIT)
        ctx.clientAttribStack.back().defaultArrays = std::make_unique<Context::ClientArrays>(*ctx.defaultVertexArray);
    ClientAttribDefaultEXT(ctx, mask);
}

void MultiTexCoordPointerEXT(Context& ctx, GLenum texunit, GLint size, GLenum type, GLsizei stride, const void* pointer) {
    ClientUnitScope unit(ctx, "glMultiTexCoordPointerEXT", texunit - GL_TEXTURE0, GL_INVALID_OPERATION);
    if (unit) TexCoordPointer(ctx, size, type, stride, pointer);
}

void EnableClientStateiEXT(Context& ctx, GLenum array, GLuint index) {
    ClientUnitScope unit(ctx, "glEnableClientStateiEXT", index, GL_INVALID_VALUE);
    if (!unit) return;
    if (array != GL_TEXTURE_COORD_ARRAY) return ctx.setError(GL_INVALID_ENUM);
    EnableClientState(ctx, array);
}

void DisableClientStateiEXT(Context& ctx, GLenum array, GLuint index) {
    ClientUnitScope unit(ctx, "glDisableClientStateiEXT", index, GL_INVALID_VALUE);
    if (!unit) return;
    if (array != GL_TEXTURE_COORD_ARRAY) return ctx.setError(GL_INVALID_ENUM);
    DisableClientState(ctx, array);
}

void EnableClientStateIndexedEXT(Context& ctx, GLenum array, GLuint index) { EnableClientStateiEXT(ctx, array, index); }
void DisableClientStateIndexedEXT(Context& ctx, GLenum array, GLuint index) { DisableClientStateiEXT(ctx, array, index); }

void GetPointeri_vEXT(Context& ctx, GLenum pname, GLuint index, void** params) {
    ClientUnitScope unit(ctx, "glGetPointeri_vEXT", index, GL_INVALID_VALUE);
    if (!unit) return;
    if (pname != GL_TEXTURE_COORD_ARRAY_POINTER) return ctx.setError(GL_INVALID_ENUM);
    GetPointerv(ctx, pname, params);
}

void GetPointerIndexedvEXT(Context& ctx, GLenum target, GLuint index, void** data) { GetPointeri_vEXT(ctx, target, index, data); }

// ------------------------------------------------------------ textures

void TextureParameterfEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, GLfloat param) {
    TextureScope object(ctx, "glTextureParameterfEXT", target, texture);
    if (object) TexParameterf(ctx, target, pname, param);
}

void TextureParameterfvEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, const GLfloat* params) {
    TextureScope object(ctx, "glTextureParameterfvEXT", target, texture);
    if (object) TexParameterfv(ctx, target, pname, params);
}

void TextureParameteriEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, GLint param) {
    TextureScope object(ctx, "glTextureParameteriEXT", target, texture);
    if (object) TexParameteri(ctx, target, pname, param);
}

void TextureParameterivEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, const GLint* params) {
    TextureScope object(ctx, "glTextureParameterivEXT", target, texture);
    if (object) TexParameteriv(ctx, target, pname, params);
}

void TextureImage1DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint internalformat, GLsizei width,
                       GLint border, GLenum format, GLenum type, const void* pixels) {
    TextureScope object(ctx, "glTextureImage1DEXT", target, texture);
    if (object) TexImage1D(ctx, target, level, internalformat, width, border, format, type, pixels);
}

void TextureImage2DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint internalformat, GLsizei width,
                       GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels) {
    TextureScope object(ctx, "glTextureImage2DEXT", target, texture);
    if (object) TexImage2D(ctx, target, level, internalformat, width, height, border, format, type, pixels);
}

void TextureSubImage1DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format,
                          GLenum type, const void* pixels) {
    TextureScope object(ctx, "glTextureSubImage1DEXT", target, texture);
    if (object) TexSubImage1D(ctx, target, level, xoffset, width, format, type, pixels);
}

void TextureSubImage2DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                          GLsizei height, GLenum format, GLenum type, const void* pixels) {
    TextureScope object(ctx, "glTextureSubImage2DEXT", target, texture);
    if (object) TexSubImage2D(ctx, target, level, xoffset, yoffset, width, height, format, type, pixels);
}

void CopyTextureImage1DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum internalformat, GLint x, GLint y,
                           GLsizei width, GLint border) {
    TextureScope object(ctx, "glCopyTextureImage1DEXT", target, texture);
    if (object) CopyTexImage1D(ctx, target, level, internalformat, x, y, width, border);
}

void CopyTextureImage2DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum internalformat, GLint x, GLint y,
                           GLsizei width, GLsizei height, GLint border) {
    TextureScope object(ctx, "glCopyTextureImage2DEXT", target, texture);
    if (object) CopyTexImage2D(ctx, target, level, internalformat, x, y, width, height, border);
}

void CopyTextureSubImage1DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint x, GLint y,
                              GLsizei width) {
    TextureScope object(ctx, "glCopyTextureSubImage1DEXT", target, texture);
    if (object) CopyTexSubImage1D(ctx, target, level, xoffset, x, y, width);
}

void CopyTextureSubImage2DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x,
                              GLint y, GLsizei width, GLsizei height) {
    TextureScope object(ctx, "glCopyTextureSubImage2DEXT", target, texture);
    if (object) CopyTexSubImage2D(ctx, target, level, xoffset, yoffset, x, y, width, height);
}

void GetTextureImageEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum format, GLenum type, void* pixels) {
    TextureScope object(ctx, "glGetTextureImageEXT", target, texture);
    if (object) GetTexImage(ctx, target, level, format, type, pixels);
}

void GetTextureParameterfvEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, GLfloat* params) {
    TextureScope object(ctx, "glGetTextureParameterfvEXT", target, texture);
    if (object) GetTexParameterfv(ctx, target, pname, params);
}

void GetTextureParameterivEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, GLint* params) {
    TextureScope object(ctx, "glGetTextureParameterivEXT", target, texture);
    if (object) GetTexParameteriv(ctx, target, pname, params);
}

void GetTextureLevelParameterfvEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum pname, GLfloat* params) {
    TextureScope object(ctx, "glGetTextureLevelParameterfvEXT", target, texture);
    if (object) GetTexLevelParameterfv(ctx, target, level, pname, params);
}

void GetTextureLevelParameterivEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum pname, GLint* params) {
    TextureScope object(ctx, "glGetTextureLevelParameterivEXT", target, texture);
    if (object) GetTexLevelParameteriv(ctx, target, level, pname, params);
}

void TextureImage3DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint internalformat, GLsizei width,
                       GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void* pixels) {
    TextureScope object(ctx, "glTextureImage3DEXT", target, texture);
    if (object) TexImage3D(ctx, target, level, internalformat, width, height, depth, border, format, type, pixels);
}

void TextureSubImage3DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                          GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void* pixels) {
    TextureScope object(ctx, "glTextureSubImage3DEXT", target, texture);
    if (object) TexSubImage3D(ctx, target, level, xoffset, yoffset, zoffset, width, height, depth, format, type, pixels);
}

void CopyTextureSubImage3DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                              GLint zoffset, GLint x, GLint y, GLsizei width, GLsizei height) {
    TextureScope object(ctx, "glCopyTextureSubImage3DEXT", target, texture);
    if (object) CopyTexSubImage3D(ctx, target, level, xoffset, yoffset, zoffset, x, y, width, height);
}

void CompressedTextureImage3DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                 GLsizei height, GLsizei depth, GLint border, GLsizei imageSize, const void* bits) {
    TextureScope object(ctx, "glCompressedTextureImage3DEXT", target, texture);
    if (object) CompressedTexImage3D(ctx, target, level, internalformat, width, height, depth, border, imageSize, bits);
}

void CompressedTextureImage2DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                 GLsizei height, GLint border, GLsizei imageSize, const void* bits) {
    TextureScope object(ctx, "glCompressedTextureImage2DEXT", target, texture);
    if (object) CompressedTexImage2D(ctx, target, level, internalformat, width, height, border, imageSize, bits);
}

void CompressedTextureImage1DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                 GLint border, GLsizei imageSize, const void* bits) {
    TextureScope object(ctx, "glCompressedTextureImage1DEXT", target, texture);
    if (object) CompressedTexImage1D(ctx, target, level, internalformat, width, border, imageSize, bits);
}

void CompressedTextureSubImage3DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                                    GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLsizei imageSize,
                                    const void* bits) {
    TextureScope object(ctx, "glCompressedTextureSubImage3DEXT", target, texture);
    if (object) CompressedTexSubImage3D(ctx, target, level, xoffset, yoffset, zoffset, width, height, depth, format, imageSize,
                                        bits);
}

void CompressedTextureSubImage2DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                                    GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void* bits) {
    TextureScope object(ctx, "glCompressedTextureSubImage2DEXT", target, texture);
    if (object) CompressedTexSubImage2D(ctx, target, level, xoffset, yoffset, width, height, format, imageSize, bits);
}

void CompressedTextureSubImage1DEXT(Context& ctx, GLuint texture, GLenum target, GLint level, GLint xoffset, GLsizei width,
                                    GLenum format, GLsizei imageSize, const void* bits) {
    TextureScope object(ctx, "glCompressedTextureSubImage1DEXT", target, texture);
    if (object) CompressedTexSubImage1D(ctx, target, level, xoffset, width, format, imageSize, bits);
}

void GetCompressedTextureImageEXT(Context& ctx, GLuint texture, GLenum target, GLint lod, void* img) {
    TextureScope object(ctx, "glGetCompressedTextureImageEXT", target, texture);
    if (object) GetCompressedTexImage(ctx, target, lod, img);
}

void TextureBufferEXT(Context& ctx, GLuint texture, GLenum target, GLenum internalformat, GLuint buffer) {
    TextureScope object(ctx, "glTextureBufferEXT", target, texture);
    if (object) TexBuffer(ctx, target, internalformat, buffer);
}

void TextureParameterIivEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, const GLint* params) {
    TextureScope object(ctx, "glTextureParameterIivEXT", target, texture);
    if (object) TexParameterIiv(ctx, target, pname, params);
}

void TextureParameterIuivEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, const GLuint* params) {
    TextureScope object(ctx, "glTextureParameterIuivEXT", target, texture);
    if (object) TexParameterIuiv(ctx, target, pname, params);
}

void GetTextureParameterIivEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, GLint* params) {
    TextureScope object(ctx, "glGetTextureParameterIivEXT", target, texture);
    if (object) GetTexParameterIiv(ctx, target, pname, params);
}

void GetTextureParameterIuivEXT(Context& ctx, GLuint texture, GLenum target, GLenum pname, GLuint* params) {
    TextureScope object(ctx, "glGetTextureParameterIuivEXT", target, texture);
    if (object) GetTexParameterIuiv(ctx, target, pname, params);
}

void GenerateTextureMipmapEXT(Context& ctx, GLuint texture, GLenum target) {
    TextureScope object(ctx, "glGenerateTextureMipmapEXT", target, texture);
    if (object) GenerateMipmap(ctx, target);
}

void TextureBufferRangeEXT(Context& ctx, GLuint texture, GLenum target, GLenum internalformat, GLuint buffer, GLintptr offset,
                           GLsizeiptr size) {
    TextureScope object(ctx, "glTextureBufferRangeEXT", target, texture);
    if (object) TexBufferRange(ctx, target, internalformat, buffer, offset, size);
}

void TextureStorage1DEXT(Context& ctx, GLuint texture, GLenum target, GLsizei levels, GLenum internalformat, GLsizei width) {
    TextureScope object(ctx, "glTextureStorage1DEXT", target, texture);
    if (object) TexStorage1D(ctx, target, levels, internalformat, width);
}

void TextureStorage2DEXT(Context& ctx, GLuint texture, GLenum target, GLsizei levels, GLenum internalformat, GLsizei width,
                         GLsizei height) {
    TextureScope object(ctx, "glTextureStorage2DEXT", target, texture);
    if (object) TexStorage2D(ctx, target, levels, internalformat, width, height);
}

void TextureStorage3DEXT(Context& ctx, GLuint texture, GLenum target, GLsizei levels, GLenum internalformat, GLsizei width,
                         GLsizei height, GLsizei depth) {
    TextureScope object(ctx, "glTextureStorage3DEXT", target, texture);
    if (object) TexStorage3D(ctx, target, levels, internalformat, width, height, depth);
}

void TextureStorage2DMultisampleEXT(Context& ctx, GLuint texture, GLenum target, GLsizei samples, GLenum internalformat,
                                    GLsizei width, GLsizei height, GLboolean fixedsamplelocations) {
    TextureScope object(ctx, "glTextureStorage2DMultisampleEXT", target, texture);
    if (object) TexStorage2DMultisample(ctx, target, samples, internalformat, width, height, fixedsamplelocations);
}

void TextureStorage3DMultisampleEXT(Context& ctx, GLuint texture, GLenum target, GLsizei samples, GLenum internalformat,
                                    GLsizei width, GLsizei height, GLsizei depth, GLboolean fixedsamplelocations) {
    TextureScope object(ctx, "glTextureStorage3DMultisampleEXT", target, texture);
    if (object) TexStorage3DMultisample(ctx, target, samples, internalformat, width, height, depth, fixedsamplelocations);
}

// ------------------------------------------------------------ texture units

void BindMultiTextureEXT(Context& ctx, GLenum texunit, GLenum target, GLuint texture) {
    UnitScope unit(ctx, "glBindMultiTextureEXT", texunit);
    if (unit) BindTexture(ctx, target, texture);
}

void MultiTexEnvfEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLfloat param) {
    UnitScope unit(ctx, "glMultiTexEnvfEXT", texunit);
    if (unit) TexEnvf(ctx, target, pname, param);
}

void MultiTexEnvfvEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, const GLfloat* params) {
    UnitScope unit(ctx, "glMultiTexEnvfvEXT", texunit);
    if (unit) TexEnvfv(ctx, target, pname, params);
}

void MultiTexEnviEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLint param) {
    UnitScope unit(ctx, "glMultiTexEnviEXT", texunit);
    if (unit) TexEnvi(ctx, target, pname, param);
}

void MultiTexEnvivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, const GLint* params) {
    UnitScope unit(ctx, "glMultiTexEnvivEXT", texunit);
    if (unit) TexEnviv(ctx, target, pname, params);
}

void MultiTexGendEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, GLdouble param) {
    UnitScope unit(ctx, "glMultiTexGendEXT", texunit);
    if (unit) TexGend(ctx, coord, pname, param);
}

void MultiTexGendvEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, const GLdouble* params) {
    UnitScope unit(ctx, "glMultiTexGendvEXT", texunit);
    if (unit) TexGendv(ctx, coord, pname, params);
}

void MultiTexGenfEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, GLfloat param) {
    UnitScope unit(ctx, "glMultiTexGenfEXT", texunit);
    if (unit) TexGenf(ctx, coord, pname, param);
}

void MultiTexGenfvEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, const GLfloat* params) {
    UnitScope unit(ctx, "glMultiTexGenfvEXT", texunit);
    if (unit) TexGenfv(ctx, coord, pname, params);
}

void MultiTexGeniEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, GLint param) {
    UnitScope unit(ctx, "glMultiTexGeniEXT", texunit);
    if (unit) TexGeni(ctx, coord, pname, param);
}

void MultiTexGenivEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, const GLint* params) {
    UnitScope unit(ctx, "glMultiTexGenivEXT", texunit);
    if (unit) TexGeniv(ctx, coord, pname, params);
}

void GetMultiTexEnvfvEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLfloat* params) {
    UnitScope unit(ctx, "glGetMultiTexEnvfvEXT", texunit);
    if (unit) GetTexEnvfv(ctx, target, pname, params);
}

void GetMultiTexEnvivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLint* params) {
    UnitScope unit(ctx, "glGetMultiTexEnvivEXT", texunit);
    if (unit) GetTexEnviv(ctx, target, pname, params);
}

void GetMultiTexGendvEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, GLdouble* params) {
    UnitScope unit(ctx, "glGetMultiTexGendvEXT", texunit);
    if (unit) GetTexGendv(ctx, coord, pname, params);
}

void GetMultiTexGenfvEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, GLfloat* params) {
    UnitScope unit(ctx, "glGetMultiTexGenfvEXT", texunit);
    if (unit) GetTexGenfv(ctx, coord, pname, params);
}

void GetMultiTexGenivEXT(Context& ctx, GLenum texunit, GLenum coord, GLenum pname, GLint* params) {
    UnitScope unit(ctx, "glGetMultiTexGenivEXT", texunit);
    if (unit) GetTexGeniv(ctx, coord, pname, params);
}

void MultiTexParameteriEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLint param) {
    UnitScope unit(ctx, "glMultiTexParameteriEXT", texunit);
    if (unit) TexParameteri(ctx, target, pname, param);
}

void MultiTexParameterivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, const GLint* params) {
    UnitScope unit(ctx, "glMultiTexParameterivEXT", texunit);
    if (unit) TexParameteriv(ctx, target, pname, params);
}

void MultiTexParameterfEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLfloat param) {
    UnitScope unit(ctx, "glMultiTexParameterfEXT", texunit);
    if (unit) TexParameterf(ctx, target, pname, param);
}

void MultiTexParameterfvEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, const GLfloat* params) {
    UnitScope unit(ctx, "glMultiTexParameterfvEXT", texunit);
    if (unit) TexParameterfv(ctx, target, pname, params);
}

void MultiTexImage1DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint internalformat, GLsizei width,
                        GLint border, GLenum format, GLenum type, const void* pixels) {
    UnitScope unit(ctx, "glMultiTexImage1DEXT", texunit);
    if (unit) TexImage1D(ctx, target, level, internalformat, width, border, format, type, pixels);
}

void MultiTexImage2DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint internalformat, GLsizei width,
                        GLsizei height, GLint border, GLenum format, GLenum type, const void* pixels) {
    UnitScope unit(ctx, "glMultiTexImage2DEXT", texunit);
    if (unit) TexImage2D(ctx, target, level, internalformat, width, height, border, format, type, pixels);
}

void MultiTexSubImage1DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLsizei width, GLenum format,
                           GLenum type, const void* pixels) {
    UnitScope unit(ctx, "glMultiTexSubImage1DEXT", texunit);
    if (unit) TexSubImage1D(ctx, target, level, xoffset, width, format, type, pixels);
}

void MultiTexSubImage2DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width,
                           GLsizei height, GLenum format, GLenum type, const void* pixels) {
    UnitScope unit(ctx, "glMultiTexSubImage2DEXT", texunit);
    if (unit) TexSubImage2D(ctx, target, level, xoffset, yoffset, width, height, format, type, pixels);
}

void CopyMultiTexImage1DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum internalformat, GLint x, GLint y,
                            GLsizei width, GLint border) {
    UnitScope unit(ctx, "glCopyMultiTexImage1DEXT", texunit);
    if (unit) CopyTexImage1D(ctx, target, level, internalformat, x, y, width, border);
}

void CopyMultiTexImage2DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum internalformat, GLint x, GLint y,
                            GLsizei width, GLsizei height, GLint border) {
    UnitScope unit(ctx, "glCopyMultiTexImage2DEXT", texunit);
    if (unit) CopyTexImage2D(ctx, target, level, internalformat, x, y, width, height, border);
}

void CopyMultiTexSubImage1DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint x, GLint y,
                               GLsizei width) {
    UnitScope unit(ctx, "glCopyMultiTexSubImage1DEXT", texunit);
    if (unit) CopyTexSubImage1D(ctx, target, level, xoffset, x, y, width);
}

void CopyMultiTexSubImage2DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint x,
                               GLint y, GLsizei width, GLsizei height) {
    UnitScope unit(ctx, "glCopyMultiTexSubImage2DEXT", texunit);
    if (unit) CopyTexSubImage2D(ctx, target, level, xoffset, yoffset, x, y, width, height);
}

void GetMultiTexImageEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum format, GLenum type, void* pixels) {
    UnitScope unit(ctx, "glGetMultiTexImageEXT", texunit);
    if (unit) GetTexImage(ctx, target, level, format, type, pixels);
}

void GetMultiTexParameterfvEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLfloat* params) {
    UnitScope unit(ctx, "glGetMultiTexParameterfvEXT", texunit);
    if (unit) GetTexParameterfv(ctx, target, pname, params);
}

void GetMultiTexParameterivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLint* params) {
    UnitScope unit(ctx, "glGetMultiTexParameterivEXT", texunit);
    if (unit) GetTexParameteriv(ctx, target, pname, params);
}

void GetMultiTexLevelParameterfvEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum pname, GLfloat* params) {
    UnitScope unit(ctx, "glGetMultiTexLevelParameterfvEXT", texunit);
    if (unit) GetTexLevelParameterfv(ctx, target, level, pname, params);
}

void GetMultiTexLevelParameterivEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum pname, GLint* params) {
    UnitScope unit(ctx, "glGetMultiTexLevelParameterivEXT", texunit);
    if (unit) GetTexLevelParameteriv(ctx, target, level, pname, params);
}

void MultiTexImage3DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint internalformat, GLsizei width,
                        GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void* pixels) {
    UnitScope unit(ctx, "glMultiTexImage3DEXT", texunit);
    if (unit) TexImage3D(ctx, target, level, internalformat, width, height, depth, border, format, type, pixels);
}

void MultiTexSubImage3DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset,
                           GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void* pixels) {
    UnitScope unit(ctx, "glMultiTexSubImage3DEXT", texunit);
    if (unit) TexSubImage3D(ctx, target, level, xoffset, yoffset, zoffset, width, height, depth, format, type, pixels);
}

void CopyMultiTexSubImage3DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                               GLint zoffset, GLint x, GLint y, GLsizei width, GLsizei height) {
    UnitScope unit(ctx, "glCopyMultiTexSubImage3DEXT", texunit);
    if (unit) CopyTexSubImage3D(ctx, target, level, xoffset, yoffset, zoffset, x, y, width, height);
}

void CompressedMultiTexImage3DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                  GLsizei height, GLsizei depth, GLint border, GLsizei imageSize, const void* bits) {
    UnitScope unit(ctx, "glCompressedMultiTexImage3DEXT", texunit);
    if (unit) CompressedTexImage3D(ctx, target, level, internalformat, width, height, depth, border, imageSize, bits);
}

void CompressedMultiTexImage2DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                  GLsizei height, GLint border, GLsizei imageSize, const void* bits) {
    UnitScope unit(ctx, "glCompressedMultiTexImage2DEXT", texunit);
    if (unit) CompressedTexImage2D(ctx, target, level, internalformat, width, height, border, imageSize, bits);
}

void CompressedMultiTexImage1DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLenum internalformat, GLsizei width,
                                  GLint border, GLsizei imageSize, const void* bits) {
    UnitScope unit(ctx, "glCompressedMultiTexImage1DEXT", texunit);
    if (unit) CompressedTexImage1D(ctx, target, level, internalformat, width, border, imageSize, bits);
}

void CompressedMultiTexSubImage3DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                                     GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format,
                                     GLsizei imageSize, const void* bits) {
    UnitScope unit(ctx, "glCompressedMultiTexSubImage3DEXT", texunit);
    if (unit) CompressedTexSubImage3D(ctx, target, level, xoffset, yoffset, zoffset, width, height, depth, format, imageSize,
                                      bits);
}

void CompressedMultiTexSubImage2DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLint yoffset,
                                     GLsizei width, GLsizei height, GLenum format, GLsizei imageSize, const void* bits) {
    UnitScope unit(ctx, "glCompressedMultiTexSubImage2DEXT", texunit);
    if (unit) CompressedTexSubImage2D(ctx, target, level, xoffset, yoffset, width, height, format, imageSize, bits);
}

void CompressedMultiTexSubImage1DEXT(Context& ctx, GLenum texunit, GLenum target, GLint level, GLint xoffset, GLsizei width,
                                     GLenum format, GLsizei imageSize, const void* bits) {
    UnitScope unit(ctx, "glCompressedMultiTexSubImage1DEXT", texunit);
    if (unit) CompressedTexSubImage1D(ctx, target, level, xoffset, width, format, imageSize, bits);
}

void GetCompressedMultiTexImageEXT(Context& ctx, GLenum texunit, GLenum target, GLint lod, void* img) {
    UnitScope unit(ctx, "glGetCompressedMultiTexImageEXT", texunit);
    if (unit) GetCompressedTexImage(ctx, target, lod, img);
}

void MultiTexBufferEXT(Context& ctx, GLenum texunit, GLenum target, GLenum internalformat, GLuint buffer) {
    UnitScope unit(ctx, "glMultiTexBufferEXT", texunit);
    if (unit) TexBuffer(ctx, target, internalformat, buffer);
}

void MultiTexParameterIivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, const GLint* params) {
    UnitScope unit(ctx, "glMultiTexParameterIivEXT", texunit);
    if (unit) TexParameterIiv(ctx, target, pname, params);
}

void MultiTexParameterIuivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, const GLuint* params) {
    UnitScope unit(ctx, "glMultiTexParameterIuivEXT", texunit);
    if (unit) TexParameterIuiv(ctx, target, pname, params);
}

void GetMultiTexParameterIivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLint* params) {
    UnitScope unit(ctx, "glGetMultiTexParameterIivEXT", texunit);
    if (unit) GetTexParameterIiv(ctx, target, pname, params);
}

void GetMultiTexParameterIuivEXT(Context& ctx, GLenum texunit, GLenum target, GLenum pname, GLuint* params) {
    UnitScope unit(ctx, "glGetMultiTexParameterIuivEXT", texunit);
    if (unit) GetTexParameterIuiv(ctx, target, pname, params);
}

void GenerateMultiTexMipmapEXT(Context& ctx, GLenum texunit, GLenum target) {
    UnitScope unit(ctx, "glGenerateMultiTexMipmapEXT", texunit);
    if (unit) GenerateMipmap(ctx, target);
}

// ------------------------------------------------------------ buffers

void NamedBufferDataEXT(Context& ctx, GLuint buffer, GLsizeiptr size, const void* data, GLenum usage) {
    BufferScope object(ctx, "glNamedBufferDataEXT", buffer);
    if (object) BufferData(ctx, GL_COPY_WRITE_BUFFER, size, data, usage);
}

void NamedBufferSubDataEXT(Context& ctx, GLuint buffer, GLintptr offset, GLsizeiptr size, const void* data) {
    BufferScope object(ctx, "glNamedBufferSubDataEXT", buffer);
    if (object) BufferSubData(ctx, GL_COPY_WRITE_BUFFER, offset, size, data);
}

void* MapNamedBufferEXT(Context& ctx, GLuint buffer, GLenum access) {
    BufferScope object(ctx, "glMapNamedBufferEXT", buffer);
    if (!object) return nullptr;
    return MapBuffer(ctx, GL_COPY_WRITE_BUFFER, access);
}

GLboolean UnmapNamedBufferEXT(Context& ctx, GLuint buffer) {
    BufferScope object(ctx, "glUnmapNamedBufferEXT", buffer);
    if (!object) return GL_FALSE;
    return UnmapBuffer(ctx, GL_COPY_WRITE_BUFFER);
}

void GetNamedBufferParameterivEXT(Context& ctx, GLuint buffer, GLenum pname, GLint* params) {
    BufferScope object(ctx, "glGetNamedBufferParameterivEXT", buffer);
    if (object) GetBufferParameteriv(ctx, GL_COPY_WRITE_BUFFER, pname, params);
}

void GetNamedBufferPointervEXT(Context& ctx, GLuint buffer, GLenum pname, void** params) {
    BufferScope object(ctx, "glGetNamedBufferPointervEXT", buffer);
    if (object) GetBufferPointerv(ctx, GL_COPY_WRITE_BUFFER, pname, params);
}

void GetNamedBufferSubDataEXT(Context& ctx, GLuint buffer, GLintptr offset, GLsizeiptr size, void* data) {
    BufferScope object(ctx, "glGetNamedBufferSubDataEXT", buffer);
    if (object) GetBufferSubData(ctx, GL_COPY_WRITE_BUFFER, offset, size, data);
}

void* MapNamedBufferRangeEXT(Context& ctx, GLuint buffer, GLintptr offset, GLsizeiptr length, GLbitfield access) {
    BufferScope object(ctx, "glMapNamedBufferRangeEXT", buffer);
    if (!object) return nullptr;
    return MapBufferRange(ctx, GL_COPY_WRITE_BUFFER, offset, length, access);
}

void FlushMappedNamedBufferRangeEXT(Context& ctx, GLuint buffer, GLintptr offset, GLsizeiptr length) {
    BufferScope object(ctx, "glFlushMappedNamedBufferRangeEXT", buffer);
    if (object) FlushMappedBufferRange(ctx, GL_COPY_WRITE_BUFFER, offset, length);
}

void NamedBufferStorageEXT(Context& ctx, GLuint buffer, GLsizeiptr size, const void* data, GLbitfield flags) {
    BufferScope object(ctx, "glNamedBufferStorageEXT", buffer);
    if (object) BufferStorage(ctx, GL_COPY_WRITE_BUFFER, size, data, flags);
}

void ClearNamedBufferDataEXT(Context& ctx, GLuint buffer, GLenum internalformat, GLenum format, GLenum type, const void* data) {
    BufferScope object(ctx, "glClearNamedBufferDataEXT", buffer);
    if (object) ClearBufferData(ctx, GL_COPY_WRITE_BUFFER, internalformat, format, type, data);
}

void ClearNamedBufferSubDataEXT(Context& ctx, GLuint buffer, GLenum internalformat, GLsizeiptr offset, GLsizeiptr size,
                                GLenum format, GLenum type, const void* data) {
    BufferScope object(ctx, "glClearNamedBufferSubDataEXT", buffer);
    if (object) ClearBufferSubData(ctx, GL_COPY_WRITE_BUFFER, internalformat, offset, size, format, type, data);
}

void NamedCopyBufferSubDataEXT(Context& ctx, GLuint readBuffer, GLuint writeBuffer, GLintptr readOffset, GLintptr writeOffset,
                               GLsizeiptr size) {
    BufferScope write(ctx, "glNamedCopyBufferSubDataEXT", writeBuffer);
    if (!write) return;
    if (!readBuffer) return ctx.setError(GL_INVALID_OPERATION);
    bool ok;
    RefPtr<Buffer> read = bufferForBind(ctx, readBuffer, ok);
    if (!ok) return;
    BindingSwap<RefPtr<Buffer>> bound(ctx.state.copyReadBuffer, read);
    CopyBufferSubData(ctx, GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, readOffset, writeOffset, size);
}

// ------------------------------------------------------------ renderbuffers and framebuffers

void NamedRenderbufferStorageEXT(Context& ctx, GLuint renderbuffer, GLenum internalformat, GLsizei width, GLsizei height) {
    RenderbufferScope object(ctx, "glNamedRenderbufferStorageEXT", renderbuffer);
    if (object) RenderbufferStorage(ctx, GL_RENDERBUFFER, internalformat, width, height);
}

void GetNamedRenderbufferParameterivEXT(Context& ctx, GLuint renderbuffer, GLenum pname, GLint* params) {
    RenderbufferScope object(ctx, "glGetNamedRenderbufferParameterivEXT", renderbuffer);
    if (object) GetRenderbufferParameteriv(ctx, GL_RENDERBUFFER, pname, params);
}

void NamedRenderbufferStorageMultisampleEXT(Context& ctx, GLuint renderbuffer, GLsizei samples, GLenum internalformat,
                                            GLsizei width, GLsizei height) {
    RenderbufferScope object(ctx, "glNamedRenderbufferStorageMultisampleEXT", renderbuffer);
    if (object) RenderbufferStorageMultisample(ctx, GL_RENDERBUFFER, samples, internalformat, width, height);
}

void NamedFramebufferTexture1DEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLenum textarget, GLuint texture,
                                  GLint level) {
    FramebufferScope object(ctx, "glNamedFramebufferTexture1DEXT", framebuffer);
    if (object) FramebufferTexture1D(ctx, GL_DRAW_FRAMEBUFFER, attachment, textarget, texture, level);
}

void NamedFramebufferTexture2DEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLenum textarget, GLuint texture,
                                  GLint level) {
    FramebufferScope object(ctx, "glNamedFramebufferTexture2DEXT", framebuffer);
    if (object) FramebufferTexture2D(ctx, GL_DRAW_FRAMEBUFFER, attachment, textarget, texture, level);
}

void NamedFramebufferTexture3DEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLenum textarget, GLuint texture,
                                  GLint level, GLint zoffset) {
    FramebufferScope object(ctx, "glNamedFramebufferTexture3DEXT", framebuffer);
    if (object) FramebufferTexture3D(ctx, GL_DRAW_FRAMEBUFFER, attachment, textarget, texture, level, zoffset);
}

void NamedFramebufferRenderbufferEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLenum renderbuffertarget,
                                     GLuint renderbuffer) {
    FramebufferScope object(ctx, "glNamedFramebufferRenderbufferEXT", framebuffer);
    if (object) FramebufferRenderbuffer(ctx, GL_DRAW_FRAMEBUFFER, attachment, renderbuffertarget, renderbuffer);
}

void GetNamedFramebufferAttachmentParameterivEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLenum pname,
                                                 GLint* params) {
    FramebufferScope object(ctx, "glGetNamedFramebufferAttachmentParameterivEXT", framebuffer);
    if (object) GetFramebufferAttachmentParameteriv(ctx, GL_DRAW_FRAMEBUFFER, attachment, pname, params);
}

void NamedFramebufferTextureEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLuint texture, GLint level) {
    FramebufferScope object(ctx, "glNamedFramebufferTextureEXT", framebuffer);
    if (object) FramebufferTexture(ctx, GL_DRAW_FRAMEBUFFER, attachment, texture, level);
}

void NamedFramebufferTextureLayerEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLuint texture, GLint level,
                                     GLint layer) {
    FramebufferScope object(ctx, "glNamedFramebufferTextureLayerEXT", framebuffer);
    if (object) FramebufferTextureLayer(ctx, GL_DRAW_FRAMEBUFFER, attachment, texture, level, layer);
}

void NamedFramebufferParameteriEXT(Context& ctx, GLuint framebuffer, GLenum pname, GLint param) {
    FramebufferScope object(ctx, "glNamedFramebufferParameteriEXT", framebuffer);
    if (object) FramebufferParameteri(ctx, GL_DRAW_FRAMEBUFFER, pname, param);
}

void GetNamedFramebufferParameterivEXT(Context& ctx, GLuint framebuffer, GLenum pname, GLint* params) {
    FramebufferScope object(ctx, "glGetNamedFramebufferParameterivEXT", framebuffer);
    if (object) GetFramebufferParameteriv(ctx, GL_DRAW_FRAMEBUFFER, pname, params);
}

void NamedFramebufferTextureFaceEXT(Context& ctx, GLuint framebuffer, GLenum attachment, GLuint texture, GLint level,
                                    GLenum face) {
    FramebufferScope object(ctx, "glNamedFramebufferTextureFaceEXT", framebuffer);
    if (!object) return;
    if (face < GL_TEXTURE_CUBE_MAP_POSITIVE_X || face > GL_TEXTURE_CUBE_MAP_NEGATIVE_Z) return ctx.setError(GL_INVALID_ENUM);
    FramebufferTexture2D(ctx, GL_DRAW_FRAMEBUFFER, attachment, face, texture, level);
}

GLenum CheckNamedFramebufferStatusEXT(Context& ctx, GLuint framebuffer, GLenum target) {
    FramebufferScope object(ctx, "glCheckNamedFramebufferStatusEXT", framebuffer);
    return object ? CheckFramebufferStatus(ctx, target) : 0;
}

void FramebufferDrawBufferEXT(Context& ctx, GLuint framebuffer, GLenum mode) {
    FramebufferScope object(ctx, "glFramebufferDrawBufferEXT", framebuffer);
    if (object) DrawBuffer(ctx, mode);
}

void FramebufferDrawBuffersEXT(Context& ctx, GLuint framebuffer, GLsizei n, const GLenum* bufs) {
    FramebufferScope object(ctx, "glFramebufferDrawBuffersEXT", framebuffer);
    if (object) DrawBuffers(ctx, n, bufs);
}

void FramebufferReadBufferEXT(Context& ctx, GLuint framebuffer, GLenum mode) {
    FramebufferScope object(ctx, "glFramebufferReadBufferEXT", framebuffer);
    if (object) ReadBuffer(ctx, mode);
}

void GetFramebufferParameterivEXT(Context& ctx, GLuint framebuffer, GLenum pname, GLint* params) {
    FramebufferScope object(ctx, "glGetFramebufferParameterivEXT", framebuffer);
    if (!object) return;
    if (pname != GL_DRAW_BUFFER && pname != GL_READ_BUFFER && (pname < GL_DRAW_BUFFER0 || pname > GL_DRAW_BUFFER15))
        return ctx.setError(GL_INVALID_ENUM);
    GetIntegerv(ctx, pname, params);
}

// ------------------------------------------------------------ vertex arrays

void VertexArrayVertexOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLint size, GLenum type, GLsizei stride,
                                GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayVertexOffsetEXT", vaobj, buffer, offset);
    if (arrays) VertexPointer(ctx, size, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayColorOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLint size, GLenum type, GLsizei stride,
                               GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayColorOffsetEXT", vaobj, buffer, offset);
    if (arrays) ColorPointer(ctx, size, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayEdgeFlagOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayEdgeFlagOffsetEXT", vaobj, buffer, offset);
    if (arrays) EdgeFlagPointer(ctx, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayIndexOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLenum type, GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayIndexOffsetEXT", vaobj, buffer, offset);
    if (arrays) IndexPointer(ctx, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayNormalOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLenum type, GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayNormalOffsetEXT", vaobj, buffer, offset);
    if (arrays) NormalPointer(ctx, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayTexCoordOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLint size, GLenum type, GLsizei stride,
                                  GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayTexCoordOffsetEXT", vaobj, buffer, offset);
    if (arrays) TexCoordPointer(ctx, size, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayFogCoordOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLenum type, GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayFogCoordOffsetEXT", vaobj, buffer, offset);
    if (arrays) FogCoordPointer(ctx, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArraySecondaryColorOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLint size, GLenum type, GLsizei stride,
                                        GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArraySecondaryColorOffsetEXT", vaobj, buffer, offset);
    if (arrays) SecondaryColorPointer(ctx, size, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayVertexAttribOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLuint index, GLint size, GLenum type,
                                      GLboolean normalized, GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayVertexAttribOffsetEXT", vaobj, buffer, offset);
    if (arrays) VertexAttribPointer(ctx, index, size, type, normalized, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayVertexAttribIOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLuint index, GLint size, GLenum type,
                                       GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayVertexAttribIOffsetEXT", vaobj, buffer, offset);
    if (arrays) VertexAttribIPointer(ctx, index, size, type, stride, reinterpret_cast<const void*>(offset));
}

void EnableVertexArrayAttribEXT(Context& ctx, GLuint vaobj, GLuint index) {
    VertexArrayScope arrays(ctx, "glEnableVertexArrayAttribEXT", vaobj);
    if (arrays) EnableVertexAttribArray(ctx, index);
}

void DisableVertexArrayAttribEXT(Context& ctx, GLuint vaobj, GLuint index) {
    VertexArrayScope arrays(ctx, "glDisableVertexArrayAttribEXT", vaobj);
    if (arrays) DisableVertexAttribArray(ctx, index);
}

void VertexArrayBindVertexBufferEXT(Context& ctx, GLuint vaobj, GLuint bindingindex, GLuint buffer, GLintptr offset,
                                    GLsizei stride) {
    VertexArrayScope arrays(ctx, "glVertexArrayBindVertexBufferEXT", vaobj);
    if (arrays) BindVertexBuffer(ctx, bindingindex, buffer, offset, stride);
}

void VertexArrayVertexAttribFormatEXT(Context& ctx, GLuint vaobj, GLuint attribindex, GLint size, GLenum type,
                                      GLboolean normalized, GLuint relativeoffset) {
    VertexArrayScope arrays(ctx, "glVertexArrayVertexAttribFormatEXT", vaobj);
    if (arrays) VertexAttribFormat(ctx, attribindex, size, type, normalized, relativeoffset);
}

void VertexArrayVertexAttribIFormatEXT(Context& ctx, GLuint vaobj, GLuint attribindex, GLint size, GLenum type,
                                       GLuint relativeoffset) {
    VertexArrayScope arrays(ctx, "glVertexArrayVertexAttribIFormatEXT", vaobj);
    if (arrays) VertexAttribIFormat(ctx, attribindex, size, type, relativeoffset);
}

void VertexArrayVertexAttribLFormatEXT(Context& ctx, GLuint vaobj, GLuint attribindex, GLint size, GLenum type,
                                       GLuint relativeoffset) {
    VertexArrayScope arrays(ctx, "glVertexArrayVertexAttribLFormatEXT", vaobj);
    if (arrays) VertexAttribLFormat(ctx, attribindex, size, type, relativeoffset);
}

void VertexArrayVertexAttribBindingEXT(Context& ctx, GLuint vaobj, GLuint attribindex, GLuint bindingindex) {
    VertexArrayScope arrays(ctx, "glVertexArrayVertexAttribBindingEXT", vaobj);
    if (arrays) VertexAttribBinding(ctx, attribindex, bindingindex);
}

void VertexArrayVertexBindingDivisorEXT(Context& ctx, GLuint vaobj, GLuint bindingindex, GLuint divisor) {
    VertexArrayScope arrays(ctx, "glVertexArrayVertexBindingDivisorEXT", vaobj);
    if (arrays) VertexBindingDivisor(ctx, bindingindex, divisor);
}

void VertexArrayVertexAttribLOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLuint index, GLint size, GLenum type,
                                       GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayVertexAttribLOffsetEXT", vaobj, buffer, offset);
    if (arrays) VertexAttribLPointer(ctx, index, size, type, stride, reinterpret_cast<const void*>(offset));
}

void VertexArrayVertexAttribDivisorEXT(Context& ctx, GLuint vaobj, GLuint index, GLuint divisor) {
    VertexArrayScope arrays(ctx, "glVertexArrayVertexAttribDivisorEXT", vaobj);
    if (arrays) VertexAttribDivisor(ctx, index, divisor);
}

void VertexArrayMultiTexCoordOffsetEXT(Context& ctx, GLuint vaobj, GLuint buffer, GLenum texunit, GLint size, GLenum type,
                                       GLsizei stride, GLintptr offset) {
    OffsetScope arrays(ctx, "glVertexArrayMultiTexCoordOffsetEXT", vaobj, buffer, offset);
    if (arrays) MultiTexCoordPointerEXT(ctx, texunit, size, type, stride, reinterpret_cast<const void*>(offset));
}

namespace {

// GL_TEXTUREi is texture coordinate set i's array.
void enableArray(Context& ctx, const char* command, GLuint vaobj, GLenum array, bool enable) {
    VertexArrayScope arrays(ctx, command, vaobj);
    if (!arrays) return;
    const bool unit = array >= GL_TEXTURE0 && array < GL_TEXTURE0 + FixedState::kTextureUnits;
    BindingSwap<GLuint> client(ctx.state.fixed.clientActiveTexture,
                               unit ? array - GL_TEXTURE0 : ctx.state.fixed.clientActiveTexture);
    if (unit) array = GL_TEXTURE_COORD_ARRAY;
    if (enable) EnableClientState(ctx, array);
    else DisableClientState(ctx, array);
}

// State of the conventional arrays glGetVertexArrayIntegervEXT returns.
bool conventionalArrayState(GLenum pname) {
    switch (pname) {
    case GL_VERTEX_ARRAY: case GL_VERTEX_ARRAY_SIZE: case GL_VERTEX_ARRAY_TYPE: case GL_VERTEX_ARRAY_STRIDE:
    case GL_VERTEX_ARRAY_BUFFER_BINDING:
    case GL_NORMAL_ARRAY: case GL_NORMAL_ARRAY_TYPE: case GL_NORMAL_ARRAY_STRIDE: case GL_NORMAL_ARRAY_BUFFER_BINDING:
    case GL_COLOR_ARRAY: case GL_COLOR_ARRAY_SIZE: case GL_COLOR_ARRAY_TYPE: case GL_COLOR_ARRAY_STRIDE:
    case GL_COLOR_ARRAY_BUFFER_BINDING:
    case GL_SECONDARY_COLOR_ARRAY: case GL_SECONDARY_COLOR_ARRAY_SIZE: case GL_SECONDARY_COLOR_ARRAY_TYPE:
    case GL_SECONDARY_COLOR_ARRAY_STRIDE: case GL_SECONDARY_COLOR_ARRAY_BUFFER_BINDING:
    case GL_FOG_COORD_ARRAY: case GL_FOG_COORD_ARRAY_TYPE: case GL_FOG_COORD_ARRAY_STRIDE:
    case GL_FOG_COORD_ARRAY_BUFFER_BINDING:
    case GL_INDEX_ARRAY: case GL_INDEX_ARRAY_TYPE: case GL_INDEX_ARRAY_STRIDE: case GL_INDEX_ARRAY_BUFFER_BINDING:
    case GL_EDGE_FLAG_ARRAY: case GL_EDGE_FLAG_ARRAY_STRIDE: case GL_EDGE_FLAG_ARRAY_BUFFER_BINDING:
    case GL_TEXTURE_COORD_ARRAY: case GL_TEXTURE_COORD_ARRAY_SIZE: case GL_TEXTURE_COORD_ARRAY_TYPE:
    case GL_TEXTURE_COORD_ARRAY_STRIDE: case GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING:
    case GL_CLIENT_ACTIVE_TEXTURE: case GL_ARRAY_BUFFER_BINDING: case GL_ELEMENT_ARRAY_BUFFER_BINDING:
        return true;
    default: return false;
    }
}

bool conventionalArrayPointer(GLenum pname) {
    switch (pname) {
    case GL_VERTEX_ARRAY_POINTER: case GL_NORMAL_ARRAY_POINTER: case GL_COLOR_ARRAY_POINTER:
    case GL_SECONDARY_COLOR_ARRAY_POINTER: case GL_FOG_COORD_ARRAY_POINTER: case GL_INDEX_ARRAY_POINTER:
    case GL_EDGE_FLAG_ARRAY_POINTER: case GL_TEXTURE_COORD_ARRAY_POINTER:
        return true;
    default: return false;
    }
}

void conventionalArrayInteger(Context& ctx, GLenum pname, GLint* param) {
    bool enabled = false;
    void* pointer = nullptr;
    if (conventionalArrayPointer(pname) && getConventionalPointer(ctx, pname, &pointer))
        *param = static_cast<GLint>(reinterpret_cast<GLintptr>(pointer));
    else if (!conventionalArrayState(pname)) ctx.setError(GL_INVALID_ENUM);
    else if (getClientCapability(ctx, pname, enabled)) *param = enabled;
    else GetIntegerv(ctx, pname, param);
}

}  // namespace

void EnableVertexArrayEXT(Context& ctx, GLuint vaobj, GLenum array) {
    enableArray(ctx, "glEnableVertexArrayEXT", vaobj, array, true);
}

void DisableVertexArrayEXT(Context& ctx, GLuint vaobj, GLenum array) {
    enableArray(ctx, "glDisableVertexArrayEXT", vaobj, array, false);
}

void GetVertexArrayIntegervEXT(Context& ctx, GLuint vaobj, GLenum pname, GLint* param) {
    VertexArrayScope arrays(ctx, "glGetVertexArrayIntegervEXT", vaobj);
    if (arrays && param) conventionalArrayInteger(ctx, pname, param);
}

void GetVertexArrayPointervEXT(Context& ctx, GLuint vaobj, GLenum pname, void** param) {
    VertexArrayScope arrays(ctx, "glGetVertexArrayPointervEXT", vaobj);
    if (!arrays) return;
    if (!conventionalArrayPointer(pname)) return ctx.setError(GL_INVALID_ENUM);
    if (param) GetPointerv(ctx, pname, param);
}

void GetVertexArrayIntegeri_vEXT(Context& ctx, GLuint vaobj, GLuint index, GLenum pname, GLint* param) {
    VertexArrayScope arrays(ctx, "glGetVertexArrayIntegeri_vEXT", vaobj);
    if (!arrays || !param) return;
    switch (pname) {
    case GL_TEXTURE_COORD_ARRAY: case GL_TEXTURE_COORD_ARRAY_SIZE: case GL_TEXTURE_COORD_ARRAY_TYPE:
    case GL_TEXTURE_COORD_ARRAY_STRIDE: case GL_TEXTURE_COORD_ARRAY_BUFFER_BINDING: case GL_TEXTURE_COORD_ARRAY_POINTER: {
        ClientUnitScope unit(ctx, "glGetVertexArrayIntegeri_vEXT", index, GL_INVALID_VALUE);
        if (unit) conventionalArrayInteger(ctx, pname, param);
        return;
    }
    case GL_VERTEX_BINDING_BUFFER: case GL_VERTEX_BINDING_OFFSET: case GL_VERTEX_BINDING_STRIDE: case GL_VERTEX_BINDING_DIVISOR:
        return GetIntegeri_v(ctx, pname, index, param);
    case GL_VERTEX_ATTRIB_ARRAY_POINTER: {
        void* pointer = nullptr;
        GetVertexAttribPointerv(ctx, index, pname, &pointer);
        *param = static_cast<GLint>(reinterpret_cast<GLintptr>(pointer));
        return;
    }
    case GL_CURRENT_VERTEX_ATTRIB: return ctx.setError(GL_INVALID_ENUM);  // not of the array
    default: return GetVertexAttribiv(ctx, index, pname, param);
    }
}

void GetVertexArrayPointeri_vEXT(Context& ctx, GLuint vaobj, GLuint index, GLenum pname, void** param) {
    VertexArrayScope arrays(ctx, "glGetVertexArrayPointeri_vEXT", vaobj);
    if (!arrays || !param) return;
    if (pname == GL_TEXTURE_COORD_ARRAY_POINTER) return GetPointeri_vEXT(ctx, pname, index, param);
    GetVertexAttribPointerv(ctx, index, pname, param);
}

// ------------------------------------------------------------ uniforms

void ProgramUniform1dEXT(Context& ctx, GLuint program, GLint location, GLdouble x) {
    if (dsaExt(ctx, "glProgramUniform1dEXT")) ProgramUniform1d(ctx, program, location, x);
}

void ProgramUniform2dEXT(Context& ctx, GLuint program, GLint location, GLdouble x, GLdouble y) {
    if (dsaExt(ctx, "glProgramUniform2dEXT")) ProgramUniform2d(ctx, program, location, x, y);
}

void ProgramUniform3dEXT(Context& ctx, GLuint program, GLint location, GLdouble x, GLdouble y, GLdouble z) {
    if (dsaExt(ctx, "glProgramUniform3dEXT")) ProgramUniform3d(ctx, program, location, x, y, z);
}

void ProgramUniform4dEXT(Context& ctx, GLuint program, GLint location, GLdouble x, GLdouble y, GLdouble z, GLdouble w) {
    if (dsaExt(ctx, "glProgramUniform4dEXT")) ProgramUniform4d(ctx, program, location, x, y, z, w);
}

void ProgramUniform1dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniform1dvEXT")) ProgramUniform1dv(ctx, program, location, count, value);
}

void ProgramUniform2dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniform2dvEXT")) ProgramUniform2dv(ctx, program, location, count, value);
}

void ProgramUniform3dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniform3dvEXT")) ProgramUniform3dv(ctx, program, location, count, value);
}

void ProgramUniform4dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniform4dvEXT")) ProgramUniform4dv(ctx, program, location, count, value);
}

void ProgramUniformMatrix2dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix2dvEXT")) ProgramUniformMatrix2dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix3dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix3dvEXT")) ProgramUniformMatrix3dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix4dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix4dvEXT")) ProgramUniformMatrix4dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix2x3dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                  const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix2x3dvEXT")) ProgramUniformMatrix2x3dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix2x4dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                  const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix2x4dvEXT")) ProgramUniformMatrix2x4dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix3x2dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                  const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix3x2dvEXT")) ProgramUniformMatrix3x2dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix3x4dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                  const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix3x4dvEXT")) ProgramUniformMatrix3x4dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix4x2dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                  const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix4x2dvEXT")) ProgramUniformMatrix4x2dv(ctx, program, location, count, transpose, value);
}

void ProgramUniformMatrix4x3dvEXT(Context& ctx, GLuint program, GLint location, GLsizei count, GLboolean transpose,
                                  const GLdouble* value) {
    if (dsaExt(ctx, "glProgramUniformMatrix4x3dvEXT")) ProgramUniformMatrix4x3dv(ctx, program, location, count, transpose, value);
}

// ------------------------------------------------------------ not supported

// Of GL_NV_gpu_program4, GL_NV_framebuffer_multisample_coverage and
// GL_NV_explicit_multisample, without which the extension leaves them out.

void NamedProgramLocalParameterI4iEXT(Context& ctx, GLuint program, GLenum target, GLuint index, GLint x, GLint y, GLint z,
                                      GLint w) {
    ctx.unimplemented("glNamedProgramLocalParameterI4iEXT");
}

void NamedProgramLocalParameterI4ivEXT(Context& ctx, GLuint program, GLenum target, GLuint index, const GLint* params) {
    ctx.unimplemented("glNamedProgramLocalParameterI4ivEXT");
}

void NamedProgramLocalParametersI4ivEXT(Context& ctx, GLuint program, GLenum target, GLuint index, GLsizei count,
                                        const GLint* params) {
    ctx.unimplemented("glNamedProgramLocalParametersI4ivEXT");
}

void NamedProgramLocalParameterI4uiEXT(Context& ctx, GLuint program, GLenum target, GLuint index, GLuint x, GLuint y, GLuint z,
                                       GLuint w) {
    ctx.unimplemented("glNamedProgramLocalParameterI4uiEXT");
}

void NamedProgramLocalParameterI4uivEXT(Context& ctx, GLuint program, GLenum target, GLuint index, const GLuint* params) {
    ctx.unimplemented("glNamedProgramLocalParameterI4uivEXT");
}

void NamedProgramLocalParametersI4uivEXT(Context& ctx, GLuint program, GLenum target, GLuint index, GLsizei count,
                                         const GLuint* params) {
    ctx.unimplemented("glNamedProgramLocalParametersI4uivEXT");
}

void GetNamedProgramLocalParameterIivEXT(Context& ctx, GLuint program, GLenum target, GLuint index, GLint* params) {
    ctx.unimplemented("glGetNamedProgramLocalParameterIivEXT");
}

void GetNamedProgramLocalParameterIuivEXT(Context& ctx, GLuint program, GLenum target, GLuint index, GLuint* params) {
    ctx.unimplemented("glGetNamedProgramLocalParameterIuivEXT");
}

void NamedRenderbufferStorageMultisampleCoverageEXT(Context& ctx, GLuint renderbuffer, GLsizei coverageSamples,
                                                    GLsizei colorSamples, GLenum internalformat, GLsizei width, GLsizei height) {
    ctx.unimplemented("glNamedRenderbufferStorageMultisampleCoverageEXT");
}

void TextureRenderbufferEXT(Context& ctx, GLuint texture, GLenum target, GLuint renderbuffer) {
    ctx.unimplemented("glTextureRenderbufferEXT");
}

void MultiTexRenderbufferEXT(Context& ctx, GLenum texunit, GLenum target, GLuint renderbuffer) {
    ctx.unimplemented("glMultiTexRenderbufferEXT");
}

}  // namespace wmgl::api
