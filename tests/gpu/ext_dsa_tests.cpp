// GL_EXT_direct_state_access (issue #157), in compatibility contexts: the
// commands work on the object, unit or matrix they name, make objects of
// unused names, and leave what is bound and selected as it was.
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "gpu.h"

namespace {

template <typename T>
T proc(const char* name) {
    T p = reinterpret_cast<T>(wmgl_get_proc_address(name));
    CHECK(p != nullptr);
    return p;
}

// Commands the shared test list (gpu.h) leaves out.
#define glBindMultiTextureEXT proc<PFN_glBindMultiTextureEXT>("glBindMultiTextureEXT")
#define glBindProgramARB proc<PFN_glBindProgramARB>("glBindProgramARB")
#define glCallList proc<PFN_glCallList>("glCallList")
#define glCheckNamedFramebufferStatusEXT proc<PFN_glCheckNamedFramebufferStatusEXT>("glCheckNamedFramebufferStatusEXT")
#define glClearNamedBufferSubDataEXT proc<PFN_glClearNamedBufferSubDataEXT>("glClearNamedBufferSubDataEXT")
#define glClientActiveTexture proc<PFN_glClientActiveTexture>("glClientActiveTexture")
#define glClientAttribDefaultEXT proc<PFN_glClientAttribDefaultEXT>("glClientAttribDefaultEXT")
#define glDisableClientStateIndexedEXT proc<PFN_glDisableClientStateIndexedEXT>("glDisableClientStateIndexedEXT")
#define glDisableVertexArrayAttribEXT proc<PFN_glDisableVertexArrayAttribEXT>("glDisableVertexArrayAttribEXT")
#define glDisableVertexArrayEXT proc<PFN_glDisableVertexArrayEXT>("glDisableVertexArrayEXT")
#define glDisablei proc<PFN_glDisablei>("glDisablei")
#define glEnableClientState proc<PFN_glEnableClientState>("glEnableClientState")
#define glEnableClientStateiEXT proc<PFN_glEnableClientStateiEXT>("glEnableClientStateiEXT")
#define glEnableVertexArrayAttribEXT proc<PFN_glEnableVertexArrayAttribEXT>("glEnableVertexArrayAttribEXT")
#define glEnableVertexArrayEXT proc<PFN_glEnableVertexArrayEXT>("glEnableVertexArrayEXT")
#define glEndList proc<PFN_glEndList>("glEndList")
#define glFramebufferDrawBuffersEXT proc<PFN_glFramebufferDrawBuffersEXT>("glFramebufferDrawBuffersEXT")
#define glFramebufferReadBufferEXT proc<PFN_glFramebufferReadBufferEXT>("glFramebufferReadBufferEXT")
#define glGenLists proc<PFN_glGenLists>("glGenLists")
#define glGenerateTextureMipmapEXT proc<PFN_glGenerateTextureMipmapEXT>("glGenerateTextureMipmapEXT")
#define glGetFramebufferParameterivEXT proc<PFN_glGetFramebufferParameterivEXT>("glGetFramebufferParameterivEXT")
#define glGetMultiTexEnvivEXT proc<PFN_glGetMultiTexEnvivEXT>("glGetMultiTexEnvivEXT")
#define glGetMultiTexGenivEXT proc<PFN_glGetMultiTexGenivEXT>("glGetMultiTexGenivEXT")
#define glGetNamedBufferParameterivEXT proc<PFN_glGetNamedBufferParameterivEXT>("glGetNamedBufferParameterivEXT")
#define glGetNamedBufferPointervEXT proc<PFN_glGetNamedBufferPointervEXT>("glGetNamedBufferPointervEXT")
#define glGetNamedBufferSubDataEXT proc<PFN_glGetNamedBufferSubDataEXT>("glGetNamedBufferSubDataEXT")
#define glGetNamedFramebufferAttachmentParameterivEXT proc<PFN_glGetNamedFramebufferAttachmentParameterivEXT>("glGetNamedFramebufferAttachmentParameterivEXT")
#define glGetNamedProgramLocalParameterfvEXT proc<PFN_glGetNamedProgramLocalParameterfvEXT>("glGetNamedProgramLocalParameterfvEXT")
#define glGetNamedProgramStringEXT proc<PFN_glGetNamedProgramStringEXT>("glGetNamedProgramStringEXT")
#define glGetNamedProgramivEXT proc<PFN_glGetNamedProgramivEXT>("glGetNamedProgramivEXT")
#define glGetNamedRenderbufferParameterivEXT proc<PFN_glGetNamedRenderbufferParameterivEXT>("glGetNamedRenderbufferParameterivEXT")
#define glGetPointeri_vEXT proc<PFN_glGetPointeri_vEXT>("glGetPointeri_vEXT")
#define glGetProgramivARB proc<PFN_glGetProgramivARB>("glGetProgramivARB")
#define glGetTextureImageEXT proc<PFN_glGetTextureImageEXT>("glGetTextureImageEXT")
#define glGetTextureLevelParameterivEXT proc<PFN_glGetTextureLevelParameterivEXT>("glGetTextureLevelParameterivEXT")
#define glGetTextureParameterivEXT proc<PFN_glGetTextureParameterivEXT>("glGetTextureParameterivEXT")
#define glGetVertexArrayIntegeri_vEXT proc<PFN_glGetVertexArrayIntegeri_vEXT>("glGetVertexArrayIntegeri_vEXT")
#define glGetVertexArrayIntegervEXT proc<PFN_glGetVertexArrayIntegervEXT>("glGetVertexArrayIntegervEXT")
#define glGetVertexArrayPointeri_vEXT proc<PFN_glGetVertexArrayPointeri_vEXT>("glGetVertexArrayPointeri_vEXT")
#define glGetVertexArrayPointervEXT proc<PFN_glGetVertexArrayPointervEXT>("glGetVertexArrayPointervEXT")
#define glIsBuffer proc<PFN_glIsBuffer>("glIsBuffer")
#define glIsEnabled proc<PFN_glIsEnabled>("glIsEnabled")
#define glIsEnabledIndexedEXT proc<PFN_glIsEnabledIndexedEXT>("glIsEnabledIndexedEXT")
#define glIsEnabledi proc<PFN_glIsEnabledi>("glIsEnabledi")
#define glMapNamedBufferEXT proc<PFN_glMapNamedBufferEXT>("glMapNamedBufferEXT")
#define glMapNamedBufferRangeEXT proc<PFN_glMapNamedBufferRangeEXT>("glMapNamedBufferRangeEXT")
#define glMatrixLoadIdentityEXT proc<PFN_glMatrixLoadIdentityEXT>("glMatrixLoadIdentityEXT")
#define glMatrixLoadfEXT proc<PFN_glMatrixLoadfEXT>("glMatrixLoadfEXT")
#define glMatrixMode proc<PFN_glMatrixMode>("glMatrixMode")
#define glMatrixPopEXT proc<PFN_glMatrixPopEXT>("glMatrixPopEXT")
#define glMatrixPushEXT proc<PFN_glMatrixPushEXT>("glMatrixPushEXT")
#define glMatrixTranslatefEXT proc<PFN_glMatrixTranslatefEXT>("glMatrixTranslatefEXT")
#define glMultiTexCoordPointerEXT proc<PFN_glMultiTexCoordPointerEXT>("glMultiTexCoordPointerEXT")
#define glMultiTexEnviEXT proc<PFN_glMultiTexEnviEXT>("glMultiTexEnviEXT")
#define glMultiTexGeniEXT proc<PFN_glMultiTexGeniEXT>("glMultiTexGeniEXT")
#define glMultiTexImage2DEXT proc<PFN_glMultiTexImage2DEXT>("glMultiTexImage2DEXT")
#define glMultiTexParameteriEXT proc<PFN_glMultiTexParameteriEXT>("glMultiTexParameteriEXT")
#define glNamedBufferDataEXT proc<PFN_glNamedBufferDataEXT>("glNamedBufferDataEXT")
#define glNamedBufferStorageEXT proc<PFN_glNamedBufferStorageEXT>("glNamedBufferStorageEXT")
#define glNamedBufferSubDataEXT proc<PFN_glNamedBufferSubDataEXT>("glNamedBufferSubDataEXT")
#define glNamedCopyBufferSubDataEXT proc<PFN_glNamedCopyBufferSubDataEXT>("glNamedCopyBufferSubDataEXT")
#define glNamedFramebufferRenderbufferEXT proc<PFN_glNamedFramebufferRenderbufferEXT>("glNamedFramebufferRenderbufferEXT")
#define glNamedFramebufferTexture2DEXT proc<PFN_glNamedFramebufferTexture2DEXT>("glNamedFramebufferTexture2DEXT")
#define glNamedFramebufferTextureFaceEXT proc<PFN_glNamedFramebufferTextureFaceEXT>("glNamedFramebufferTextureFaceEXT")
#define glNamedProgramLocalParameter4fEXT proc<PFN_glNamedProgramLocalParameter4fEXT>("glNamedProgramLocalParameter4fEXT")
#define glNamedProgramLocalParameterI4iEXT proc<PFN_glNamedProgramLocalParameterI4iEXT>("glNamedProgramLocalParameterI4iEXT")
#define glNamedProgramStringEXT proc<PFN_glNamedProgramStringEXT>("glNamedProgramStringEXT")
#define glNamedRenderbufferStorageEXT proc<PFN_glNamedRenderbufferStorageEXT>("glNamedRenderbufferStorageEXT")
#define glNewList proc<PFN_glNewList>("glNewList")
#define glPopClientAttrib proc<PFN_glPopClientAttrib>("glPopClientAttrib")
#define glProgramUniform2dEXT proc<PFN_glProgramUniform2dEXT>("glProgramUniform2dEXT")
#define glProgramUniform2fEXT proc<PFN_glProgramUniform2fEXT>("glProgramUniform2fEXT")
#define glPushClientAttribDefaultEXT proc<PFN_glPushClientAttribDefaultEXT>("glPushClientAttribDefaultEXT")
#define glRectf proc<PFN_glRectf>("glRectf")
#define glTextureBufferEXT proc<PFN_glTextureBufferEXT>("glTextureBufferEXT")
#define glTextureImage2DEXT proc<PFN_glTextureImage2DEXT>("glTextureImage2DEXT")
#define glTextureParameteriEXT proc<PFN_glTextureParameteriEXT>("glTextureParameteriEXT")
#define glTextureRenderbufferEXT proc<PFN_glTextureRenderbufferEXT>("glTextureRenderbufferEXT")
#define glTextureStorage2DEXT proc<PFN_glTextureStorage2DEXT>("glTextureStorage2DEXT")
#define glTextureSubImage2DEXT proc<PFN_glTextureSubImage2DEXT>("glTextureSubImage2DEXT")
#define glUnmapNamedBufferEXT proc<PFN_glUnmapNamedBufferEXT>("glUnmapNamedBufferEXT")
#define glVertexArrayColorOffsetEXT proc<PFN_glVertexArrayColorOffsetEXT>("glVertexArrayColorOffsetEXT")
#define glVertexArrayMultiTexCoordOffsetEXT proc<PFN_glVertexArrayMultiTexCoordOffsetEXT>("glVertexArrayMultiTexCoordOffsetEXT")
#define glVertexArrayVertexAttribDivisorEXT proc<PFN_glVertexArrayVertexAttribDivisorEXT>("glVertexArrayVertexAttribDivisorEXT")
#define glVertexArrayVertexAttribOffsetEXT proc<PFN_glVertexArrayVertexAttribOffsetEXT>("glVertexArrayVertexAttribOffsetEXT")
#define glVertexArrayVertexOffsetEXT proc<PFN_glVertexArrayVertexOffsetEXT>("glVertexArrayVertexOffsetEXT")
#define glVertexPointer proc<PFN_glVertexPointer>("glVertexPointer")
// (end of the commands)

const uint8_t kRed[4] = {255, 0, 0, 255}, kGreen[4] = {0, 255, 0, 255}, kYellow[4] = {255, 255, 0, 255};

GLint integer(GLenum pname) {
    GLint v = -1;
    glGetIntegerv(pname, &v);
    return v;
}

GLint indexed(GLenum pname, GLuint index) {
    GLint v = -1;
    glGetIntegeri_v(pname, index, &v);
    return v;
}

bool pixel(int x, int y, const uint8_t want[4]) {
    const std::vector<uint8_t> got = gpu::readRGBA8(x, y, 1, 1);
    if (gpu::near(got.data(), want, 2)) return true;
    std::fprintf(stderr, "  pixel (%d,%d) = %d %d %d %d\n", x, y, got[0], got[1], got[2], got[3]);
    return false;
}

void clear() {
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

// The translation column of an indexed matrix query.
std::array<GLfloat, 3> translation(GLenum pname, GLuint index) {
    GLfloat m[16] = {};
    glGetFloati_v(pname, index, m);
    return {m[12], m[13], m[14]};
}

}  // namespace

TEST(gpu_ext_dsa_advertised) {
    auto has = [] {
        GLint n = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &n);
        for (GLint i = 0; i < n; ++i)
            if (!std::strcmp(reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))),
                             "GL_EXT_direct_state_access"))
                return true;
        return false;
    };
    {
        gpu::Fixture fixture(16, 16, false, 46);
        CHECK(has());
    }
    gpu::Fixture core(16, 16, true, 46);
    CHECK(!has());
    glMatrixLoadIdentityEXT(GL_MODELVIEW);
    CHECK(glGetError() == GL_INVALID_OPERATION);
}

