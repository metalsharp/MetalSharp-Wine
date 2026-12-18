// The desktop extensions of issue #157.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#include "gpu.h"

#define CHECK_NEAR(got, want, tolerance)                                                          \
    do {                                                                                          \
        const double got_ = (got), want_ = (want);                                                \
        if (std::fabs(got_ - want_) > (tolerance)) std::fprintf(stderr, "  got %g, want %g\n", got_, want_); \
        CHECK(std::fabs(got_ - want_) <= (tolerance));                                            \
    } while (0)

namespace {

template <typename T>
T proc(const char* name) {
    T p = reinterpret_cast<T>(wmgl_get_proc_address(name));
    CHECK(p != nullptr);
    return p;
}

// Commands the shared test list (gpu.h) leaves out.
#define glBufferPageCommitmentARB proc<PFN_glBufferPageCommitmentARB>("glBufferPageCommitmentARB")
#define glColor4f proc<PFN_glColor4f>("glColor4f")
#define glCopyNamedBufferSubData proc<PFN_glCopyNamedBufferSubData>("glCopyNamedBufferSubData")
#define glDrawBuffer proc<PFN_glDrawBuffer>("glDrawBuffer")
#define glGetBooleanv proc<PFN_glGetBooleanv>("glGetBooleanv")
#define glGetTexParameterfv proc<PFN_glGetTexParameterfv>("glGetTexParameterfv")
#define glPopAttrib proc<PFN_glPopAttrib>("glPopAttrib")
#define glPushAttrib proc<PFN_glPushAttrib>("glPushAttrib")
#define glRectf proc<PFN_glRectf>("glRectf")
#define glStencilFunc proc<PFN_glStencilFunc>("glStencilFunc")
#define glStencilOp proc<PFN_glStencilOp>("glStencilOp")
#define glTexPageCommitmentARB proc<PFN_glTexPageCommitmentARB>("glTexPageCommitmentARB")
#define glTexParameteriv proc<PFN_glTexParameteriv>("glTexParameteriv")
#define glTexStorage3DMultisample proc<PFN_glTexStorage3DMultisample>("glTexStorage3DMultisample")
#define glTexturePageCommitmentEXT proc<PFN_glTexturePageCommitmentEXT>("glTexturePageCommitmentEXT")
#define glUniform4i proc<PFN_glUniform4i>("glUniform4i")
// (end of the commands)

bool advertised(const char* name) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i)
        if (!std::strcmp(reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))), name)) return true;
    return false;
}

GLuint compiled(GLenum stage, const char* source) {
    GLuint s = glCreateShader(stage);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[4096] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  compile failed:\n%s\n", log);
    }
    CHECK(ok);
    return s;
}

GLuint linked(std::initializer_list<std::pair<GLenum, const char*>> stages) {
    GLuint p = glCreateProgram();
    for (const auto& [stage, source] : stages) {
        GLuint s = compiled(stage, source);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[8192] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  link failed:\n%s\n", log);
    }
    CHECK(ok);
    return p;
}

// A float framebuffer, whose pixels keep what the shader wrote.
struct FloatTarget {
    FloatTarget(GLsizei w, GLsizei h, GLenum format = GL_RGBA32F) : width(w), height(h) {
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, w, h);
        glBindTexture(GL_TEXTURE_2D, 0);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    std::vector<float> pixel(int x, int y) const {
        std::vector<float> out(4);
        glReadPixels(x, y, 1, 1, GL_RGBA, GL_FLOAT, out.data());
        return out;
    }
    GLuint texture = 0, framebuffer = 0;
    GLsizei width, height;
};

void checkNear(const std::vector<float>& got, std::initializer_list<float> want, float tolerance = 0.01f) {
    size_t i = 0;
    bool ok = true;
    for (float w : want) ok = ok && std::fabs(got[i++] - w) <= tolerance;
    if (!ok) std::fprintf(stderr, "  got %g %g %g %g\n", got[0], got[1], got[2], got[3]);
    CHECK(ok);
}

constexpr const char* kFullScreen = R"(#version 330 core
void main() { gl_Position = vec4(vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3))[gl_VertexID], 0, 1); })";

void drawFullScreen() {
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glBindVertexArray(0);
    glDeleteVertexArrays(1, &vao);
}

}  // namespace

// GL_VERSION names the driver and its version after the GL version.
GPU_TEST_VERSION(gpu_version_string_names_driver, 46) {
    const std::string version = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    CHECK(version.rfind("4.6.0 WineMetalGL ", 0) == 0);
    CHECK(version.size() > 18 && std::isdigit(static_cast<unsigned char>(version[18])));
}

// GL_EXT_texture_mirror_clamp on a 4-texel row of 1, 2, 3, 4 with border 9.
GPU_TEST_VERSION(gpu_texture_mirror_clamp, 46) {
    CHECK(advertised("GL_EXT_texture_mirror_clamp"));
    GLuint p = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 400 core
uniform sampler2D t;
uniform float s;
uniform bool gather;
out vec4 c;
void main() { c = gather ? textureGather(t, vec2(s, 0.5)) : texture(t, vec2(s, 0.5)); })"}});
    const float texels[4] = {1, 2, 3, 4}, border[4] = {9, 0, 0, 1};
    GLuint t = 0;
    glGenTextures(1, &t);
    FloatTarget target(1, 1);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 4, 1, 0, GL_RED, GL_FLOAT, texels);
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, border);
    glUseProgram(p);
    auto sample = [&](GLenum wrap, GLenum filter, float s) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, static_cast<GLint>(wrap));
        CHECK_GL();
        glUniform1f(glGetUniformLocation(p, "s"), s);
        drawFullScreen();
        return target.pixel(0, 0)[0];
    };
    // Mirrored once: -0.375 is texel 1 (value 2).
    for (GLenum wrap : {GL_MIRROR_CLAMP_EXT, GL_MIRROR_CLAMP_TO_EDGE_EXT, GL_MIRROR_CLAMP_TO_BORDER_EXT})
        for (GLenum filter : {GL_NEAREST, GL_LINEAR}) {
            CHECK_NEAR(sample(wrap, filter, -0.375f), 2.0f, 0.02f);
            CHECK_NEAR(sample(wrap, filter, 0.625f), 3.0f, 0.02f);
            CHECK_NEAR(sample(wrap, filter, 0.0f), 1.0f, 0.02f);  // no border at the mirror
        }
    for (float s : {1.6f, -1.6f}) {
        CHECK_NEAR(sample(GL_MIRROR_CLAMP_TO_EDGE_EXT, GL_LINEAR, s), 4.0f, 0.02f);
        CHECK_NEAR(sample(GL_MIRROR_CLAMP_TO_BORDER_EXT, GL_LINEAR, s), 9.0f, 0.02f);
        CHECK_NEAR(sample(GL_MIRROR_CLAMP_TO_BORDER_EXT, GL_NEAREST, s), 9.0f, 0.02f);
        // MIRROR_CLAMP: half edge, half border when linear; the edge texel when nearest.
        CHECK_NEAR(sample(GL_MIRROR_CLAMP_EXT, GL_LINEAR, s), 6.5f, 0.05f);
        CHECK_NEAR(sample(GL_MIRROR_CLAMP_EXT, GL_NEAREST, s), 4.0f, 0.02f);
    }
    glUniform1i(glGetUniformLocation(p, "gather"), 1);
    sample(GL_MIRROR_CLAMP_TO_BORDER_EXT, GL_NEAREST, -1.0f);
    const std::vector<float> g = target.pixel(0, 0);
    CHECK_EQ(std::count(g.begin(), g.end(), 9.0f), 2);
    CHECK_EQ(std::count(g.begin(), g.end(), 4.0f), 2);
    glBindTexture(GL_TEXTURE_RECTANGLE, 0);
    glTexParameteri(GL_TEXTURE_RECTANGLE, GL_TEXTURE_WRAP_S, GL_MIRROR_CLAMP_EXT);
    CHECK_EQ(glGetError(), GL_INVALID_ENUM);
}

// GL_EXT_texture_sRGB_R8, and GL_EXT_texture_swizzle over it.
GPU_TEST_VERSION(gpu_srgb_r8_and_swizzle, 46) {
    if (!advertised("GL_EXT_texture_sRGB_R8")) return;  // Apple GPUs
    CHECK(advertised("GL_EXT_texture_swizzle"));
    GLuint p = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 330 core
uniform sampler2D t; out vec4 c; void main() { c = texture(t, vec2(0.5)); })"}});
    const GLubyte texel = 188;  // 0.5 linear
    GLuint t = 0;
    glGenTextures(1, &t);
    FloatTarget target(1, 1);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_SR8_EXT, 1, 1, 0, GL_RED, GL_UNSIGNED_BYTE, &texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const GLint swizzle[4] = {GL_ZERO, GL_RED, GL_ONE, GL_RED};
    glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA_EXT, swizzle);
    CHECK_GL();
    glUseProgram(p);
    drawFullScreen();
    checkNear(target.pixel(0, 0), {0.0f, 0.503f, 1.0f, 0.503f});
}

// GL_EXT_texture_object and GL 1.1's working set commands.
TEST(gpu_texture_object_ext) {
    gpu::Fixture fixture(16, 16, false, 21);
    CHECK(advertised("GL_EXT_texture_object"));
    auto gen = proc<PFN_glGenTexturesEXT>("glGenTexturesEXT");
    auto del = proc<PFN_glDeleteTexturesEXT>("glDeleteTexturesEXT");
    auto is = proc<PFN_glIsTextureEXT>("glIsTextureEXT");
    auto bind = proc<PFN_glBindTextureEXT>("glBindTextureEXT");
    auto resident = proc<PFN_glAreTexturesResidentEXT>("glAreTexturesResidentEXT");
    auto prioritize = proc<PFN_glPrioritizeTexturesEXT>("glPrioritizeTexturesEXT");
    GLuint names[2] = {};
    gen(2, names);
    CHECK(names[0] && names[1] && !is(names[0]));
    bind(GL_TEXTURE_2D, names[0]);
    CHECK(is(names[0]));
    GLboolean residences[2] = {7, 7};
    CHECK_EQ(resident(1, names, residences), GL_TRUE);
    CHECK_EQ(residences[0], 7);  // untouched when every texture is resident
    CHECK_GL();
    CHECK_EQ(resident(2, names, residences), GL_FALSE);  // the second has no texture yet
    CHECK_EQ(glGetError(), GL_INVALID_VALUE);
    const GLfloat priorities[2] = {0.25f, 3.0f};
    prioritize(2, names, priorities);
    GLfloat priority = 0;
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &priority);
    CHECK_NEAR(priority, 0.25f, 0.001f);
    glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, 0.5f);
    glGetTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_PRIORITY, &priority);
    CHECK_NEAR(priority, 0.5f, 0.001f);
    GLint value = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_RESIDENT, &value);
    CHECK_EQ(value, GL_TRUE);
    del(2, names);
    CHECK(!is(names[0]));
    CHECK_GL();
}

// GL_EXT_texture_array's GLSL 1.20 functions.
TEST(gpu_texture_array_ext) {
    gpu::Fixture fixture(16, 16, false, 21);
    CHECK(advertised("GL_EXT_texture_array"));
    GLuint p = linked({{GL_VERTEX_SHADER, "#version 120\nvoid main() { gl_Position = gl_Vertex; }"},
                       {GL_FRAGMENT_SHADER, R"(#version 120
#extension GL_EXT_texture_array : require
uniform sampler2DArray t;
void main() { gl_FragColor = texture2DArray(t, vec3(0.5, 0.5, 1.0)); })"}});
    const GLubyte texels[8] = {255, 0, 0, 255, 0, 255, 0, 255};
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D_ARRAY_EXT, t);
    glTexImage3D(GL_TEXTURE_2D_ARRAY_EXT, 0, GL_RGBA8, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    glTexParameteri(GL_TEXTURE_2D_ARRAY_EXT, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glUseProgram(p);
    glRectf(-1, -1, 1, 1);
    CHECK_GL();
    GLubyte got[4] = {};
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
    CHECK(got[0] == 0 && got[1] == 255 && got[2] == 0);
}

// GL_ARB_color_buffer_float: FIXED_ONLY, TRUE and FALSE for vertex and
// fragment colors into a float framebuffer.
TEST(gpu_color_buffer_float_clamp) {
    gpu::Fixture fixture(16, 16, false, 30);
    CHECK(advertised("GL_ARB_color_buffer_float"));
    auto clamp = proc<PFN_glClampColorARB>("glClampColorARB");
    GLint mode = 0;
    glGetIntegerv(GL_CLAMP_VERTEX_COLOR_ARB, &mode);
    CHECK_EQ(mode, GL_TRUE);
    glGetIntegerv(GL_CLAMP_FRAGMENT_COLOR_ARB, &mode);
    CHECK_EQ(mode, GL_FIXED_ONLY);
    GLboolean isFloat = GL_TRUE;
    glGetBooleanv(GL_RGBA_FLOAT_MODE_ARB, &isFloat);
    CHECK_EQ(isFloat, GL_FALSE);
    FloatTarget target(4, 4);
    glGetBooleanv(GL_RGBA_FLOAT_MODE_ARB, &isFloat);
    CHECK_EQ(isFloat, GL_TRUE);
    auto draw = [&] {
        glColor4f(2.5f, -1.0f, 0.5f, 1.0f);
        glRectf(-1, -1, 1, 1);
        CHECK_GL();
        return target.pixel(1, 1);
    };
    checkNear(draw(), {1.0f, 0.0f, 0.5f, 1.0f});  // the vertex color clamps at first
    clamp(GL_CLAMP_VERTEX_COLOR_ARB, GL_FALSE);
    checkNear(draw(), {2.5f, -1.0f, 0.5f, 1.0f});
    clamp(GL_CLAMP_FRAGMENT_COLOR_ARB, GL_TRUE);
    checkNear(draw(), {1.0f, 0.0f, 0.5f, 1.0f});
    // The same with shaders: gl_FrontColor clamps, and so does the output.
    GLuint p = linked({{GL_VERTEX_SHADER, "#version 120\nvoid main() { gl_Position = gl_Vertex; gl_FrontColor = gl_Color; }"},
                       {GL_FRAGMENT_SHADER, "#version 120\nvoid main() { gl_FragColor = gl_Color * 2.0; }"}});
    glUseProgram(p);
    checkNear(draw(), {1.0f, 0.0f, 1.0f, 1.0f});
    clamp(GL_CLAMP_FRAGMENT_COLOR_ARB, GL_FALSE);
    checkNear(draw(), {5.0f, -2.0f, 1.0f, 2.0f});
    glPushAttrib(GL_ENABLE_BIT);
    clamp(GL_CLAMP_VERTEX_COLOR_ARB, GL_TRUE);
    checkNear(draw(), {2.0f, 0.0f, 1.0f, 2.0f});
    glPopAttrib();
    checkNear(draw(), {5.0f, -2.0f, 1.0f, 2.0f});
    clamp(GL_CLAMP_VERTEX_COLOR_ARB, GL_RED);
    CHECK_EQ(glGetError(), GL_INVALID_ENUM);
}

// The AMD names of writing gl_ViewportIndex in a vertex shader.
GPU_TEST_VERSION(gpu_amd_vertex_shader_viewport_index, 46) {
    CHECK(advertised("GL_AMD_vertex_shader_viewport_index") && advertised("GL_AMD_vertex_shader_layer"));
    CHECK(advertised("GL_AMD_multi_draw_indirect") && advertised("GL_AMD_seamless_cubemap_per_texture"));
    GLuint p = linked({{GL_VERTEX_SHADER, R"(#version 420 core
#extension GL_AMD_vertex_shader_viewport_index : require
#extension GL_AMD_vertex_shader_layer : enable
#if !GL_AMD_vertex_shader_viewport_index
#error macro
#endif
void main() { gl_Position = vec4(vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3))[gl_VertexID], 0, 1); gl_ViewportIndex = 1; })"},
                       {GL_FRAGMENT_SHADER, "#version 420 core\nout vec4 c; void main() { c = vec4(1); }"}});
    FloatTarget target(8, 8);
    glViewportIndexedf(0, 0, 0, 4, 8);
    glViewportIndexedf(1, 4, 0, 4, 8);
    glUseProgram(p);
    drawFullScreen();
    CHECK_GL();
    checkNear(target.pixel(1, 4), {0, 0, 0, 0});
    checkNear(target.pixel(6, 4), {1, 1, 1, 1});
}

// GL_ARB_ES3_2_compatibility: ESSL 3.20 in a desktop context, and its state.
GPU_TEST_VERSION(gpu_es32_compatibility, 46) {
    CHECK(advertised("GL_ARB_ES3_2_compatibility"));
    GLuint p = linked({{GL_VERTEX_SHADER, R"(#version 320 es
void main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); })"},
                       {GL_FRAGMENT_SHADER, R"(#version 320 es
precision highp float;
uniform float a;
out vec4 c;
void main() { precise float x = fma(a, 2.0, 1.0); c = vec4(x, float(gl_SampleID), 0.0, 1.0); })"}});
    FloatTarget target(2, 2);
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "a"), 1.5f);
    drawFullScreen();
    checkNear(target.pixel(0, 0), {4, 0, 0, 1});
    auto box = proc<PFN_glPrimitiveBoundingBoxARB>("glPrimitiveBoundingBoxARB");
    GLfloat got[8] = {};
    glGetFloatv(GL_PRIMITIVE_BOUNDING_BOX_ARB, got);
    CHECK(got[0] == -1 && got[3] == 1 && got[4] == 1 && got[7] == 1);
    box(-2, -3, -4, 5, 6, 7, 8, 9);
    glGetFloatv(GL_PRIMITIVE_BOUNDING_BOX_ARB, got);
    CHECK(got[0] == -2 && got[7] == 9);
    glGetFloatv(GL_MULTISAMPLE_LINE_WIDTH_RANGE_ARB, got);
    CHECK(got[0] <= 1 && got[1] >= 1);
    glGetFloatv(GL_MULTISAMPLE_LINE_WIDTH_GRANULARITY_ARB, got);
    CHECK_GL();
    GLint n = 0;
    bool es32 = false;
    glGetIntegerv(GL_NUM_SHADING_LANGUAGE_VERSIONS, &n);
    for (GLint i = 0; i < n; ++i)
        es32 = es32 || !std::strcmp(reinterpret_cast<const char*>(glGetStringi(GL_SHADING_LANGUAGE_VERSION, static_cast<GLuint>(i))), "320 es");
    CHECK(es32);
}

// gl_BoundingBoxEXT-less ESSL 3.20 tessellation: gl_BoundingBox is written and ignored.
GPU_TEST_VERSION(gpu_es32_bounding_box_shader, 46) {
    GLuint p = linked({{GL_VERTEX_SHADER, "#version 320 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }"},
                       {GL_TESS_CONTROL_SHADER, R"(#version 320 es
layout(vertices = 3) out;
void main() {
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_BoundingBox[0] = vec4(-1); gl_BoundingBox[1] = vec4(1);
    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 1.0; gl_TessLevelInner[0] = 1.0;
})"},
                       {GL_TESS_EVALUATION_SHADER, R"(#version 320 es
layout(triangles) in;
void main() { gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position; })"},
                       {GL_FRAGMENT_SHADER, "#version 320 es\nprecision highp float;\nout vec4 c;\nvoid main() { c = vec4(0.25, 0.5, 0.75, 1.0); }"}});
    FloatTarget target(4, 4);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glUseProgram(p);
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    glDrawArrays(GL_PATCHES, 0, 3);
    CHECK_GL();
    checkNear(target.pixel(2, 2), {0.25f, 0.5f, 0.75f, 1.0f});
}