TEST(gpu_ext_dsa_textures) {
    gpu::Fixture fixture(16, 16, false, 46);
    GLuint bound = 0;
    glGenTextures(1, &bound);
    glBindTexture(GL_TEXTURE_2D, bound);

    // 77 is no name of glGenTextures: the first command makes the texture.
    const GLuint name = 77;
    const std::vector<uint8_t> red(4 * 4 * 4, 255);
    glTextureParameteriEXT(name, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTextureImage2DEXT(name, GL_TEXTURE_2D, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE, red.data());
    glTextureSubImage2DEXT(name, GL_TEXTURE_2D, 0, 1, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, kGreen);
    CHECK_GL();
    CHECK(glIsTexture(name));
    CHECK(integer(GL_TEXTURE_BINDING_2D) == static_cast<GLint>(bound));

    GLint value = 0;
    glGetTextureParameterivEXT(name, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, &value);
    CHECK(value == GL_NEAREST);
    glGetTextureLevelParameterivEXT(name, GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &value);
    CHECK(value == 4);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &value);
    CHECK(value == 0);
    std::vector<uint8_t> texels(4 * 4 * 4);
    glGetTextureImageEXT(name, GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    CHECK(gpu::near(&texels[(1 * 4 + 1) * 4], kGreen, 0));
    CHECK(texels[0] == 255 && texels[1] == 255);

    glGenerateTextureMipmapEXT(name, GL_TEXTURE_2D);
    glGetTextureLevelParameterivEXT(name, GL_TEXTURE_2D, 2, GL_TEXTURE_WIDTH, &value);
    CHECK(value == 1);
    CHECK_GL();

    // The target must be the texture's.
    glTextureParameteriEXT(name, GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glTextureParameteriEXT(name, GL_TEXTURE_WRAP_S, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    CHECK(glGetError() == GL_INVALID_ENUM);

    // A cube map, by its faces.
    GLuint cube = 0;
    glGenTextures(1, &cube);
    for (GLenum face = 0; face < 6; ++face)
        glTextureImage2DEXT(cube, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                            red.data());
    glGetTextureLevelParameterivEXT(cube, GL_TEXTURE_CUBE_MAP_NEGATIVE_Z, 0, GL_TEXTURE_WIDTH, &value);
    CHECK(value == 4);
    CHECK_GL();

    // Texture 0 is the default texture, and the only one with proxies.
    glTextureParameteriEXT(0, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGetTextureParameterivEXT(0, GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, &value);
    CHECK(value == GL_NEAREST);
    glTextureImage2DEXT(0, GL_PROXY_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glGetTextureLevelParameterivEXT(0, GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &value);
    CHECK(value == 8);
    CHECK_GL();
    glTextureImage2DEXT(name, GL_PROXY_TEXTURE_2D, 0, GL_RGBA8, 8, 8, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK(glGetError() == GL_INVALID_OPERATION);

    // Immutable and buffer textures.
    GLuint stored = 0, texels32 = 0, buffer = 0;
    glGenTextures(1, &stored);
    glGenTextures(1, &texels32);
    glGenBuffers(1, &buffer);
    glTextureStorage2DEXT(stored, GL_TEXTURE_2D, 2, GL_RGBA8, 8, 8);
    glGetTextureParameterivEXT(stored, GL_TEXTURE_2D, GL_TEXTURE_IMMUTABLE_LEVELS, &value);
    CHECK(value == 2);
    glNamedBufferDataEXT(buffer, 64, nullptr, GL_STATIC_DRAW);
    glTextureBufferEXT(texels32, GL_TEXTURE_BUFFER, GL_RGBA8, buffer);
    glGetTextureLevelParameterivEXT(texels32, GL_TEXTURE_BUFFER, 0, GL_TEXTURE_WIDTH, &value);
    CHECK(value == 16);
    CHECK_GL();

    // A part of the extension that needs another one.
    glTextureRenderbufferEXT(name, GL_TEXTURE_2D, 1);
    CHECK(glGetError() == GL_INVALID_OPERATION);
}

TEST(gpu_ext_dsa_texture_units) {
    gpu::Fixture fixture(16, 16, false, 46);
    clear();
    GLuint textures[2] = {};
    glGenTextures(2, textures);
    glBindMultiTextureEXT(GL_TEXTURE0, GL_TEXTURE_2D, textures[0]);
    glBindMultiTextureEXT(GL_TEXTURE1, GL_TEXTURE_2D, textures[1]);
    CHECK(integer(GL_ACTIVE_TEXTURE) == GL_TEXTURE0);
    CHECK(indexed(GL_TEXTURE_BINDING_2D, 0) == static_cast<GLint>(textures[0]));
    CHECK(indexed(GL_TEXTURE_BINDING_2D, 1) == static_cast<GLint>(textures[1]));
    for (GLenum unit = 0; unit < 2; ++unit) {
        glMultiTexImage2DEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                             unit ? kGreen : kRed);
        glMultiTexParameteriEXT(GL_TEXTURE0 + unit, GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glMultiTexEnviEXT(GL_TEXTURE0 + unit, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, unit ? GL_ADD : GL_REPLACE);
        glEnablei(GL_TEXTURE_2D, unit);
    }
    CHECK_GL();
    CHECK(glIsEnabledi(GL_TEXTURE_2D, 1) && !glIsEnabledi(GL_TEXTURE_2D, 2));
    CHECK(glIsEnabledIndexedEXT(GL_TEXTURE_2D, 1) && indexed(GL_TEXTURE_2D, 1) == 1);
    GLint mode = 0;
    glGetMultiTexEnvivEXT(GL_TEXTURE1, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &mode);
    CHECK(mode == GL_ADD);
    glGetMultiTexEnvivEXT(GL_TEXTURE2, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &mode);
    CHECK(mode == GL_MODULATE);
    glRectf(-1, -1, 1, 1);
    CHECK(pixel(8, 8, kYellow));
    glDisablei(GL_TEXTURE_2D, 1);
    glRectf(-1, -1, 1, 1);
    CHECK(pixel(8, 8, kRed));

    glMultiTexGeniEXT(GL_TEXTURE3, GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glGetMultiTexGenivEXT(GL_TEXTURE3, GL_S, GL_TEXTURE_GEN_MODE, &mode);
    CHECK(mode == GL_OBJECT_LINEAR);
    glEnablei(GL_TEXTURE_GEN_S, 3);
    CHECK(glIsEnabledi(GL_TEXTURE_GEN_S, 3) && !glIsEnabled(GL_TEXTURE_GEN_S));
    CHECK_GL();

    glMultiTexCoordPointerEXT(GL_TEXTURE2, 3, GL_FLOAT, 12, nullptr);
    glEnableClientStateiEXT(GL_TEXTURE_COORD_ARRAY, 2);
    CHECK(glIsEnabledi(GL_TEXTURE_COORD_ARRAY, 2) && !glIsEnabledi(GL_TEXTURE_COORD_ARRAY, 0));
    CHECK(indexed(GL_TEXTURE_COORD_ARRAY_SIZE, 2) == 3 && indexed(GL_TEXTURE_COORD_ARRAY_SIZE, 0) == 4);
    CHECK(integer(GL_CLIENT_ACTIVE_TEXTURE) == GL_TEXTURE0);
    void* pointer = &mode;
    glGetPointeri_vEXT(GL_TEXTURE_COORD_ARRAY_POINTER, 2, &pointer);
    CHECK(pointer == nullptr);
    glDisableClientStateIndexedEXT(GL_TEXTURE_COORD_ARRAY, 2);
    CHECK(!glIsEnabledi(GL_TEXTURE_COORD_ARRAY, 2));
    CHECK_GL();

    glEnableClientStateiEXT(GL_VERTEX_ARRAY, 0);
    CHECK(glGetError() == GL_INVALID_ENUM);
    glEnableClientStateiEXT(GL_TEXTURE_COORD_ARRAY, 8);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glEnablei(GL_TEXTURE_2D, 8);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glBindMultiTextureEXT(GL_TEXTURE0 + 4096, GL_TEXTURE_2D, 0);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(integer(GL_ACTIVE_TEXTURE) == GL_TEXTURE0);
}

TEST(gpu_ext_dsa_matrices) {
    gpu::Fixture fixture(16, 16, false, 46);
    glMatrixMode(GL_PROJECTION);
    glMatrixTranslatefEXT(GL_MODELVIEW, 1, 2, 3);
    glMatrixTranslatefEXT(GL_TEXTURE3, 4, 5, 6);
    glMatrixPushEXT(GL_TEXTURE3);
    glMatrixLoadIdentityEXT(GL_TEXTURE3);
    CHECK(indexed(GL_TEXTURE_STACK_DEPTH, 3) == 2 && indexed(GL_TEXTURE_STACK_DEPTH, 0) == 1);
    glMatrixPopEXT(GL_TEXTURE3);
    glMatrixTranslatefEXT(GL_MATRIX0_ARB + 2, 7, 8, 9);
    CHECK_GL();
    CHECK(integer(GL_MATRIX_MODE) == GL_PROJECTION && integer(GL_ACTIVE_TEXTURE) == GL_TEXTURE0);
    GLfloat m[16] = {};
    glGetFloatv(GL_MODELVIEW_MATRIX, m);
    CHECK(m[12] == 1 && m[13] == 2 && m[14] == 3);
    glGetFloatv(GL_PROJECTION_MATRIX, m);
    CHECK(m[12] == 0 && m[0] == 1);
    CHECK((translation(GL_TEXTURE_MATRIX, 3) == std::array<GLfloat, 3>{4, 5, 6}));
    CHECK((translation(GL_TEXTURE_MATRIX, 0) == std::array<GLfloat, 3>{0, 0, 0}));
    CHECK((translation(GL_PROGRAM_MATRIX_EXT, 2) == std::array<GLfloat, 3>{7, 8, 9}));
    glGetFloati_v(GL_TRANSPOSE_PROGRAM_MATRIX_EXT, 2, m);
    CHECK(m[3] == 7 && m[7] == 8 && m[11] == 9);
    CHECK(indexed(GL_PROGRAM_MATRIX_STACK_DEPTH_EXT, 2) == 1);
    CHECK_GL();

    glMatrixPopEXT(GL_TEXTURE3);
    CHECK(glGetError() == GL_STACK_UNDERFLOW);
    glMatrixLoadIdentityEXT(GL_TEXTURE_2D);
    CHECK(glGetError() == GL_INVALID_ENUM);
    CHECK(integer(GL_MATRIX_MODE) == GL_PROJECTION);
    glGetFloati_v(GL_PROGRAM_MATRIX_EXT, 1000, m);
    CHECK(glGetError() == GL_INVALID_VALUE);
}

TEST(gpu_ext_dsa_buffers) {
    gpu::Fixture fixture(16, 16, false, 46);
    const GLuint data[4] = {1, 2, 3, 4};
    GLuint bound = 0;
    glGenBuffers(1, &bound);
    glBindBuffer(GL_ARRAY_BUFFER, bound);
    glBindBuffer(GL_COPY_WRITE_BUFFER, bound);
    glNamedBufferDataEXT(501, sizeof(data), data, GL_STATIC_DRAW);
    glNamedBufferStorageEXT(502, sizeof(data), nullptr, GL_MAP_READ_BIT | GL_DYNAMIC_STORAGE_BIT);
    glNamedCopyBufferSubDataEXT(501, 502, 0, 4, 12);
    const GLuint seven = 7;
    glNamedBufferSubDataEXT(502, 0, 4, &seven);
    CHECK_GL();
    CHECK(glIsBuffer(501) && glIsBuffer(502));
    CHECK(integer(GL_ARRAY_BUFFER_BINDING) == static_cast<GLint>(bound));
    CHECK(integer(GL_COPY_WRITE_BUFFER_BINDING) == static_cast<GLint>(bound));
    GLint size = 0;
    glGetNamedBufferParameterivEXT(502, GL_BUFFER_SIZE, &size);
    CHECK(size == 16);
    GLuint back[4] = {};
    glGetNamedBufferSubDataEXT(502, 0, 16, back);
    CHECK(back[0] == 7 && back[1] == 1 && back[3] == 3);
    const auto* mapped = static_cast<const GLuint*>(glMapNamedBufferRangeEXT(502, 4, 8, GL_MAP_READ_BIT));
    CHECK(mapped && mapped[0] == 1 && mapped[1] == 2);
    void* pointer = nullptr;
    glGetNamedBufferPointervEXT(502, GL_BUFFER_MAP_POINTER, &pointer);
    CHECK(pointer == mapped);
    CHECK(glUnmapNamedBufferEXT(502) == GL_TRUE);
    const GLuint nine = 9;
    glClearNamedBufferSubDataEXT(501, GL_R32UI, 4, 8, GL_RED_INTEGER, GL_UNSIGNED_INT, &nine);
    glGetNamedBufferSubDataEXT(501, 0, 16, back);
    CHECK(back[0] == 1 && back[1] == 9 && back[2] == 9 && back[3] == 4);
    CHECK_GL();

    glNamedBufferDataEXT(0, 16, nullptr, GL_STATIC_DRAW);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glNamedBufferStorageEXT(0, 16, nullptr, 0);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(glMapNamedBufferEXT(0, GL_READ_ONLY) == nullptr);
    CHECK(glGetError() == GL_INVALID_OPERATION);
}

TEST(gpu_ext_dsa_framebuffers) {
    gpu::Fixture fixture(16, 16, false, 46);
    const GLint draw = integer(GL_DRAW_FRAMEBUFFER_BINDING), read = integer(GL_READ_FRAMEBUFFER_BINDING);
    GLuint texture = 0;
    glGenTextures(1, &texture);
    glTextureImage2DEXT(texture, GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    // New names, of neither glGen*.
    glNamedRenderbufferStorageEXT(601, GL_RGBA8, 16, 16);
    GLint value = 0;
    glGetNamedRenderbufferParameterivEXT(601, GL_RENDERBUFFER_WIDTH, &value);
    CHECK(value == 16);
    glNamedFramebufferTexture2DEXT(602, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    glNamedFramebufferRenderbufferEXT(602, GL_COLOR_ATTACHMENT1, GL_RENDERBUFFER, 601);
    CHECK(glCheckNamedFramebufferStatusEXT(602, GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glGetNamedFramebufferAttachmentParameterivEXT(602, GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &value);
    CHECK(value == 601);
    const GLenum both[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glFramebufferDrawBuffersEXT(602, 2, both);
    glFramebufferReadBufferEXT(602, GL_COLOR_ATTACHMENT1);
    glGetFramebufferParameterivEXT(602, GL_DRAW_BUFFER1, &value);
    CHECK(value == GL_COLOR_ATTACHMENT1);
    glGetFramebufferParameterivEXT(602, GL_READ_BUFFER, &value);
    CHECK(value == GL_COLOR_ATTACHMENT1);
    CHECK_GL();
    CHECK(integer(GL_DRAW_FRAMEBUFFER_BINDING) == draw && integer(GL_READ_FRAMEBUFFER_BINDING) == read);

    glBindFramebuffer(GL_FRAMEBUFFER, 602);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(pixel(8, 8, kGreen));  // of the renderbuffer
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(draw));

    GLuint cube = 0;
    glGenTextures(1, &cube);
    for (GLenum face = 0; face < 6; ++face)
        glTextureImage2DEXT(cube, GL_TEXTURE_CUBE_MAP_POSITIVE_X + face, 0, GL_RGBA8, 4, 4, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                            nullptr);
    glNamedFramebufferTextureFaceEXT(603, GL_COLOR_ATTACHMENT0, cube, 0, GL_TEXTURE_CUBE_MAP_NEGATIVE_Y);
    glGetNamedFramebufferAttachmentParameterivEXT(603, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_CUBE_MAP_FACE,
                                                  &value);
    CHECK(value == GL_TEXTURE_CUBE_MAP_NEGATIVE_Y);
    CHECK_GL();
    glNamedRenderbufferStorageEXT(0, GL_RGBA8, 4, 4);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glGetFramebufferParameterivEXT(602, GL_VIEWPORT, &value);
    CHECK(glGetError() == GL_INVALID_ENUM);
}

TEST(gpu_ext_dsa_vertex_arrays) {
    gpu::Fixture fixture(16, 16, false, 46);
    clear();
    const struct { GLfloat x, y; GLubyte color[4]; } vertices[3] = {
        {-1, -1, {0, 255, 0, 255}}, {3, -1, {0, 255, 0, 255}}, {-1, 3, {0, 255, 0, 255}}};
    GLuint vao = 0, buffer = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &buffer);
    glNamedBufferDataEXT(buffer, sizeof(vertices), vertices, GL_STATIC_DRAW);
    glVertexArrayVertexOffsetEXT(vao, buffer, 2, GL_FLOAT, 12, 0);
    glVertexArrayColorOffsetEXT(vao, buffer, 4, GL_UNSIGNED_BYTE, 12, 8);
    glVertexArrayMultiTexCoordOffsetEXT(vao, buffer, GL_TEXTURE1, 2, GL_FLOAT, 12, 4);
    glEnableVertexArrayEXT(vao, GL_VERTEX_ARRAY);
    glEnableVertexArrayEXT(vao, GL_COLOR_ARRAY);
    glEnableVertexArrayEXT(vao, GL_TEXTURE1);
    glVertexArrayVertexAttribOffsetEXT(vao, buffer, 5, 2, GL_FLOAT, GL_FALSE, 12, 8);
    glEnableVertexArrayAttribEXT(vao, 5);
    glVertexArrayVertexAttribDivisorEXT(vao, 5, 3);
    CHECK_GL();
    CHECK(integer(GL_VERTEX_ARRAY_BINDING) == 0 && integer(GL_ARRAY_BUFFER_BINDING) == 0);
    CHECK(!glIsEnabled(GL_VERTEX_ARRAY));

    GLint value = 0;
    void* pointer = nullptr;
    glGetVertexArrayIntegervEXT(vao, GL_COLOR_ARRAY, &value);
    CHECK(value == 1);
    glGetVertexArrayIntegervEXT(vao, GL_COLOR_ARRAY_STRIDE, &value);
    CHECK(value == 12);
    glGetVertexArrayPointervEXT(vao, GL_COLOR_ARRAY_POINTER, &pointer);
    CHECK(pointer == reinterpret_cast<void*>(8));
    glGetVertexArrayIntegeri_vEXT(vao, 1, GL_TEXTURE_COORD_ARRAY, &value);
    CHECK(value == 1);
    glGetVertexArrayIntegeri_vEXT(vao, 1, GL_TEXTURE_COORD_ARRAY_SIZE, &value);
    CHECK(value == 2);
    glGetVertexArrayPointeri_vEXT(vao, 1, GL_TEXTURE_COORD_ARRAY_POINTER, &pointer);
    CHECK(pointer == reinterpret_cast<void*>(4));
    glGetVertexArrayIntegeri_vEXT(vao, 5, GL_VERTEX_ATTRIB_ARRAY_DIVISOR, &value);
    CHECK(value == 3);
    glGetVertexArrayPointeri_vEXT(vao, 5, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
    CHECK(pointer == reinterpret_cast<void*>(8));
    glGetVertexArrayIntegervEXT(vao, GL_VIEWPORT, &value);
    CHECK(glGetError() == GL_INVALID_ENUM);

    glDisableVertexArrayAttribEXT(vao, 5);
    glDisableVertexArrayEXT(vao, GL_TEXTURE1);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    CHECK(pixel(8, 8, kGreen));
    CHECK_GL();

    glVertexArrayVertexOffsetEXT(vao, buffer, 2, GL_FLOAT, 12, -4);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glVertexArrayVertexOffsetEXT(9999, buffer, 2, GL_FLOAT, 12, 0);  // not from glGenVertexArrays
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glEnableVertexArrayEXT(0, GL_VERTEX_ARRAY);
    CHECK(glGetError() == GL_INVALID_OPERATION);
}

TEST(gpu_ext_dsa_client_attributes) {
    gpu::Fixture fixture(16, 16, false, 46);
    const GLfloat vertices[6] = {};
    GLuint buffer = 0, vao = 0;
    glGenBuffers(1, &buffer);
    glGenVertexArrays(1, &vao);
    glVertexPointer(2, GL_FLOAT, 24, vertices);
    glEnableClientState(GL_VERTEX_ARRAY);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, buffer);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
    glClientActiveTexture(GL_TEXTURE2);

    glPushClientAttribDefaultEXT(GL_CLIENT_PIXEL_STORE_BIT | GL_CLIENT_VERTEX_ARRAY_BIT);
    CHECK(integer(GL_UNPACK_ALIGNMENT) == 4 && integer(GL_PIXEL_UNPACK_BUFFER_BINDING) == 0);
    CHECK(integer(GL_VERTEX_ARRAY_BINDING) == 0 && integer(GL_ARRAY_BUFFER_BINDING) == 0);
    CHECK(integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == 0);
    CHECK(!glIsEnabled(GL_VERTEX_ARRAY) && integer(GL_VERTEX_ARRAY_SIZE) == 4 && integer(GL_VERTEX_ARRAY_STRIDE) == 0);
    CHECK(integer(GL_CLIENT_ACTIVE_TEXTURE) == GL_TEXTURE0);
    glVertexPointer(3, GL_SHORT, 6, nullptr);
    glPopClientAttrib();

    CHECK(integer(GL_UNPACK_ALIGNMENT) == 1 && integer(GL_PIXEL_UNPACK_BUFFER_BINDING) == static_cast<GLint>(buffer));
    CHECK(integer(GL_VERTEX_ARRAY_BINDING) == static_cast<GLint>(vao));
    CHECK(integer(GL_ARRAY_BUFFER_BINDING) == static_cast<GLint>(buffer));
    CHECK(integer(GL_ELEMENT_ARRAY_BUFFER_BINDING) == static_cast<GLint>(buffer));
    CHECK(integer(GL_CLIENT_ACTIVE_TEXTURE) == GL_TEXTURE2);
    glBindVertexArray(0);
    CHECK(glIsEnabled(GL_VERTEX_ARRAY) && integer(GL_VERTEX_ARRAY_STRIDE) == 24 && integer(GL_VERTEX_ARRAY_SIZE) == 2);

    glClientAttribDefaultEXT(GL_CLIENT_PIXEL_STORE_BIT);
    CHECK(integer(GL_UNPACK_ALIGNMENT) == 4 && glIsEnabled(GL_VERTEX_ARRAY));
    CHECK_GL();
}

TEST(gpu_ext_dsa_programs) {
    gpu::Fixture fixture(16, 16, false, 46);
    clear();
    const std::string source = "!!ARBfp1.0\nMOV result.color, program.local[1];\nEND\n";
    glNamedProgramStringEXT(701, GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_FORMAT_ASCII_ARB, static_cast<GLsizei>(source.size()),
                            source.c_str());
    glNamedProgramLocalParameter4fEXT(701, GL_FRAGMENT_PROGRAM_ARB, 1, 0, 1, 0, 1);
    CHECK_GL();
    GLint value = -1;
    glGetProgramivARB(GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_BINDING_ARB, &value);
    CHECK(value == 0);
    glGetNamedProgramivEXT(701, GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_LENGTH_ARB, &value);
    CHECK(value == static_cast<GLint>(source.size()));
    std::string back(source.size(), ' ');
    glGetNamedProgramStringEXT(701, GL_FRAGMENT_PROGRAM_ARB, GL_PROGRAM_STRING_ARB, back.data());
    CHECK(back == source);
    GLfloat local[4] = {};
    glGetNamedProgramLocalParameterfvEXT(701, GL_FRAGMENT_PROGRAM_ARB, 1, local);
    CHECK(local[0] == 0 && local[1] == 1 && local[3] == 1);
    glBindProgramARB(GL_FRAGMENT_PROGRAM_ARB, 701);
    glEnable(GL_FRAGMENT_PROGRAM_ARB);
    glRectf(-1, -1, 1, 1);
    glDisable(GL_FRAGMENT_PROGRAM_ARB);
    CHECK(pixel(8, 8, kGreen));
    CHECK_GL();
    glNamedProgramLocalParameter4fEXT(701, GL_VERTEX_PROGRAM_ARB, 1, 0, 1, 0, 1);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glNamedProgramLocalParameterI4iEXT(701, GL_FRAGMENT_PROGRAM_ARB, 1, 0, 1, 0, 1);  // GL_NV_gpu_program4's
    CHECK(glGetError() == GL_INVALID_OPERATION);

    const char* vs = "#version 460\nvoid main() { gl_Position = vec4(vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3))[gl_VertexID], 0, 1); }";
    const char* fs = "#version 460\nuniform vec2 a; uniform dvec2 b; out vec4 o; void main() { o = vec4(a, float(b.x - b.y), 1); }";
    const GLuint program = glCreateProgram();
    for (const auto& [stage, text] : {std::pair{GL_VERTEX_SHADER, vs}, std::pair{GL_FRAGMENT_SHADER, fs}}) {
        const GLuint shader = glCreateShader(static_cast<GLenum>(stage));
        glShaderSource(shader, 1, &text, nullptr);
        glCompileShader(shader);
        glAttachShader(program, shader);
    }
    glLinkProgram(program);
    glProgramUniform2fEXT(program, glGetUniformLocation(program, "a"), 1, 0);
    glProgramUniform2dEXT(program, glGetUniformLocation(program, "b"), 3, 2);
    CHECK_GL();
    glUseProgram(program);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glUseProgram(0);
    const uint8_t magenta[4] = {255, 0, 255, 255};
    CHECK(pixel(8, 8, magenta));
    CHECK_GL();
}

// The commands are compiled into display lists as those they stand for are.
TEST(gpu_ext_dsa_display_lists) {
    gpu::Fixture fixture(16, 16, false, 46);
    GLuint texture = 0, other = 0;
    glGenTextures(1, &texture);
    glGenTextures(1, &other);
    const GLuint list = glGenLists(1);
    uint8_t texel[4] = {255, 0, 0, 255};
    GLfloat matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 0, 0, 1};
    glNewList(list, GL_COMPILE);
    glTextureImage2DEXT(texture, GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glMatrixLoadfEXT(GL_TEXTURE1, matrix);
    glMultiTexEnviEXT(GL_TEXTURE1, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_DECAL);
    glTextureStorage2DEXT(other, GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2);  // runs now
    glEndList();
    CHECK_GL();
    texel[0] = 0;
    matrix[12] = 6;
    GLint value = -1;
    CHECK(!glIsTexture(texture) && glIsTexture(other));
    CHECK((translation(GL_TEXTURE_MATRIX, 1) == std::array<GLfloat, 3>{0, 0, 0}));
    glCallList(list);
    CHECK((translation(GL_TEXTURE_MATRIX, 1) == std::array<GLfloat, 3>{5, 0, 0}));
    glGetMultiTexEnvivEXT(GL_TEXTURE1, GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &value);
    CHECK(value == GL_DECAL);
    uint8_t back[4] = {};
    glGetTextureImageEXT(texture, GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back);
    CHECK(gpu::near(back, kRed, 0));
    CHECK_GL();
}