// GL_EXT_shader_image_load_formatted: imageLoad without a format qualifier.
GPU_TEST_VERSION(gpu_image_load_formatted, 46) {
    CHECK(advertised("GL_EXT_shader_image_load_formatted"));
    GLuint p = linked({{GL_COMPUTE_SHADER, R"(#version 430 core
#extension GL_EXT_shader_image_load_formatted : require
layout(local_size_x = 1) in;
layout(binding = 0) uniform readonly image2D a;
layout(binding = 1) uniform readonly uimage2D b;
layout(std430, binding = 0) buffer B { vec4 x; uvec4 y; };
void main() { x = imageLoad(a, ivec2(0)); y = imageLoad(b, ivec2(0)); })"}});
    const GLubyte unorm[4] = {255, 0, 51, 255};
    const GLushort ints[2] = {1234, 60000};
    GLuint t[2] = {}, b = 0;
    glGenTextures(2, t);
    glBindTexture(GL_TEXTURE_2D, t[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, unorm);
    glBindTexture(GL_TEXTURE_2D, t[1]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RG16UI, 1, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RG_INTEGER, GL_UNSIGNED_SHORT, ints);
    glBindImageTexture(0, t[0], 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA8);
    glBindImageTexture(1, t[1], 0, GL_FALSE, 0, GL_READ_ONLY, GL_RG16UI);
    glGenBuffers(1, &b);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 32, nullptr, GL_DYNAMIC_COPY);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    struct { float x[4]; GLuint y[4]; } got = {};
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 32, &got);
    CHECK_GL();
    CHECK_NEAR(got.x[0], 1.0f, 0.001f);
    CHECK_NEAR(got.x[2], 0.2f, 0.001f);
    CHECK(got.y[0] == 1234 && got.y[1] == 60000 && got.y[2] == 0 && got.y[3] == 1);
}

// GL_NV_shader_subgroup_partitioned against values computed on the CPU from
// each invocation's reported subgroup.
GPU_TEST_VERSION(gpu_subgroup_partitioned, 46) {
    CHECK(advertised("GL_NV_shader_subgroup_partitioned"));
    GLint features = 0;
    glGetIntegerv(GL_SUBGROUP_SUPPORTED_FEATURES_KHR, &features);
    CHECK(features & GL_SUBGROUP_FEATURE_PARTITIONED_BIT_NV);
    GLuint p = linked({{GL_COMPUTE_SHADER, R"(#version 450 core
#extension GL_NV_shader_subgroup_partitioned : require
layout(local_size_x = 64) in;
struct Out { uvec4 ballot, floats; uint subgroup, invocation, sum, product, least, inclusive, exclusive, bits; vec2 sums; uint either, khr; };
layout(std430, binding = 0) buffer B { Out o[]; };
void main() {
    uint i = gl_LocalInvocationID.x;
    uint key = (i * 7u) % 5u;
    uvec4 ballot = subgroupPartitionNV(key);
    o[i].ballot = ballot;
    o[i].floats = subgroupPartitionNV(vec2(key % 2u == 0u ? 0.0 : -0.0, key / 2u));
    o[i].subgroup = gl_SubgroupID;
    o[i].invocation = gl_SubgroupInvocationID;
    o[i].sum = subgroupPartitionedAddNV(i, ballot);
    o[i].product = subgroupPartitionedMulNV(i % 3u + 1u, ballot);
    o[i].least = subgroupPartitionedMinNV(i, ballot);
    o[i].inclusive = subgroupPartitionedInclusiveAddNV(i, ballot);
    o[i].exclusive = subgroupPartitionedExclusiveAddNV(i, ballot);
    o[i].bits = subgroupPartitionedXorNV(i, ballot);
    o[i].sums = subgroupPartitionedAddNV(vec2(i, 1.0), ballot);
    o[i].either = uint(subgroupPartitionedOrNV(i == 9u, ballot)) | (uint(subgroupPartitionedInclusiveOrNV(i == 9u, ballot)) << 1);
    // GL_KHR_shader_subgroup's booleans: bit 0 or, bit 1 and, bit 2 xor, bit 3 exclusive or.
    o[i].khr = uint(subgroupOr(i == 9u)) | (uint(subgroupAnd(i != 9u)) << 1) | (uint(subgroupXor(i < 3u)) << 2) |
               (uint(subgroupExclusiveOr(i == 9u)) << 3);
})"}});
    struct Out {
        GLuint ballot[4], floats[4], subgroup, invocation, sum, product, least, inclusive, exclusive, bits;
        float sums[2];
        GLuint either, khr;
    };
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 64 * sizeof(Out), nullptr, GL_DYNAMIC_COPY);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    std::vector<Out> o(64);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 64 * sizeof(Out), o.data());
    CHECK_GL();
    int wrong = 0;
    for (GLuint i = 0; i < 64; ++i) {
        uint64_t ballot = 0, floats = 0;
        GLuint sum = 0, product = 1, least = ~0u, inclusive = 0, exclusive = 0, bits = 0, count = 0, either = 0;
        GLuint any = 0, odd = 0, before = 0;
        for (GLuint j = 0; j < 64; ++j) {
            if (o[j].subgroup != o[i].subgroup) continue;
            any |= j == 9, odd ^= j < 3, before |= j == 9 && o[j].invocation < o[i].invocation;
            const GLuint a = (i * 7) % 5, c = (j * 7) % 5;
            if (a / 2 == c / 2) floats |= 1ull << o[j].invocation;  // 0.0 and -0.0 are one partition
            if (a != c) continue;
            ballot |= 1ull << o[j].invocation;
            sum += j, product *= j % 3 + 1, least = std::min(least, j), bits ^= j, ++count;
            either |= j == 9 ? (o[j].invocation <= o[i].invocation ? 3 : 1) : 0;
            if (o[j].invocation <= o[i].invocation) inclusive += j;
            if (o[j].invocation < o[i].invocation) exclusive += j;
        }
        const Out& g = o[i];
        if (g.ballot[0] != static_cast<GLuint>(ballot) || g.ballot[1] != static_cast<GLuint>(ballot >> 32) ||
            g.floats[0] != static_cast<GLuint>(floats) || g.sum != sum || g.product != product || g.least != least ||
            g.inclusive != inclusive || g.exclusive != exclusive || g.bits != bits || g.sums[0] != static_cast<float>(sum) ||
            g.sums[1] != static_cast<float>(count) || g.either != either ||
            g.khr != (any | (any ^ 1) << 1 | odd << 2 | before << 3))
            if (!wrong++)
                std::fprintf(stderr, "  %u: ballot %x/%x floats %x/%x sum %u/%u mul %u/%u min %u/%u inc %u/%u exc %u/%u xor %u/%u or %u/%u khr %u/%u\n",
                             i, g.ballot[0], static_cast<GLuint>(ballot), g.floats[0], static_cast<GLuint>(floats), g.sum, sum,
                             g.product, product, g.least, least, g.inclusive, inclusive, g.exclusive, exclusive, g.bits, bits,
                             g.either, either, g.khr, any | (any ^ 1) << 1 | odd << 2 | before << 3);
    }
    CHECK_EQ(wrong, 0);
}

// GL_NV_fragment_shader_barycentric: which vertices are numbered 0, 1 and 2
// for each kind of primitive (the extension's tables X.1 and X.2), and that
// the barycentric coordinates weigh those vertices.
namespace {
constexpr const char* kBaryVertex = R"(#version 450
out Block { vec4 color; flat int id; float ramp[2]; mat2 m; } o;
out int number;
out float wave;
uniform int shape;
void main() {
    // A zigzag, so every primitive of a strip has an area; w differs by vertex.
    int i = gl_VertexID % 16;
    vec2 p = vec2(-0.95 + 0.27 * float(i / 2) + 0.1 * float(i & 1), (i & 1) == 0 ? -0.8 + 0.02 * i : 0.8 - 0.03 * i);
    if (shape == 1) p = vec2(cos(float(i) * 1.2), sin(float(i) * 1.2)) * 0.9;        // a convex fan
    if (shape == 2) p.y = (i >> 1 & 1) == 0 ? -0.8 : 0.8;                            // without the adjacent vertices
    float w = 1.0 + 0.25 * float(i % 3);
    gl_Position = vec4(p * w, 0.0, w);
    o.color = vec4(i, i * 2, i * 3, 1); o.id = i; o.ramp[0] = i; o.ramp[1] = 10.0 * i; o.m = mat2(i, i + 1, i + 2, i + 3);
    number = i; wave = float((i * 5) % 7);
})";
constexpr const char* kBaryFragment = R"(#version 450
#extension GL_NV_fragment_shader_barycentric : require
in pervertexNV Block { vec4 color; int id; float ramp[2]; mat2 m; } v[];
flat in int number;
in float wave;
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 check;
uniform int vertices;
float blend(float a, float b, float c) { return dot(vec3(a, b, c), gl_BaryCoordNV); }
void main() {
    color = vec4(v[0].id, v[1].id, vertices > 2 ? v[2].id : -1, 1);
    float waves[3];
    bool same = true;
    for (int i = 0; i < 3; ++i) {
        waves[i] = i < vertices ? float((v[i].id * 5) % 7) : 0.0;
        if (i < vertices) same = same && v[i].color.y == 2.0 * v[i].id && v[i].ramp[1] == 10.0 * v[i].id && v[i].m[1][0] == v[i].id + 2.0;
    }
    check = vec4(blend(waves[0], waves[1], waves[2]) - wave, number, same ? 1 : 0, gl_BaryCoordNV.x + gl_BaryCoordNV.y + gl_BaryCoordNV.z);
})";

using Triple = std::array<int, 3>;

// The vertices of primitive `i` of `n` vertices.
Triple expectedVertices(GLenum mode, bool last, int i, int n) {
    const bool odd = i & 1;
    switch (mode) {
    case GL_LINES: return {2 * i, 2 * i + 1, -1};
    case GL_LINE_STRIP: return {i, i + 1, -1};
    case GL_LINE_LOOP: return i == n - 1 ? Triple{n - 1, 0, -1} : Triple{i, i + 1, -1};
    case GL_TRIANGLES: return {3 * i, 3 * i + 1, 3 * i + 2};
    case GL_TRIANGLE_STRIP: return !odd ? Triple{i, i + 1, i + 2} : last ? Triple{i + 1, i, i + 2} : Triple{i, i + 2, i + 1};
    case GL_TRIANGLE_FAN: return last ? Triple{0, i + 1, i + 2} : Triple{i + 1, i + 2, 0};
    case GL_LINES_ADJACENCY: return {4 * i + 1, 4 * i + 2, -1};
    case GL_LINE_STRIP_ADJACENCY: return {i + 1, i + 2, -1};
    case GL_TRIANGLES_ADJACENCY: return {6 * i, 6 * i + 2, 6 * i + 4};
    default:  // GL_TRIANGLE_STRIP_ADJACENCY
        return !odd ? Triple{2 * i, 2 * i + 2, 2 * i + 4} : last ? Triple{2 * i + 2, 2 * i, 2 * i + 4} : Triple{2 * i, 2 * i + 4, 2 * i + 2};
    }
}

// Reads both targets back; every covered pixel's vertices must be one of `want`, and each of those seen.
void checkBarycentrics(GLsizei size, const std::vector<Triple>& want, bool last, const char* what) {
    std::vector<float> color(static_cast<size_t>(size) * size * 4), check(color.size());
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    glReadPixels(0, 0, size, size, GL_RGBA, GL_FLOAT, color.data());
    glReadBuffer(GL_COLOR_ATTACHMENT1);
    glReadPixels(0, 0, size, size, GL_RGBA, GL_FLOAT, check.data());
    std::set<Triple> seen;
    int wrong = 0;
    for (size_t i = 0; i < color.size(); i += 4) {
        if (color[i + 3] == 0) continue;
        const Triple t = {static_cast<int>(color[i]), static_cast<int>(color[i + 1]), static_cast<int>(color[i + 2])};
        seen.insert(t);
        const int vertices = t[2] < 0 ? 2 : 3;
        const bool ok = std::find(want.begin(), want.end(), t) != want.end() && std::fabs(check[i]) < 0.02f &&
                        check[i + 1] == static_cast<float>(t[static_cast<size_t>(last ? vertices - 1 : 0)]) && check[i + 2] == 1 &&
                        std::fabs(check[i + 3] - 1) < 0.001f;
        if (!ok && !wrong++)
            std::fprintf(stderr, "  %s: vertices %d %d %d, interpolation off by %g, flat %g, members %g, sum %g\n", what, t[0], t[1],
                         t[2], check[i], check[i + 1], check[i + 2], check[i + 3]);
    }
    CHECK_EQ(wrong, 0);
    if (seen.size() != want.size()) std::fprintf(stderr, "  %s: %zu primitives seen of %zu\n", what, seen.size(), want.size());
    CHECK_EQ(seen.size(), want.size());
}

struct BaryTarget {
    GLuint textures[2] = {}, framebuffer = 0, vao = 0;
    BaryTarget() {
        glGenTextures(2, textures);
        glGenFramebuffers(1, &framebuffer);
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        for (int i = 0; i < 2; ++i) {
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 256, 256);
            glFramebufferTexture2D(GL_FRAMEBUFFER, static_cast<GLenum>(GL_COLOR_ATTACHMENT0 + i), GL_TEXTURE_2D, textures[i], 0);
        }
        const GLenum buffers[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
        glDrawBuffers(2, buffers);
        glViewport(0, 0, 256, 256);
        glClearColor(0, 0, 0, 0);
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
    }
};
}  // namespace

TEST(gpu_fragment_shader_barycentric) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_NV_fragment_shader_barycentric")) {
        std::fprintf(stderr, "  (no GL_NV_fragment_shader_barycentric here)\n");
        return;
    }
    BaryTarget target;
    const GLuint p = linked({{GL_VERTEX_SHADER, kBaryVertex}, {GL_FRAGMENT_SHADER, kBaryFragment}});
    glUseProgram(p);
    const GLint vertices = glGetUniformLocation(p, "vertices"), shape = glGetUniformLocation(p, "shape");
    // Vertex i + 16 looks like i: a base vertex, and indices of every kind.
    GLuint elements = 0;
    glGenBuffers(1, &elements);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, elements);
    std::vector<GLushort> indices;
    for (GLushort i = 0; i < 12; ++i) indices.push_back(i);
    indices.push_back(0xffff);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * 2), indices.data(), GL_STATIC_DRAW);
    const struct {
        GLenum mode;
        int count, primitives, size;
        const char* name;
    } modes[] = {{GL_LINES, 12, 6, 2, "lines"}, {GL_LINE_STRIP, 12, 11, 2, "line strip"}, {GL_LINE_LOOP, 12, 12, 2, "line loop"},
                 {GL_TRIANGLES, 12, 4, 3, "triangles"}, {GL_TRIANGLE_STRIP, 12, 10, 3, "triangle strip"},
                 {GL_TRIANGLE_FAN, 5, 3, 3, "triangle fan"}, {GL_LINES_ADJACENCY, 12, 3, 2, "lines adjacency"},
                 {GL_LINE_STRIP_ADJACENCY, 12, 9, 2, "line strip adjacency"}, {GL_TRIANGLES_ADJACENCY, 12, 2, 3, "triangles adjacency"}};
    for (const bool last : {true, false}) {
        glProvokingVertex(last ? GL_LAST_VERTEX_CONVENTION : GL_FIRST_VERTEX_CONVENTION);
        for (const auto& m : modes)
            for (int how = 0; how < 4; ++how) {
                glUniform1i(vertices, m.size);
                glUniform1i(shape, m.mode == GL_TRIANGLE_FAN ? 1 : m.mode == GL_TRIANGLES_ADJACENCY ? 2 : 0);
                glClear(GL_COLOR_BUFFER_BIT);
                if (how == 3) glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
                if (how == 0) glDrawArrays(m.mode, 0, m.count);
                if (how == 1) glDrawElements(m.mode, m.count, GL_UNSIGNED_SHORT, nullptr);
                if (how == 2) glDrawElementsBaseVertex(m.mode, m.count, GL_UNSIGNED_SHORT, nullptr, 16);
                if (how == 3) glDrawElements(m.mode, m.count + (m.count == 12 ? 1 : 0), GL_UNSIGNED_SHORT, nullptr);
                glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
                std::vector<Triple> want;
                for (int i = 0; i < m.primitives; ++i) want.push_back(expectedVertices(m.mode, last, i, m.count));
                checkBarycentrics(256, want, last, (std::string(m.name) + (last ? ", last" : ", first") + " #" + std::to_string(how)).c_str());
            }
    }
    CHECK_GL();
}

TEST(gpu_fragment_shader_barycentric_stages) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_NV_fragment_shader_barycentric")) return;
    BaryTarget target;
    // Vertices from a geometry shader, as though its strip were drawn.
    const GLuint p = linked({{GL_VERTEX_SHADER, "#version 450\nvoid main() {}"}, {GL_GEOMETRY_SHADER, R"(#version 450
layout(points) in; layout(triangle_strip, max_vertices = 6) out;
out int id;
void main() {
    for (int i = 0; i < 6; ++i) {
        id = i; gl_Position = vec4(-0.9 + 0.3 * i, (i & 1) == 0 ? -0.8 : 0.8, 0, 1); EmitVertex();
    }
})"}, {GL_FRAGMENT_SHADER, R"(#version 450
#extension GL_NV_fragment_shader_barycentric : require
pervertexNV in int id[3];
layout(location = 0) out vec4 color;
layout(location = 1) out vec4 check;
void main() {
    color = vec4(id[0], id[1], id[2], 1);
    // Window positions from the vertices' weights.
    vec3 x = -0.9 + 0.3 * vec3(id[0], id[1], id[2]);
    check = vec4(dot(x, gl_BaryCoordNV) - (gl_FragCoord.x / 128.0 - 1.0), 0, 1, dot(vec3(1), gl_BaryCoordNoPerspNV));
})"}});
    glUseProgram(p);
    for (const bool last : {true, false}) {
        glProvokingVertex(last ? GL_LAST_VERTEX_CONVENTION : GL_FIRST_VERTEX_CONVENTION);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_POINTS, 0, 1);
        std::vector<float> color(256 * 256 * 4), check(color.size());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, 256, 256, GL_RGBA, GL_FLOAT, color.data());
        glReadBuffer(GL_COLOR_ATTACHMENT1);
        glReadPixels(0, 0, 256, 256, GL_RGBA, GL_FLOAT, check.data());
        std::set<Triple> seen, want;
        float worst = 0;
        for (size_t i = 0; i < color.size(); i += 4) {
            if (color[i + 3] == 0) continue;
            seen.insert({static_cast<int>(color[i]), static_cast<int>(color[i + 1]), static_cast<int>(color[i + 2])});
            worst = std::max({worst, std::fabs(check[i]), std::fabs(check[i + 3] - 1)});
        }
        for (int i = 0; i < 4; ++i) want.insert(expectedVertices(GL_TRIANGLE_STRIP, last, i, 6));
        CHECK(seen == want);
        if (seen != want)
            for (const Triple& t : seen) std::fprintf(stderr, "  %s: %d %d %d\n", last ? "last" : "first", t[0], t[1], t[2]);
        CHECK(worst < 0.001f);
    }
    CHECK_GL();
}

// GL_ARB_shader_stencil_export: the reference the test and GL_REPLACE use.
TEST(gpu_shader_stencil_export) {
    gpu::Fixture fixture(16, 16, false, 46);
    CHECK(advertised("GL_ARB_shader_stencil_export"));
    FloatTarget target(8, 8);
    GLuint stencil = 0;
    glGenRenderbuffers(1, &stencil);
    glBindRenderbuffer(GL_RENDERBUFFER, stencil);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 8, 8);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, stencil);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    const GLuint p = linked({{GL_VERTEX_SHADER, "#version 140\nvoid main() { gl_Position = vec4(vec2(gl_VertexID & 1, gl_VertexID >> 1) * 4.0 - 1.0, 0, 1); }"},
                             {GL_FRAGMENT_SHADER, "#version 140\n#extension GL_ARB_shader_stencil_export : require\nout vec4 color;\n"
                                                  "void main() { color = vec4(1); gl_FragStencilRefARB = int(gl_FragCoord.x) * 16 + int(gl_FragCoord.y); }"}});
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glUseProgram(p);
    glClearStencil(7);
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glEnable(GL_STENCIL_TEST);
    glStencilFunc(GL_ALWAYS, 99, 0xff);
    glStencilOp(GL_KEEP, GL_KEEP, GL_REPLACE);
    auto matches = [&](auto want) {
        GLubyte s[64] = {};
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glReadPixels(0, 0, 8, 8, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, s);
        int wrong = 0;
        for (int i = 0; i < 64; ++i) wrong += s[i] != want(i % 8, i / 8);
        return wrong == 0;
    };
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(matches([](int x, int y) { return x * 16 + y; }));
    // The test compares the exported value too: 7 < x * 16 + y fails in the first column.
    glClear(GL_COLOR_BUFFER_BIT | GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_GREATER, 0, 0xff);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(matches([](int x, int y) { return x ? x * 16 + y : 7; }));
    // No colour attachment: the pass is not taken for one whose fragment stage does nothing.
    glDrawBuffer(GL_NONE);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);
    glClear(GL_STENCIL_BUFFER_BIT);
    glStencilFunc(GL_ALWAYS, 0, 0xff);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(matches([](int x, int y) { return x * 16 + y; }));
    CHECK_GL();
    // Without a stencil buffer the shader still draws.
    FloatTarget plain(8, 8);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    float pixel[4] = {};
    glReadPixels(3, 3, 1, 1, GL_RGBA, GL_FLOAT, pixel);
    CHECK_NEAR(pixel[0], 1, 0);
    CHECK_GL();
}

// GL_NV_shader_atomic_float64: sums and exchanges of doubles in buffers and
// shared memory, exact where the doubles are.
TEST(gpu_shader_atomic_float64) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_NV_shader_atomic_float64")) return;
    const GLuint p = linked({{GL_COMPUTE_SHADER, R"(#version 450
#extension GL_NV_shader_atomic_float64 : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { double total; double pair[2]; double last; double groupSum; dvec2 vec; double before[]; } b;
shared double sum;
void main() {
    double x = double(gl_GlobalInvocationID.x) + 0.000000000001lf;
    b.before[gl_GlobalInvocationID.x] = atomicAdd(b.total, 1.0lf);
    atomicAdd(b.pair[gl_GlobalInvocationID.x & 1u], x);
    atomicAdd(b.vec.y, -x);
    atomicExchange(b.last, x);
    if (gl_LocalInvocationIndex == 0u) sum = 0.0lf;
    barrier();
    atomicAdd(sum, x);
    barrier();
    if (gl_LocalInvocationIndex == 0u) atomicAdd(b.groupSum, sum);
})"}});
    // Only an exchange, and no other arithmetic of doubles.
    const GLuint exchange = linked({{GL_COMPUTE_SHADER, R"(#version 450
#extension GL_NV_shader_atomic_float64 : require
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer B { double a; double b; } v;
void main() { v.b = atomicExchange(v.a, v.b); })"}});
    // Only an addition.
    const GLuint addition = linked({{GL_COMPUTE_SHADER, R"(#version 450
#extension GL_NV_shader_atomic_float64 : require
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer B { double a; double b; } v;
void main() { atomicAdd(v.a, v.b); })"}});
    constexpr int kCount = 1024;
    struct Head {
        double total, pair[2], last, groupSum, pad, vec[2];
    } head = {0.5, {0, 0}, -1, 0, 0, {3, 0}};
    static_assert(sizeof(Head) == 64);
    std::vector<uint8_t> data(sizeof(Head) + kCount * 8);
    std::memcpy(data.data(), &head, sizeof(head));
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(data.size()), data.data(), GL_DYNAMIC_COPY);
    glUseProgram(p);
    glDispatchCompute(kCount / 64, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(data.size()), data.data());
    std::memcpy(&head, data.data(), sizeof(head));
    CHECK(head.total == 0.5 + kCount);
    double even = 0, odd = 0;
    for (int i = 0; i < kCount; ++i) (i & 1 ? odd : even) += i + 1e-12;
    CHECK_NEAR(head.pair[0], even, 1e-9);
    CHECK_NEAR(head.pair[1], odd, 1e-9);
    CHECK_NEAR(head.groupSum, even + odd, 1e-9);
    CHECK_NEAR(head.vec[0], 3, 0);
    CHECK_NEAR(head.vec[1], -(even + odd), 1e-9);
    CHECK(head.last >= 0 && head.last < kCount && std::fabs(head.last - std::round(head.last) - 1e-12) < 1e-13);
    std::vector<double> before(kCount);
    std::memcpy(before.data(), data.data() + sizeof(head), kCount * 8);
    std::sort(before.begin(), before.end());
    int wrong = 0;
    for (int i = 0; i < kCount; ++i) wrong += before[static_cast<size_t>(i)] != i + 0.5;
    CHECK_EQ(wrong, 0);  // every invocation saw a different sum
    double two[2] = {1.25, 1e300};
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 16, two);
    glUseProgram(exchange);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 16, two);
    CHECK(two[0] == 1e300 && two[1] == 1.25);
    glUseProgram(addition);
    two[0] = 1e16, two[1] = 3;
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 16, two);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 16, two);
    CHECK(two[0] == 1e16 + 3.0);
    CHECK_GL();
}

// ------------------------------------------------------------ sparse buffers and textures

// Sparse buffers take memory page by page: what is written to committed pages
// is there for the CPU and the GPU, decommitted pages give their memory back,
// and a buffer far larger than the memory there is can be made.
TEST(gpu_sparse_buffer_pages) {
    gpu::Fixture fixture(16, 16, false, 46);
    const GLsizeiptr page = 65536, size = page * 4096;  // 256 MB
    GLuint buffer = 0, plain = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glBufferStorage(GL_SHADER_STORAGE_BUFFER, size, nullptr, GL_SPARSE_STORAGE_BIT_ARB | GL_DYNAMIC_STORAGE_BIT);
    CHECK_GL();
    glBufferPageCommitmentARB(GL_SHADER_STORAGE_BUFFER, page * 4000, page * 2, GL_TRUE);
    std::vector<uint32_t> words(page / 2, 7);  // two pages
    for (size_t i = 0; i < words.size(); ++i) words[i] = static_cast<uint32_t>(i);
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, page * 4000, page * 2, words.data());
    const GLuint program = linked({{GL_COMPUTE_SHADER, R"(#version 430
        layout(local_size_x = 64) in;
        layout(std430, binding = 0) buffer Data { uint words[]; };
        layout(std430, binding = 1) buffer Out { uint sum[]; };
        uniform uint first;
        void main() {
            sum[gl_GlobalInvocationID.x] = words[first + gl_GlobalInvocationID.x * 256u];
            words[first + gl_GlobalInvocationID.x * 256u] += 1000000u;
        })"}});
    glGenBuffers(1, &plain);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, plain);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 128 * 4, nullptr, GL_DYNAMIC_READ);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
    glUseProgram(program);
    glUniform1ui(glGetUniformLocation(program, "first"), static_cast<GLuint>(page * 4000 / 4));
    glDispatchCompute(2, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    uint32_t read[128] = {};
    glGetNamedBufferSubData(plain, 0, sizeof(read), read);
    bool right = true;
    for (uint32_t i = 0; i < 128; ++i) right = right && read[i] == i * 256;
    CHECK(right);
    std::vector<uint32_t> back(words.size());
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, page * 4000, page * 2, back.data());
    right = true;
    for (size_t i = 0; i < back.size(); ++i) right = right && back[i] == words[i] + (i % 256 ? 0 : 1000000);
    CHECK(right);
    // The first page goes; the second keeps its contents.
    glBufferPageCommitmentARB(GL_SHADER_STORAGE_BUFFER, page * 4000, page, GL_FALSE);
    glDispatchCompute(2, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    glGetNamedBufferSubData(plain, 0, sizeof(read), read);
    right = true;
    for (uint32_t i = 64; i < 128; ++i) right = right && read[i] == i * 256 + 1000000;
    CHECK(right);
    // Committed again and written while the GPU may still be at work.
    for (uint32_t round = 1; round <= 20; ++round) {
        glBufferPageCommitmentARB(GL_SHADER_STORAGE_BUFFER, page * 4000, page, GL_TRUE);
        std::vector<uint32_t> fill(page / 4, round);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, page * 4000, page, fill.data());
        glDispatchCompute(1, 1, 1);
        glMemoryBarrier(GL_ALL_BARRIER_BITS);
        glCopyNamedBufferSubData(plain, plain, 0, 256, 4);
        glBufferPageCommitmentARB(GL_SHADER_STORAGE_BUFFER, page * 4000, page, GL_FALSE);
        glGetNamedBufferSubData(plain, 256, 4, read);
        CHECK(read[0] == round);
    }
    glBufferPageCommitmentARB(GL_SHADER_STORAGE_BUFFER, 100, page, GL_TRUE);
    CHECK(glGetError() == GL_INVALID_VALUE);
    if (advertised("GL_ARB_sparse_texture")) {
        // 64 GB of addresses, a page of them in use.
        GLuint huge = 0;
        glGenBuffers(1, &huge);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, huge);
        glBufferStorage(GL_SHADER_STORAGE_BUFFER, GLsizeiptr{64} << 30, nullptr, GL_SPARSE_STORAGE_BIT_ARB | GL_DYNAMIC_STORAGE_BIT);
        CHECK_GL();
        glBufferPageCommitmentARB(GL_SHADER_STORAGE_BUFFER, GLsizeiptr{63} << 30, page, GL_TRUE);
        const uint32_t value = 0x12345678;
        uint32_t got = 0;
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr{63} << 30) + 64, 4, &value);
        glCopyBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_SHADER_STORAGE_BUFFER, (GLsizeiptr{63} << 30) + 64, (GLsizeiptr{63} << 30) + 4096, 4);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr{63} << 30) + 4096, 4, &got);
        CHECK(got == value);
        glDeleteBuffers(1, &huge);
    }
    glDeleteBuffers(1, &buffer);
    glDeleteBuffers(1, &plain);
    CHECK_GL();
}

// A texture, a vertex array and an index buffer out of sparse buffers.
TEST(gpu_sparse_buffer_uses) {
    gpu::Fixture fixture(16, 16, false, 46);
    const GLsizeiptr page = 65536;
    GLuint buffer = 0, vao = 0, texture = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_ARRAY_BUFFER, buffer);
    glBufferStorage(GL_ARRAY_BUFFER, page * 64, nullptr, GL_SPARSE_STORAGE_BIT_ARB | GL_DYNAMIC_STORAGE_BIT);
    glBufferPageCommitmentARB(GL_ARRAY_BUFFER, page * 8, page * 2, GL_TRUE);
    const float corners[] = {-1, -1, 3, -1, -1, 3};
    const uint16_t indices[] = {0, 1, 2};
    const float color[] = {0.2f, 0.4f, 0.6f, 1.0f};
    glBufferSubData(GL_ARRAY_BUFFER, page * 8, sizeof(corners), corners);
    glBufferSubData(GL_ARRAY_BUFFER, page * 8 + 1024, sizeof(indices), indices);
    glBufferSubData(GL_ARRAY_BUFFER, page * 9 + 16, sizeof(color), color);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffer);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, reinterpret_cast<const void*>(page * 8));
    glEnableVertexAttribArray(0);
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_BUFFER, texture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, buffer);
    const GLuint program = linked({{GL_VERTEX_SHADER, "#version 330\nlayout(location = 0) in vec2 p; void main() { gl_Position = vec4(p, 0, 1); }"},
                                  {GL_FRAGMENT_SHADER, "#version 330\nuniform samplerBuffer t; out vec4 c; void main() { c = texelFetch(t, 9 * 4096 + 1); }"}});
    glUseProgram(program);
    glDrawElements(GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(page * 8 + 1024));
    uint8_t p[4] = {};
    glReadPixels(8, 8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, p);
    CHECK(std::abs(p[0] - 51) <= 1 && std::abs(p[1] - 102) <= 1 && std::abs(p[2] - 153) <= 1);
    CHECK_GL();
}

// GL_ARB_sparse_texture: page sizes, limits, errors, and pages that hold what
// is written to them by uploads, draws, clears and image stores.
TEST(gpu_sparse_texture) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_ARB_sparse_texture")) return;
    GLint value = 0;
    glGetIntegerv(GL_MAX_SPARSE_TEXTURE_SIZE_ARB, &value);
    CHECK(value == 16384);
    glGetIntegerv(GL_MAX_SPARSE_3D_TEXTURE_SIZE_ARB, &value);
    CHECK(value == 2048);
    glGetIntegerv(GL_MAX_SPARSE_ARRAY_TEXTURE_LAYERS_ARB, &value);
    CHECK(value == 2048);
    GLboolean full = GL_FALSE;
    glGetBooleanv(GL_SPARSE_TEXTURE_FULL_ARRAY_CUBE_MIPMAPS_ARB, &full);
    CHECK(full == GL_TRUE);
    // The standard page sizes (GL_ARB_sparse_texture2 table 8.X).
    const struct { GLint w, h; std::vector<GLenum> formats; } sizes[] = {
        {256, 256, {GL_R8, GL_R8_SNORM, GL_R8I, GL_R8UI}},
        {256, 128, {GL_R16, GL_R16_SNORM, GL_RG8, GL_RG8_SNORM, GL_RGB565, GL_R16F, GL_R16I, GL_R16UI, GL_RG8I, GL_RG8UI}},
        {128, 128, {GL_RG16, GL_RG16_SNORM, GL_RGBA8, GL_RGBA8_SNORM, GL_RGB10_A2, GL_RGB10_A2UI, GL_RG16F, GL_R32F,
                    GL_R11F_G11F_B10F, GL_RGB9_E5, GL_R32I, GL_R32UI, GL_RG16I, GL_RG16UI, GL_RGBA8I, GL_RGBA8UI}},
        {128, 64, {GL_RGBA16, GL_RGBA16_SNORM, GL_RGBA16F, GL_RG32F, GL_RG32I, GL_RG32UI, GL_RGBA16I, GL_RGBA16UI}},
        {64, 64, {GL_RGBA32F, GL_RGBA32I, GL_RGBA32UI}}};
    for (const auto& size : sizes)
        for (GLenum format : size.formats)
            for (GLenum target : {GL_TEXTURE_2D, GL_TEXTURE_2D_ARRAY, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_RECTANGLE}) {
                GLint count = 0, x = 0, y = 0, z = 0;
                glGetInternalformativ(target, format, GL_NUM_VIRTUAL_PAGE_SIZES_ARB, 1, &count);
                glGetInternalformativ(target, format, GL_VIRTUAL_PAGE_SIZE_X_ARB, 1, &x);
                glGetInternalformativ(target, format, GL_VIRTUAL_PAGE_SIZE_Y_ARB, 1, &y);
                glGetInternalformativ(target, format, GL_VIRTUAL_PAGE_SIZE_Z_ARB, 1, &z);
                const bool right = count == 1 && x == size.w && y == size.h && z == 1;
                if (!right) std::fprintf(stderr, "  format 0x%x target 0x%x: %d sizes, %dx%dx%d\n", format, target, count, x, y, z);
                CHECK(right);
            }
    glGetInternalformativ(GL_TEXTURE_2D, GL_RGB8, GL_NUM_VIRTUAL_PAGE_SIZES_ARB, 1, &value);
    CHECK(value == 0);
    CHECK_GL();

    // 1000 x 700 texels, seven pages... of which some get memory.
    GLuint texture = 0, fbo = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 0, 0, 0, 128, 128, 1, GL_TRUE);
    CHECK(glGetError() == GL_INVALID_OPERATION);  // not sparse
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
    glTexParameteri(GL_TEXTURE_2D, GL_VIRTUAL_PAGE_SIZE_INDEX_ARB, 1);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1024, 1024);
    CHECK(glGetError() == GL_INVALID_OPERATION);  // there is one page size
    glTexParameteri(GL_TEXTURE_2D, GL_VIRTUAL_PAGE_SIZE_INDEX_ARB, 0);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB8, 1024, 1024);
    CHECK(glGetError() == GL_INVALID_OPERATION);  // and none for this format
    glTexStorage2D(GL_TEXTURE_2D, 10, GL_RGBA8, 1000, 700);
    CHECK_GL();
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_FALSE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, &value);
    CHECK(value == GL_TRUE);
    GLint levels = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_NUM_SPARSE_LEVELS_ARB, &levels);
    CHECK(levels >= 3 && levels < 10);  // 250 x 175 is still larger than a page
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 64, 0, 0, 128, 128, 1, GL_TRUE);
    CHECK(glGetError() == GL_INVALID_VALUE);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 0, 0, 0, 100, 128, 1, GL_TRUE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 896, 0, 0, 128, 128, 1, GL_TRUE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 896, 640, 0, 104, 60, 1, GL_TRUE);  // to the edges
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 128, 128, 0, 256, 128, 1, GL_TRUE);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 0, 0, 0, 384, 256, 1, GL_TRUE);  // some of them are already
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 0, 0, 0, 128, 256, 1, GL_FALSE);
    glTexPageCommitmentARB(GL_TEXTURE_2D, levels, 0, 0, 0, std::max(1, 1000 >> levels), std::max(1, 700 >> levels), 1, GL_TRUE);
    CHECK_GL();
    const auto committed = [](int x, int y) { return (x >= 128 && x < 384 && y < 256) || (x >= 896 && y >= 640); };
    std::vector<uint32_t> texels(1000 * 700), back(1000 * 700);
    for (size_t i = 0; i < texels.size(); ++i) texels[i] = static_cast<uint32_t>(i) | 0xff000000;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1000, 700, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    const auto check = [&](const std::vector<uint32_t>& expected) {
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
        size_t wrong = 0;
        for (int y = 0; y < 700; ++y)
            for (int x = 0; x < 1000; ++x) wrong += back[y * 1000 + x] != (committed(x, y) ? expected[y * 1000 + x] : 0);
        return wrong;
    };
    CHECK(check(texels) == 0u);
    for (GLint level = levels; level < 10; ++level) {  // the tail
        const int w = std::max(1, 1000 >> level), h = std::max(1, 700 >> level);
        std::vector<uint32_t> small(static_cast<size_t>(w * h), 0x01020304u * static_cast<uint32_t>(level - levels + 1)), got(small.size());
        glTexSubImage2D(GL_TEXTURE_2D, level, 0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, small.data());
        glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        CHECK(small == got);
    }
    // Clears and draws reach the committed pages, blended on what they hold.
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, 1000, 700);
    glClearColor(0.2f, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLuint draw = linked({{GL_VERTEX_SHADER, "#version 330\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3 : -1, gl_VertexID == 2 ? 3 : -1, 0, 1); }"},
                                  {GL_FRAGMENT_SHADER, "#version 330\nout vec4 c; void main() { c = vec4(0, 0.4, 0, 0); }"}});
    glUseProgram(draw);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK(check(std::vector<uint32_t>(texels.size(), 0xff006633u)) == 0u);
    // An image store and an atomic operation.
    GLuint atomics = 0;
    glGenTextures(1, &atomics);
    glBindTexture(GL_TEXTURE_2D, atomics);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 256, 128);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 128, 0, 0, 128, 128, 1, GL_TRUE);
    const GLuint zero = 0;
    glClearTexImage(atomics, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
    const GLuint compute = linked({{GL_COMPUTE_SHADER, R"(#version 450
        #extension GL_ARB_sparse_texture2 : require  // what makes them 0 without memory
        layout(local_size_x = 8, local_size_y = 8) in;
        layout(r32ui, binding = 0) uniform uimage2D image;
        void main() {
            for (uint i = 0u; i < 3u; ++i) imageAtomicAdd(image, ivec2(gl_GlobalInvocationID.xy), gl_GlobalInvocationID.x);
        })"}});
    glUseProgram(compute);
    glBindImageTexture(0, atomics, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
    glDispatchCompute(32, 16, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    std::vector<uint32_t> counts(256 * 128);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, counts.data());
    size_t wrong = 0;
    for (uint32_t i = 0; i < counts.size(); ++i) wrong += counts[i] != (i % 256 < 128 ? 0 : i % 256 * 3);
    CHECK(wrong == 0u);
    CHECK_GL();
}

// GL_ARB_sparse_texture2 and GL_ARB_sparse_texture_clamp: every lookup with a
// residency code, where the texture has memory and where it has none.
TEST(gpu_sparse_texture_lookups) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_ARB_sparse_texture2")) return;
    CHECK(advertised("GL_ARB_sparse_texture_clamp"));
    FloatTarget target(1, 1);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    // In each case p is 0.25 (memory) or 0.75 (none) and i the texel there.
    struct Case { GLenum target; const char* uniform; const char* code; };
    const Case cases[] = {
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureARB(s, vec2(p), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureARB(s, vec2(p), t, 0.5);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureLodARB(s, vec2(p), 0, t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureOffsetARB(s, vec2(p), ivec2(1, -1), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureLodOffsetARB(s, vec2(p), 0, ivec2(1), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGradARB(s, vec2(p), vec2(0.001), vec2(0.001), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGradOffsetARB(s, vec2(p), vec2(0.001), vec2(0.001), ivec2(2), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTexelFetchARB(s, ivec2(i), 0, t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTexelFetchOffsetARB(s, ivec2(i), 0, ivec2(1), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGatherARB(s, vec2(p), t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGatherARB(s, vec2(p), t, 1);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGatherOffsetARB(s, vec2(p), ivec2(1), t);"},
        {GL_TEXTURE_2D, "sampler2D", "const ivec2 o[4] = ivec2[4](ivec2(0), ivec2(1), ivec2(2), ivec2(3)); c = sparseTextureGatherOffsetsARB(s, vec2(p), o, t, 2);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureClampARB(s, vec2(p), 0.0, t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureClampARB(s, vec2(p), 0.0, t, 0.5);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureOffsetClampARB(s, vec2(p), ivec2(1), 0.0, t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGradClampARB(s, vec2(p), vec2(0.001), vec2(0.001), 0.0, t);"},
        {GL_TEXTURE_2D, "sampler2D", "c = sparseTextureGradOffsetClampARB(s, vec2(p), vec2(0.001), vec2(0.001), ivec2(1), 0.0, t);"},
        {GL_TEXTURE_2D, "layout(rgba8) image2D", "c = sparseImageLoadARB(s, ivec2(i), t);"},
        {GL_TEXTURE_RECTANGLE, "sampler2DRect", "c = sparseTextureARB(s, vec2(i) + 0.5, t);"},
        {GL_TEXTURE_RECTANGLE, "sampler2DRect", "c = sparseTexelFetchARB(s, ivec2(i), t);"},
        {GL_TEXTURE_RECTANGLE, "sampler2DRect", "c = sparseTextureGatherARB(s, vec2(i), t);"},
        {GL_TEXTURE_2D_ARRAY, "sampler2DArray", "c = sparseTextureARB(s, vec3(p, p, 1), t);"},
        {GL_TEXTURE_2D_ARRAY, "sampler2DArray", "c = sparseTextureGradARB(s, vec3(p, p, 1), vec2(0.001), vec2(0.001), t);"},
        {GL_TEXTURE_2D_ARRAY, "sampler2DArray", "c = sparseTexelFetchARB(s, ivec3(i, i, 1), 0, t);"},
        {GL_TEXTURE_2D_ARRAY, "sampler2DArray", "c = sparseTextureGatherARB(s, vec3(p, p, 1), t);"},
        {GL_TEXTURE_2D_ARRAY, "sampler2DArray", "c = sparseTextureClampARB(s, vec3(p, p, 1), 0.0, t);"},
        {GL_TEXTURE_2D_ARRAY, "layout(rgba8) image2DArray", "c = sparseImageLoadARB(s, ivec3(i, i, 1), t);"},
        {GL_TEXTURE_CUBE_MAP, "samplerCube", "c = sparseTextureARB(s, vec3(1, 1 - 2 * p, 1 - 2 * p), t);"},
        {GL_TEXTURE_CUBE_MAP, "samplerCube", "c = sparseTextureGradARB(s, vec3(1, 1 - 2 * p, 1 - 2 * p), vec3(0.001), vec3(0.001), t);"},
        {GL_TEXTURE_CUBE_MAP, "samplerCube", "c = sparseTextureGatherARB(s, vec3(1, 1 - 2 * p, 1 - 2 * p), t);"},
        {GL_TEXTURE_CUBE_MAP, "samplerCube", "c = sparseTextureClampARB(s, vec3(1, 1 - 2 * p, 1 - 2 * p), 0.0, t);"},
        {GL_TEXTURE_CUBE_MAP, "layout(rgba8) imageCube", "c = sparseImageLoadARB(s, ivec3(i, i, 0), t);"},
        {GL_TEXTURE_CUBE_MAP_ARRAY, "samplerCubeArray", "c = sparseTextureARB(s, vec4(1, 1 - 2 * p, 1 - 2 * p, 1), t);"},
        {GL_TEXTURE_CUBE_MAP_ARRAY, "samplerCubeArray", "c = sparseTextureClampARB(s, vec4(1, 1 - 2 * p, 1 - 2 * p, 1), 0.0, t);"},
        {GL_TEXTURE_3D, "sampler3D", "c = sparseTextureARB(s, vec3(p, p, 0.1), t);"},
        {GL_TEXTURE_3D, "sampler3D", "c = sparseTextureLodOffsetARB(s, vec3(p, p, 0.1), 0, ivec3(1), t);"},
        {GL_TEXTURE_3D, "sampler3D", "c = sparseTexelFetchARB(s, ivec3(i, i, 1), 0, t);"},
        {GL_TEXTURE_3D, "sampler3D", "c = sparseTextureClampARB(s, vec3(p, p, 0.1), 0.0, t);"},
        {GL_TEXTURE_3D, "layout(rgba8) image3D", "c = sparseImageLoadARB(s, ivec3(i, i, 1), t);"},
        {GL_TEXTURE_2D_MULTISAMPLE, "sampler2DMS", "c = sparseTexelFetchARB(s, ivec2(i), 3, t);"},
        {GL_TEXTURE_2D_MULTISAMPLE_ARRAY, "sampler2DMSArray", "c = sparseTexelFetchARB(s, ivec3(i, i, 1), 3, t);"},
        // Depth comparisons with 0.5 of depths of 1: `less` passes.
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "float d; c = sparseTextureARB(s, vec3(p, p, 0.5), d); t = vec4(d);"},
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "float d; c = sparseTextureLodARB(s, vec3(p, p, 0.5), 0, d); t = vec4(d);"},
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "float d; c = sparseTextureOffsetARB(s, vec3(p, p, 0.5), ivec2(1), d); t = vec4(d);"},
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "float d; c = sparseTextureGradARB(s, vec3(p, p, 0.5), vec2(0.001), vec2(0.001), d); t = vec4(d);"},
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "float d; c = sparseTextureClampARB(s, vec3(p, p, 0.5), 0.0, d); t = vec4(d);"},
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "c = sparseTextureGatherARB(s, vec2(p), 0.5, t);"},
        {GL_DEPTH_COMPONENT, "sampler2DShadow", "const ivec2 o[4] = ivec2[4](ivec2(0), ivec2(1), ivec2(2), ivec2(3)); c = sparseTextureGatherOffsetsARB(s, vec2(p), 0.5, o, t);"},
    };
    for (const Case& test : cases) {
        const bool depth = test.target == GL_DEPTH_COMPONENT;
        const GLenum binding = depth ? GL_TEXTURE_2D : test.target;
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(binding, texture);
        glTexParameteri(binding, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        const GLenum format = depth ? GL_DEPTH_COMPONENT32F : GL_RGBA8;
        if (test.target == GL_TEXTURE_2D_ARRAY || test.target == GL_TEXTURE_3D) glTexStorage3D(binding, 1, format, 256, 256, 2);
        else if (test.target == GL_TEXTURE_CUBE_MAP_ARRAY) glTexStorage3D(binding, 1, format, 256, 256, 12);
        else if (test.target == GL_TEXTURE_2D_MULTISAMPLE) glTexStorage2DMultisample(binding, 4, format, 256, 256, GL_TRUE);
        else if (test.target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY) glTexStorage3DMultisample(binding, 4, format, 256, 256, 2, GL_TRUE);
        else glTexStorage2D(binding, 1, format, 256, 256);
        const bool multisample = test.target == GL_TEXTURE_2D_MULTISAMPLE || test.target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY;
        const int layers = test.target == GL_TEXTURE_CUBE_MAP ? 6 : test.target == GL_TEXTURE_CUBE_MAP_ARRAY ? 12
                         : test.target == GL_TEXTURE_2D_ARRAY || test.target == GL_TEXTURE_3D ||
                           test.target == GL_TEXTURE_2D_MULTISAMPLE_ARRAY ? 2 : 1;
        glTexPageCommitmentARB(binding, 0, 0, 0, 0, 128, 128, layers, GL_TRUE);
        if (!multisample) {  // (these have no sampler state)
            glTexParameteri(binding, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(binding, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        }
        if (depth) {
            glTexParameteri(binding, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
            glTexParameteri(binding, GL_TEXTURE_COMPARE_FUNC, GL_LESS);
        }
        const GLfloat ones[4] = {1, 1, 1, 1};
        glClearTexImage(texture, 0, depth ? GL_DEPTH_COMPONENT : GL_RGBA, GL_FLOAT, ones);
        CHECK_GL();
        const std::string uniform = test.uniform;
        const size_t space = uniform.find(' ');
        const bool image = space != std::string::npos;
        const std::string declaration = image ? uniform.substr(0, space) + " readonly uniform " + uniform.substr(space) : "uniform " + uniform;
        const std::string fragment = "#version 450\n#extension GL_ARB_sparse_texture2 : require\n"
                                                            "#extension GL_ARB_sparse_texture_clamp : require\n" + declaration +
                                                            " s;\nlayout(location = 1) uniform float p;\nlayout(location = 2) uniform int i;\nout vec4 color;\n"
                                                            "void main() {\n    int c = 0;\n    vec4 t = vec4(-1);\n    " + test.code +
                                                            "\n    color = vec4(sparseTexelsResidentARB(c) ? 1 : 0, t.r, t.a, p + i);\n}\n";
        const GLuint program = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, fragment.c_str()}});
        CHECK(program != 0);
        if (!program) {
            std::fprintf(stderr, "  %s: %s\n", test.uniform, test.code);
            continue;
        }
        glUseProgram(program);
        if (image) glBindImageTexture(0, texture, 0, GL_TRUE, 0, GL_READ_ONLY, GL_RGBA8);
        for (const bool memory : {true, false}) {
            glUniform1f(1, memory ? 0.25f : 0.75f);
            glUniform1i(2, memory ? 64 : 192);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            GLfloat got[4] = {};
            glReadPixels(0, 0, 1, 1, GL_RGBA, GL_FLOAT, got);
            const GLfloat expected = memory ? 1.0f : 0.0f;
            const bool right = got[0] == expected && got[1] == expected && got[2] == expected;
            if (!right) std::fprintf(stderr, "  %s: %s: %g %g %g, not %g\n", test.uniform, test.code, got[0], got[1], got[2], expected);
            CHECK(right);
        }
        CHECK_GL();
        glDeleteProgram(program);
        glDeleteTextures(1, &texture);
    }
}

// Residency across whole textures: every page of every level, in formats of
// each page size, a linear filter across a page's edge, and an LOD clamp
// that keeps a lookup off levels without memory.
TEST(gpu_sparse_texture_residency) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_ARB_sparse_texture2")) return;
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    FloatTarget target(32, 32);
    const GLuint program = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 450
        #extension GL_ARB_sparse_texture2 : require
        uniform sampler2DArray s;
        layout(location = 1) uniform ivec4 at;  // texels between lookups, the layer, the level
        out vec4 c;
        void main() {
            vec4 t;
            const ivec2 p = ivec2(gl_FragCoord.xy) * at.xy + at.xy / 2;
            c = any(greaterThanEqual(p, textureSize(s, at.w).xy)) ? vec4(-1)
                : vec4(sparseTexelsResidentARB(sparseTexelFetchARB(s, ivec3(p, at.z), at.w, t)) ? 1 : 0, t.r, 0, 0);
        })"}});
    glUseProgram(program);
    for (const GLenum format : {GL_R8, GL_RG8, GL_RGBA8, GL_RGBA16F, GL_RGBA32F, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT,
                                GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, GL_DEPTH_COMPONENT16, GL_DEPTH_COMPONENT32F}) {
        // Of the last four, only the residency codes are checked.
        const bool color = format != GL_COMPRESSED_RGBA_S3TC_DXT1_EXT && format != GL_COMPRESSED_RGBA_S3TC_DXT5_EXT &&
                           format != GL_DEPTH_COMPONENT16 && format != GL_DEPTH_COMPONENT32F;
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D_ARRAY, texture);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        glTexStorage3D(GL_TEXTURE_2D_ARRAY, 11, format, 1024, 512, 2);
        GLint levels = 0, pw = 1, ph = 1;
        glGetTexParameteriv(GL_TEXTURE_2D_ARRAY, GL_NUM_SPARSE_LEVELS_ARB, &levels);
        glGetInternalformativ(GL_TEXTURE_2D_ARRAY, format, GL_VIRTUAL_PAGE_SIZE_X_ARB, 1, &pw);
        glGetInternalformativ(GL_TEXTURE_2D_ARRAY, format, GL_VIRTUAL_PAGE_SIZE_Y_ARB, 1, &ph);
        const auto committed = [&](int level, int layer, int x, int y) { return (x / pw * 5 + y / ph * 3 + level + layer * 2) % 4 < 2; };
        const GLfloat ones[4] = {1, 1, 1, 1};
        for (int level = 0; level < levels; ++level) {
            for (int layer = 0; layer < 2; ++layer)
                for (int y = 0; y < 512 >> level; y += ph)
                    for (int x = 0; x < 1024 >> level; x += pw)
                        if (committed(level, layer, x, y))
                            glTexPageCommitmentARB(GL_TEXTURE_2D_ARRAY, level, x, y, layer, std::min(pw, (1024 >> level) - x),
                                                   std::min(ph, (512 >> level) - y), 1, GL_TRUE);
            if (color) glClearTexImage(texture, level, GL_RGBA, GL_FLOAT, ones);
        }
        CHECK_GL();
        for (int level = 0; level < levels; ++level)
            for (int layer = 0; layer < 2; ++layer) {
                const int step = 32 >> std::min(level, 5);
                glUniform4i(1, step, step, layer, level);
                glDrawArrays(GL_TRIANGLES, 0, 3);
                std::vector<GLfloat> got(32 * 32 * 4);
                glReadPixels(0, 0, 32, 32, GL_RGBA, GL_FLOAT, got.data());
                int wrong = 0;
                for (int i = 0; i < 32 * 32; ++i) {
                    const int x = i % 32 * step + step / 2, y = i / 32 * step + step / 2;
                    const GLfloat want = y >= 512 >> level ? -1.0f : committed(level, layer, x, y) ? 1.0f : 0.0f;
                    wrong += got[static_cast<size_t>(i) * 4] != want || (color && got[static_cast<size_t>(i) * 4 + 1] != want);
                }
                if (wrong) std::fprintf(stderr, "  format 0x%x level %d layer %d: %d of 1024 wrong\n", format, level, layer, wrong);
                CHECK(wrong == 0);
            }
        CHECK_GL();
        glDeleteTextures(1, &texture);
    }
    GLuint texture = 0;  // level 0's left half and level 1
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
    glTexStorage2D(GL_TEXTURE_2D, 2, GL_RGBA8, 512, 512);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 0, 0, 0, 256, 512, 1, GL_TRUE);
    glTexPageCommitmentARB(GL_TEXTURE_2D, 1, 0, 0, 0, 256, 256, 1, GL_TRUE);
    const GLfloat first[4] = {1, 0, 0, 1}, second[4] = {0, 1, 0, 1};
    glClearTexImage(texture, 0, GL_RGBA, GL_FLOAT, first);
    glClearTexImage(texture, 1, GL_RGBA, GL_FLOAT, second);
    const GLuint sampled = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 450
        #extension GL_ARB_sparse_texture2 : require
        #extension GL_ARB_sparse_texture_clamp : require
        uniform sampler2D s;
        layout(location = 1) uniform vec4 at;
        out vec4 c;
        void main() {
            vec4 t, u;
            const int code = sparseTextureGradClampARB(s, at.xy, vec2(0), vec2(0), at.z, t);
            u = textureGradClampARB(s, at.xy, vec2(0), vec2(0), at.z);
            c = vec4(sparseTexelsResidentARB(code) ? 1 : 0, t.rg, t == u);
        })"}});
    glUseProgram(sampled);
    const struct { float x, clamp; GLenum filter; std::initializer_list<float> want; } lookups[] = {
        {0.25f, 0, GL_LINEAR, {1, 1, 0, 1}},
        {0.5f, 0, GL_LINEAR, {0, 0.5f, 0, 1}},     // half of the texels
        {0.75f, 0, GL_LINEAR, {0, 0, 0, 1}},
        {0.75f, 1, GL_LINEAR, {1, 0, 1, 1}},       // level 1 has memory everywhere
        {0.5f - 0.25f / 512, 0, GL_NEAREST, {1, 1, 0, 1}},
        {0.5f + 0.25f / 512, 0, GL_NEAREST, {0, 0, 0, 1}}};
    for (const auto& lookup : lookups) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, static_cast<GLint>(lookup.filter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, lookup.filter == GL_LINEAR ? GL_LINEAR_MIPMAP_NEAREST : GL_NEAREST_MIPMAP_NEAREST);
        glUniform4f(1, lookup.x, 0.3f, lookup.clamp, 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        checkNear(target.pixel(0, 0), lookup.want);
    }
    CHECK_GL();
}

// Lookups before, between and after commitments of single pages, and pages of
// a color and a depth texture committed in turn (which once stopped the queue
// that maps them, and every command buffer after it).
TEST(gpu_sparse_texture_residency_order) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_ARB_sparse_texture2")) return;
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    FloatTarget target(4, 4);
    const GLuint program = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 450
        #extension GL_ARB_sparse_texture2 : require
        uniform sampler2D s;
        out vec4 c;
        void main() {
            vec4 t;
            const int code = sparseTexelFetchARB(s, ivec2(gl_FragCoord.xy) * 128, 0, t);
            c = vec4(sparseTexelsResidentARB(code) ? 1 : 0, t.r, 0, 0);
        })"}});
    glUseProgram(program);
    GLuint depth = 0;
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, 512, 512);
    for (int n = 0; n < 8; ++n) {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 512, 512);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (n % 2) glFinish();
        uint32_t pages = 0;
        const auto commit = [&](int page, bool on) {
            glTexPageCommitmentARB(GL_TEXTURE_2D, 0, page % 4 * 128, page / 4 * 128, 0, 128, 128, 1, on);
            pages = on ? pages | 1u << page : pages & ~(1u << page);
        };
        const auto check = [&] {
            const GLfloat ones[4] = {1, 1, 1, 1};
            glClearTexImage(texture, 0, GL_RGBA, GL_FLOAT, ones);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            std::vector<GLfloat> got(4 * 4 * 4);
            glReadPixels(0, 0, 4, 4, GL_RGBA, GL_FLOAT, got.data());
            uint32_t resident = 0, written = 0;
            for (size_t i = 0; i < 16; ++i) {
                resident |= got[i * 4] == 1.0f ? 1u << i : 0;
                written |= got[i * 4 + 1] == 1.0f ? 1u << i : 0;
            }
            CHECK(resident == pages);
            CHECK(written == pages);
        };
        for (int i = 0; i < 8; ++i) {
            commit((i * 5 + n) % 16, true);
            glBindTexture(GL_TEXTURE_2D, depth);
            glTexPageCommitmentARB(GL_TEXTURE_2D, 0, i % 4 * 128, i / 4 * 128, 0, 128, 128, 1, n % 2 == 0);
            glBindTexture(GL_TEXTURE_2D, texture);
        }
        check();
        for (int i = 0; i < 4; ++i) commit((i * 5 + n) % 16, false);
        commit((n + 1) % 16, true);
        check();
        CHECK_GL();
        glDeleteTextures(1, &texture);
    }
    glDeleteTextures(1, &depth);
}

// Residency of every page of multisample textures.
TEST(gpu_sparse_texture_residency_multisample) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_ARB_sparse_texture2")) return;
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    FloatTarget target(32, 32);
    const GLuint program = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 450
        #extension GL_ARB_sparse_texture2 : require
        uniform sampler2DMS s;
        layout(location = 1) uniform int last;
        out vec4 c;
        void main() {
            vec4 t, u;
            const ivec2 p = ivec2(gl_FragCoord.xy) * 16 + 8;
            const int a = sparseTexelFetchARB(s, p, 0, t), b = sparseTexelFetchARB(s, p, last, u);
            c = vec4(sparseTexelsResidentARB(a) ? 1 : 0, sparseTexelsResidentARB(b) ? 1 : 0, t.r, u.r);
        })"}});
    glUseProgram(program);
    for (const GLenum format : {GL_R8, GL_RG8, GL_RGBA8, GL_RGBA16F})
        for (const GLint samples : {2, 4}) {
            GLuint texture = 0, fbo = 0;
            GLint pw = 0, ph = 0, drawn = 0;
            glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawn);
            glGenTextures(1, &texture);
            glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, texture);
            glTexParameteri(GL_TEXTURE_2D_MULTISAMPLE, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
            glTexStorage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, samples, format, 512, 512, GL_TRUE);
            glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE, format, GL_VIRTUAL_PAGE_SIZE_X_ARB, 1, &pw);
            glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE, format, GL_VIRTUAL_PAGE_SIZE_Y_ARB, 1, &ph);
            CHECK(pw > 0 && ph > 0);
            if (pw <= 0 || ph <= 0) return;
            const auto committed = [&](int x, int y) { return (x / pw * 5 + y / ph * 3) % 4 < 2; };
            for (int y = 0; y < 512; y += ph)
                for (int x = 0; x < 512; x += pw)
                    if (committed(x, y)) glTexPageCommitmentARB(GL_TEXTURE_2D_MULTISAMPLE, 0, x, y, 0, pw, ph, 1, GL_TRUE);
            glGenFramebuffers(1, &fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, texture, 0);
            glClearColor(1, 1, 1, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(drawn));
            glUniform1i(1, samples - 1);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            std::vector<GLfloat> got(32 * 32 * 4);
            glReadPixels(0, 0, 32, 32, GL_RGBA, GL_FLOAT, got.data());
            int wrong = 0;
            for (int i = 0; i < 32 * 32; ++i)
                for (int c = 0; c < 4; ++c)
                    wrong += got[static_cast<size_t>(i * 4 + c)] != (committed(i % 32 * 16 + 8, i / 32 * 16 + 8) ? 1.0f : 0.0f);
            if (wrong) std::fprintf(stderr, "  format 0x%x, %d samples: %d of 4096 wrong\n", format, samples, wrong);
            CHECK(wrong == 0);
            CHECK_GL();
            glDeleteFramebuffers(1, &fbo);
            glDeleteTextures(1, &texture);
        }
}

// Arrays, cube maps, 3D and multisample textures, depth and S3TC formats,
// and commitment through a view.
TEST(gpu_sparse_texture_targets) {
    gpu::Fixture fixture(16, 16, false, 46);
    if (!advertised("GL_ARB_sparse_texture")) return;
    for (const GLenum target : {GL_TEXTURE_2D_ARRAY, GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_ARRAY, GL_TEXTURE_3D}) {
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(target, texture);
        glTexParameteri(target, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        const int planes = target == GL_TEXTURE_CUBE_MAP ? 6 : target == GL_TEXTURE_CUBE_MAP_ARRAY ? 12 : 8;
        if (target == GL_TEXTURE_CUBE_MAP) glTexStorage2D(target, 9, GL_RGBA8, 256, 256);
        else glTexStorage3D(target, 9, GL_RGBA8, 256, 256, planes);
        CHECK_GL();
        GLint levels = 0;
        glGetTexParameteriv(target, GL_NUM_SPARSE_LEVELS_ARB, &levels);
        CHECK(levels >= 2);
        glTexPageCommitmentARB(target, 0, 128, 0, 2, 128, 128, 3, GL_TRUE);
        const int tailPlanes = target == GL_TEXTURE_3D ? std::max(1, planes >> levels) : planes;
        glTexPageCommitmentARB(target, levels, 0, 0, 0, 256 >> levels, 256 >> levels, tailPlanes, GL_TRUE);
        CHECK_GL();
        const auto colorOf = [](int level, int z) { return 0xff000000u | static_cast<uint32_t>(level << 8 | (z + 1)); };
        for (int level : {0, levels, 8})
            for (int z = 0; z < (target == GL_TEXTURE_3D ? std::max(1, planes >> level) : planes); ++z) {
                const int size = 256 >> level;
                std::vector<uint32_t> texels(static_cast<size_t>(size * size), colorOf(level, z));
                glTextureSubImage3D(texture, level, 0, 0, z, size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
            }
        for (int level : {0, levels, 8})
            for (int z = 0; z < (target == GL_TEXTURE_3D ? std::max(1, planes >> level) : planes); ++z) {
                const int size = 256 >> level;
                std::vector<uint32_t> texels(static_cast<size_t>(size * size));
                glGetTextureSubImage(texture, level, 0, 0, z, size, size, 1, GL_RGBA, GL_UNSIGNED_BYTE, size * size * 4, texels.data());
                size_t wrong = 0;
                for (int i = 0; i < size * size; ++i) {
                    const bool has = level || (i % size >= 128 && i / size < 128 && z >= 2 && z < 5);
                    wrong += texels[static_cast<size_t>(i)] != (has ? colorOf(level, z) : 0);
                }
                if (wrong) std::fprintf(stderr, "  target 0x%x level %d plane %d: %zu texels\n", target, level, z, wrong);
                CHECK(wrong == 0u);
            }
        CHECK_GL();
        if (target == GL_TEXTURE_2D_ARRAY) {
            // Layers 5 and 6, levels 1 and up, as RGBA8UI.
            GLuint view = 0;
            glGenTextures(1, &view);
            glTextureView(view, GL_TEXTURE_2D_ARRAY, texture, GL_RGBA8UI, 1, 3, 5, 2);
            GLint value = 0;
            glBindTexture(GL_TEXTURE_2D_ARRAY, view);
            glGetTexParameteriv(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_SPARSE_ARB, &value);
            CHECK(value == GL_TRUE);
            glGetTexParameteriv(GL_TEXTURE_2D_ARRAY, GL_NUM_SPARSE_LEVELS_ARB, &value);
            CHECK(value == levels - 1);
            glTexturePageCommitmentEXT(view, 0, 0, 0, 1, 128, 128, 1, GL_TRUE);
            CHECK_GL();
            const uint8_t texel[4] = {1, 2, 3, 4};
            for (int layer = 0; layer < planes; ++layer)
                glClearTexSubImage(texture, 1, 0, 0, layer, 128, 128, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
            for (int layer = 0; layer < planes; ++layer) {
                uint32_t got = 1;
                glGetTextureSubImage(texture, 1, 60, 60, layer, 1, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, 4, &got);
                CHECK(got == (layer == 6 ? 0x04030201u : 0u));
            }
            glDeleteTextures(1, &view);
        }
        glDeleteTextures(1, &texture);
    }
    {  // multisample: clear two pages of four, and resolve
        GLuint texture = 0, fbo = 0, plain = 0, plainFbo = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, texture);
        glTexParameteri(GL_TEXTURE_2D_MULTISAMPLE, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        glTexStorage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGBA8, 256, 128, GL_TRUE);
        GLint x = 0, y = 0;
        glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE, GL_RGBA8, GL_VIRTUAL_PAGE_SIZE_X_ARB, 1, &x);
        glGetInternalformativ(GL_TEXTURE_2D_MULTISAMPLE, GL_RGBA8, GL_VIRTUAL_PAGE_SIZE_Y_ARB, 1, &y);
        CHECK(x == 128 && y == 64);
        glTexPageCommitmentARB(GL_TEXTURE_2D_MULTISAMPLE, 0, 128, 0, 0, 128, 64, 1, GL_TRUE);
        glGenFramebuffers(1, &fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, texture, 0);
        glClearColor(1, 1, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glGenTextures(1, &plain);
        glBindTexture(GL_TEXTURE_2D, plain);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 256, 128);
        glGenFramebuffers(1, &plainFbo);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, plainFbo);
        glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, plain, 0);
        glBlitFramebuffer(0, 0, 256, 128, 0, 0, 256, 128, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        std::vector<uint32_t> texels(256 * 128);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        size_t wrong = 0;
        for (int i = 0; i < 256 * 128; ++i) wrong += texels[static_cast<size_t>(i)] != (i % 256 >= 128 && i / 256 < 64 ? ~0u : 0u);
        CHECK(wrong == 0u);
        CHECK_GL();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    {  // RGB565: uncommitted texels are black, with an alpha of one
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGB565, 512, 128);
        glTexPageCommitmentARB(GL_TEXTURE_2D, 0, 256, 0, 0, 256, 128, 1, GL_TRUE);
        std::vector<uint16_t> red(512 * 128, 0xf800);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 512, 128, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, red.data());
        const GLuint program = linked({{GL_VERTEX_SHADER, kFullScreen}, {GL_FRAGMENT_SHADER, R"(#version 330
            uniform sampler2D t; out vec4 c; void main() { c = texelFetch(t, ivec2(gl_FragCoord.xy) * 60, 0); })"}});
        FloatTarget target(8, 2);
        glBindTexture(GL_TEXTURE_2D, texture);
        glUseProgram(program);
        drawFullScreen();
        checkNear(target.pixel(0, 0), {0, 0, 0, 1});
        checkNear(target.pixel(7, 1), {1, 0, 0, 1});
        CHECK_GL();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    for (GLenum format : {GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT16, GL_COMPRESSED_RGBA_S3TC_DXT5_EXT}) {
        GLint count = 0, x = 0, y = 0;
        glGetInternalformativ(GL_TEXTURE_2D, format, GL_NUM_VIRTUAL_PAGE_SIZES_ARB, 1, &count);
        if (!count) continue;
        glGetInternalformativ(GL_TEXTURE_2D, format, GL_VIRTUAL_PAGE_SIZE_X_ARB, 1, &x);
        glGetInternalformativ(GL_TEXTURE_2D, format, GL_VIRTUAL_PAGE_SIZE_Y_ARB, 1, &y);
        GLuint texture = 0;
        glGenTextures(1, &texture);
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SPARSE_ARB, GL_TRUE);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, x * 2, y);
        glTexPageCommitmentARB(GL_TEXTURE_2D, 0, x, 0, 0, x, y, 1, GL_TRUE);
        CHECK_GL();
        if (format == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT) {
            std::vector<uint8_t> blocks(static_cast<size_t>(x * 2 * y), 0x5a), back(blocks.size());
            glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x * 2, y, format, static_cast<GLsizei>(blocks.size()), blocks.data());
            glGetCompressedTexImage(GL_TEXTURE_2D, 0, back.data());
            size_t wrong = 0;
            for (size_t i = 0; i < back.size(); ++i) wrong += back[i] != (i % static_cast<size_t>(x * 8) >= static_cast<size_t>(x * 4) ? 0x5a : 0);
            CHECK(wrong == 0u);
        } else {
            std::vector<float> depths(static_cast<size_t>(x * 2 * y), 1.0f);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, x * 2, y, GL_DEPTH_COMPONENT, GL_FLOAT, depths.data());
            glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, depths.data());
            size_t wrong = 0;
            for (size_t i = 0; i < depths.size(); ++i) wrong += depths[i] != (i % static_cast<size_t>(x * 2) >= static_cast<size_t>(x) ? 1.0f : 0.0f);
            CHECK(wrong == 0u);
        }
        CHECK_GL();
        glDeleteTextures(1, &texture);
    }
}
