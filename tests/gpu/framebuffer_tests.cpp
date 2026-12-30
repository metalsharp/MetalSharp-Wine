// Framebuffer objects, blits, buffer clears and copies.
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <mutex>
#include <mach-o/dyld.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <vector>

#include "gpu.h"

extern char** environ;

namespace {

GLuint colorTexture(GLenum internalFormat, int w, int h, GLenum format, GLenum type) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internalFormat), w, h, 0, format, type, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    return tex;
}

GLuint framebuffer(GLuint tex) {
    GLuint fb = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    return fb;
}

}  // namespace

GPU_TEST(gpu_fbo_clear_and_read) {
    GLuint tex = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint fb = framebuffer(tex);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    const uint8_t blue[4] = {0, 0, 255, 255};
    CHECK(gpu::near(gpu::readRGBA8(3, 3, 1, 1).data(), blue));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    // The texture now holds the cleared colour.
    std::vector<uint8_t> texels(16 * 16 * 4);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    CHECK(gpu::near(&texels[100 * 4], blue));
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_clear_buffer_integer) {
    GLuint tex = colorTexture(GL_RGBA32I, 8, 8, GL_RGBA_INTEGER, GL_INT);
    GLuint fb = framebuffer(tex);
    const GLint value[4] = {-5, 7, 1 << 20, -(1 << 30)};
    glClearBufferiv(GL_COLOR, 0, value);
    CHECK_GL();
    GLint out[4] = {};
    glReadPixels(2, 2, 1, 1, GL_RGBA_INTEGER, GL_INT, out);
    CHECK(out[0] == value[0] && out[1] == value[1] && out[2] == value[2] && out[3] == value[3]);
    // A scissored clear goes through the draw path.
    glEnable(GL_SCISSOR_TEST);
    glScissor(0, 0, 4, 4);
    const GLint other[4] = {1, 2, 3, 4};
    glClearBufferiv(GL_COLOR, 0, other);
    glDisable(GL_SCISSOR_TEST);
    glReadPixels(1, 1, 1, 1, GL_RGBA_INTEGER, GL_INT, out);
    CHECK(out[0] == 1 && out[3] == 4);
    glReadPixels(6, 6, 1, 1, GL_RGBA_INTEGER, GL_INT, out);
    CHECK(out[0] == value[0]);
    glClearBufferiv(GL_DEPTH, 0, value);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_ENUM));
    glClearBufferfv(GL_COLOR, 8, nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_blit_copy_scale_flip) {
    GLuint src = colorTexture(GL_RGBA8, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE);
    std::vector<uint8_t> texels(4 * 4 * 4);
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x) {
            uint8_t* t = &texels[(y * 4 + x) * 4];
            t[0] = static_cast<uint8_t>(x * 60);
            t[1] = static_cast<uint8_t>(y * 60);
            t[2] = 0;
            t[3] = 255;
        }
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    GLuint readFb = framebuffer(src);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    // 1:1 copy to (10, 10).
    glBlitFramebuffer(0, 0, 4, 4, 10, 10, 14, 14, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    CHECK_GL();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    auto p = gpu::readRGBA8(13, 11, 1, 1);
    const uint8_t a[4] = {180, 60, 0, 255};
    CHECK(gpu::near(p.data(), a));
    // 2x scale, flipped horizontally, into (20..28, 20..28).
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFb);
    glBlitFramebuffer(0, 0, 4, 4, 28, 20, 20, 28, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    CHECK_GL();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    p = gpu::readRGBA8(20, 20, 1, 1);  // leftmost destination column = source column 3
    const uint8_t b[4] = {180, 0, 0, 255};
    CHECK(gpu::near(p.data(), b));
    glDeleteFramebuffers(1, &readFb);
    glDeleteTextures(1, &src);
    CHECK_GL();
}

GPU_TEST(gpu_blit_multisample_resolve) {
    GLuint rb = 0, msFb = 0;
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, 16, 16);
    glGenFramebuffers(1, &msFb);
    glBindFramebuffer(GL_FRAMEBUFFER, msFb);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glClearColor(1, 0.5f, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint dst = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint dstFb = framebuffer(dst);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, msFb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFb);
    glBlitFramebuffer(0, 0, 16, 16, 0, 0, 16, 16, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    CHECK_GL();
    // Scaled blits from multisampled sources are errors.
    glBlitFramebuffer(0, 0, 16, 16, 0, 0, 8, 8, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindFramebuffer(GL_READ_FRAMEBUFFER, dstFb);
    const uint8_t want[4] = {255, 128, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(5, 5, 1, 1).data(), want));
    GLfloat position[2] = {};
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, msFb);
    glGetMultisamplefv(GL_SAMPLE_POSITION, 3, position);
    CHECK(position[0] > 0 && position[0] < 1 && position[1] > 0 && position[1] < 1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &msFb);
    glDeleteFramebuffers(1, &dstFb);
    glDeleteTextures(1, &dst);
    CHECK_GL();
}

GPU_TEST(gpu_blit_depth_and_stencil) {
    GLuint rbs[2], fbs[2];
    glGenRenderbuffers(2, rbs);
    glGenFramebuffers(2, fbs);
    for (int i = 0; i < 2; ++i) {
        glBindRenderbuffer(GL_RENDERBUFFER, rbs[i]);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 8, 8);
        glBindFramebuffer(GL_FRAMEBUFFER, fbs[i]);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rbs[i]);
        glDrawBuffers(0, nullptr);
        glReadBuffer(GL_NONE);
        CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbs[0]);
    glClearBufferfi(GL_DEPTH_STENCIL, 0, 0.25f, 77);
    glBindFramebuffer(GL_FRAMEBUFFER, fbs[1]);
    glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 0);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs[0]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbs[1]);
    // Scaled depth goes through the shader path; stencil through the CPU path.
    glBlitFramebuffer(0, 0, 4, 4, 0, 0, 8, 8, GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
    CHECK_GL();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs[1]);
    GLfloat depth = 0;
    GLubyte stencil = 0;
    glReadPixels(6, 6, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
    glReadPixels(6, 6, 1, 1, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, &stencil);
    CHECK(std::abs(depth - 0.25f) < 1e-5f);
    CHECK_EQ(static_cast<int>(stencil), 77);
    glBlitFramebuffer(0, 0, 4, 4, 0, 0, 8, 8, GL_DEPTH_BUFFER_BIT, GL_LINEAR);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(2, fbs);
    CHECK_GL();
}

// Stencil blits on the GPU (no readback, no CPU wait): every pixel of a
// 16x16 source holds its own value, blitted scaled, flipped and partly from
// outside the source (where the target keeps its value); each target pixel
// is GL's nearest source texel. Depth and stencil blitted 1:1 between
// combined images are copied whole. Through the CPU each blit waited for the
// GPU (wined3d's depth/stencil blits, Counter-Strike: Global Offensive).
GPU_TEST(gpu_blit_stencil_pattern) {
    const int n = 16;
    GLuint rbs[2], fbs[2];
    glGenRenderbuffers(2, rbs);
    glGenFramebuffers(2, fbs);
    for (int i = 0; i < 2; ++i) {
        glBindRenderbuffer(GL_RENDERBUFFER, rbs[i]);
        glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, n, n);
        glBindFramebuffer(GL_FRAMEBUFFER, fbs[i]);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, rbs[i]);
        glDrawBuffers(0, nullptr);
        glReadBuffer(GL_NONE);
        CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    }
    auto source = [](int x, int y) { return (x * 37 + y * 11 + 5) & 0xff; };
    glBindFramebuffer(GL_FRAMEBUFFER, fbs[0]);
    glEnable(GL_SCISSOR_TEST);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            glScissor(x, y, 1, 1);
            glClearBufferfi(GL_DEPTH_STENCIL, 0, 0.5f, source(x, y));
        }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_FRAMEBUFFER, fbs[1]);
    glClearBufferfi(GL_DEPTH_STENCIL, 0, 1.0f, 200);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs[0]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbs[1]);
    const GLint s[4] = {12, 20, -4, 4}, d[4] = {0, 0, 16, 16};  // flipped in x, scaled in x, past both source edges
    unsigned long long waits = 0;
    {
        gpu::Counters counters;
        glBlitFramebuffer(s[0], s[1], s[2], s[3], d[0], d[1], d[2], d[3], GL_STENCIL_BUFFER_BIT, GL_NEAREST);
        waits = counters["waits"];
    }
    CHECK_EQ(waits, 0ull);
    CHECK_GL();
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs[1]);
    GLubyte got[n * n] = {};
    glReadPixels(0, 0, n, n, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got);
    int wrong = 0;
    const double sx = static_cast<double>(s[2] - s[0]) / (d[2] - d[0]), sy = static_cast<double>(s[3] - s[1]) / (d[3] - d[1]);
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) {
            const int px = static_cast<int>(std::floor(s[0] + (x + 0.5 - d[0]) * sx));
            const int py = static_cast<int>(std::floor(s[1] + (y + 0.5 - d[1]) * sy));
            const int want = px < 0 || py < 0 || px >= n || py >= n ? 200 : source(px, py);
            if (got[y * n + x] != want && wrong++ < 4)
                std::printf("  stencil (%d,%d) = %d, want %d\n", x, y, got[y * n + x], want);
        }
    CHECK_EQ(wrong, 0);
    // 1:1 depth and stencil from one combined image: copied whole.
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs[0]);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbs[1]);
    unsigned long long draws = 0;
    {
        gpu::Counters counters;
        glBlitFramebuffer(0, 0, n, n, 0, 0, n, n, GL_DEPTH_BUFFER_BIT | GL_STENCIL_BUFFER_BIT, GL_NEAREST);
        waits = counters["waits"];
        draws = counters["passEnds.target"];
    }
    CHECK_EQ(waits, 0ull);
    CHECK_EQ(draws, 0ull);  // a copy, not a drawn blit
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbs[1]);
    glReadPixels(0, 0, n, n, GL_STENCIL_INDEX, GL_UNSIGNED_BYTE, got);
    wrong = 0;
    for (int y = 0; y < n; ++y)
        for (int x = 0; x < n; ++x) wrong += got[y * n + x] != source(x, y);
    CHECK_EQ(wrong, 0);
    GLfloat depth = 0;
    glReadPixels(3, 9, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
    CHECK(std::abs(depth - 0.5f) < 1e-5f);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(2, fbs);
    glDeleteRenderbuffers(2, rbs);
    CHECK_GL();
}

GPU_TEST(gpu_copy_tex_image) {
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glCopyTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 0, 0, 8, 8, 0);
    CHECK_GL();
    // Different format: converted through the canonical texel.
    GLuint tex2 = 0;
    glGenTextures(1, &tex2);
    glBindTexture(GL_TEXTURE_2D, tex2);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RG16F, 8, 8, 0, GL_RG, GL_FLOAT, nullptr);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 2, 2, 0, 0, 4, 4);
    CHECK_GL();
    float out[8 * 8 * 2] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RG, GL_FLOAT, out);
    CHECK(out[(3 * 8 + 3) * 2 + 1] == 1.0f && out[(3 * 8 + 3) * 2] == 0.0f);
    std::vector<uint8_t> texels(8 * 8 * 4);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(&texels[20 * 4], green));
    GLuint texs[2] = {tex, tex2};
    glDeleteTextures(2, texs);
    CHECK_GL();
}

namespace {

// A 2D texture of `internalFormat` attached to a new framebuffer (bound), cleared to `clear`.
GLuint copySource(GLenum internalFormat, GLenum format, GLenum type, const float clear[4], GLuint& tex) {
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, 32, 16, 0, format, type, nullptr);
    GLuint fb = 0;
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glClearColor(clear[0], clear[1], clear[2], clear[3]);
    glClear(GL_COLOR_BUFFER_BIT);
    return fb;
}

// Copies the read framebuffer's (4, 2, 8, 6) into a new 16x16 `internalFormat`
// texture at (3, 5), the rest of which is (10, 20, 30, 40); checks the copy
// ran on the GPU (no readback commit) and returns the texture as RGBA8.
std::vector<uint8_t> copiedRgba8(GLenum internalFormat) {
    std::vector<uint8_t> init(16 * 16 * 4);
    for (size_t i = 0; i < init.size(); i += 4) {
        init[i] = 10;
        init[i + 1] = 20;
        init[i + 2] = 30;
        init[i + 3] = 40;
    }
    GLuint dst = 0;
    glGenTextures(1, &dst);
    glBindTexture(GL_TEXTURE_2D, dst);
    glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, init.data());
    unsigned long long commits = 0;
    {
        gpu::Counters counters;
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 3, 5, 4, 2, 8, 6);
        commits = counters["commits"];
    }
    CHECK_GL();
    if (commits) std::fprintf(stderr, "  0x%x: the copy committed %llu command buffers (CPU readback)\n", internalFormat, commits);
    CHECK_EQ(commits, 0ull);
    std::vector<uint8_t> out(16 * 16 * 4);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    glDeleteTextures(1, &dst);
    return out;
}

bool texelIs(const std::vector<uint8_t>& image, int x, int y, std::initializer_list<int> want) {
    const uint8_t* p = &image[static_cast<size_t>(y * 16 + x) * 4];
    int i = 0;
    for (int w : want) {
        if (std::abs(p[i] - w) > 1) {
            std::fprintf(stderr, "  texel (%d,%d) = %d %d %d %d\n", x, y, p[0], p[1], p[2], p[3]);
            return false;
        }
        ++i;
    }
    return true;
}

}  // namespace

GPU_TEST(gpu_copy_tex_sub_image_converts_on_gpu) {
    // Copies between formats convert on the GPU (issue #28: per texel on the
    // CPU, DOOM (2016)'s full-screen copies took ~115 ms each at 3840x2160).
    GLuint src = 0;
    const float hdr[4] = {0.25f, 0.5f, 2.0f, -1.0f};
    GLuint fb = copySource(GL_RGBA16F, GL_RGBA, GL_FLOAT, hdr, src);
    std::vector<uint8_t> image = copiedRgba8(GL_RGBA8);  // clamped to [0, 1]
    CHECK(texelIs(image, 3, 5, {64, 128, 255, 0}));
    CHECK(texelIs(image, 10, 10, {64, 128, 255, 0}));
    CHECK(texelIs(image, 11, 10, {10, 20, 30, 40}));  // outside the 8x6 copy
    CHECK(texelIs(image, 3, 11, {10, 20, 30, 40}));
    CHECK(texelIs(image, 2, 5, {10, 20, 30, 40}));
    // An RGB destination keeps its alpha of one.
    image = copiedRgba8(GL_RGB8);
    CHECK(texelIs(image, 5, 7, {64, 128, 255, 255}));
    // Half-float and two-channel destinations.
    image = copiedRgba8(GL_RG16F);
    CHECK(texelIs(image, 5, 7, {64, 128, 0, 255}));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &src);

    // Channels the source lacks read (0, 0, 0, 1).
    const float red[4] = {0.5f, 0.75f, 0.75f, 0.75f};
    fb = copySource(GL_R8, GL_RED, GL_UNSIGNED_BYTE, red, src);
    image = copiedRgba8(GL_RGBA8);
    CHECK(texelIs(image, 5, 7, {128, 0, 0, 255}));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &src);

    // sRGB encodings are copied as stored (a blit through a non-sRGB view).
    const float mid[4] = {0.5f, 0.25f, 1.0f, 0.5f};
    fb = copySource(GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, mid, src);
    uint8_t stored[4] = {};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, stored);
    image = copiedRgba8(GL_RGBA8);
    CHECK(texelIs(image, 5, 7, {stored[0], stored[1], stored[2], stored[3]}));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &src);
    CHECK_GL();
}

GPU_TEST(gpu_copy_tex_sub_image_depth_and_layers) {
    // Depth into a depth-only texture of another format.
    GLuint depth = 0, fb = 0;
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 32, 16, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    const GLenum none = GL_NONE;
    glDrawBuffers(1, &none);
    glReadBuffer(GL_NONE);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glClearDepth(0.25);
    glClear(GL_DEPTH_BUFFER_BIT);
    GLuint dst = 0;
    glGenTextures(1, &dst);
    glBindTexture(GL_TEXTURE_2D, dst);
    std::vector<uint16_t> ones(16 * 16, 0xffff);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT16, 16, 16, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_SHORT, ones.data());
    unsigned long long commits = 0;
    {
        gpu::Counters counters;
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 2, 2, 0, 0, 4, 4);
        commits = counters["commits"];
    }
    CHECK_GL();
    CHECK_EQ(commits, 0ull);
    std::vector<float> d(16 * 16);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT, GL_FLOAT, d.data());
    CHECK(std::abs(d[3 * 16 + 3] - 0.25f) < 1.0f / 65535 + 1e-6f);
    CHECK(d[1 * 16 + 1] == 1.0f);
    glDeleteTextures(1, &dst);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &depth);

    // Into a layer of an array texture and a slice of a 3D texture.
    GLuint src = 0;
    const float green[4] = {0, 1, 0, 1};
    fb = copySource(GL_RGBA16F, GL_RGBA, GL_FLOAT, green, src);
    for (GLenum target : {GL_TEXTURE_2D_ARRAY, GL_TEXTURE_3D}) {
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(target, t);
        std::vector<uint8_t> zero(8 * 8 * 3 * 4, 0);
        glTexImage3D(target, 0, GL_RGBA8, 8, 8, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, zero.data());
        glCopyTexSubImage3D(target, 0, 0, 0, 1, 0, 0, 8, 8);
        CHECK_GL();
        std::vector<uint8_t> out(8 * 8 * 3 * 4);
        glGetTexImage(target, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
        CHECK(out[(8 * 8 * 1 + 9) * 4 + 1] == 255);  // layer 1
        CHECK(out[(8 * 8 * 0 + 9) * 4 + 1] == 0 && out[(8 * 8 * 2 + 9) * 4 + 1] == 0);
        glDeleteTextures(1, &t);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &src);
    CHECK_GL();
}

GPU_TEST(gpu_depth_only_fbo_read) {
    // Depth texture only; draw/read buffers keep their COLOR_ATTACHMENT0 defaults.
    GLuint tex = 0, fb = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, 8, 8, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, tex, 0);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glClearDepth(0.25);
    glClear(GL_DEPTH_BUFFER_BIT);
    GLfloat depth = 0;
    glReadPixels(3, 3, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
    CHECK_GL();
    CHECK(std::abs(depth - 0.25f) < 1e-6f);
    // Draw buffers may name any attachment in any slot.
    const GLenum bufs[2] = {GL_NONE, GL_COLOR_ATTACHMENT0};
    glDrawBuffers(2, bufs);
    CHECK_GL();
    const GLenum dup[2] = {GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, dup);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &tex);
    glClearDepth(1.0);
    CHECK_GL();
}

GPU_TEST(gpu_depth_only_position_only_vertex) {
    // A depth-only pass to a depth texture never drawn with colour (a shadow
    // map) draws with a vertex function that writes only the position: its
    // depth is the full vertex function's (drawn with colour into another
    // depth texture), texel for texel.
    GLuint p = gpu::program("#version 330 core\nlayout(location = 0) in vec2 pos;\nout vec3 normal;\nout vec4 tint;\n"
                            "uniform float tilt;\n"
                            "void main() {\n"
                            "    normal = normalize(vec3(pos, 1.0 + tilt));\n"
                            "    tint = vec4(sin(pos.x * 7.0), cos(pos.y * 5.0), tilt, 1.0);\n"
                            "    gl_Position = vec4(pos, 0.25 + 0.5 * (pos.x + 1.0) * 0.5 + tilt * pos.y, 1.0);\n"
                            "}\n",
                            "#version 330 core\nin vec3 normal;\nin vec4 tint;\nout vec4 o;\n"
                            "void main() { o = vec4(normal * 0.5 + 0.5, 1.0) * tint; }\n");
    const float tri[6] = {-1, -1, 3, -1, -1, 3};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "tilt"), 0.125f);
    GLuint depth[2] = {}, color = 0, fb[2] = {};
    glGenTextures(2, depth);
    glGenTextures(1, &color);
    glGenFramebuffers(2, fb);
    for (int i = 0; i < 2; ++i) {
        glBindTexture(GL_TEXTURE_2D, depth[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT32F, 32, 32, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
        glBindFramebuffer(GL_FRAMEBUFFER, fb[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth[i], 0);
    }
    glBindTexture(GL_TEXTURE_2D, color);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 32, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[1]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color, 0);
    glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
    const GLenum none = GL_NONE;
    glDrawBuffers(1, &none);
    glReadBuffer(GL_NONE);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glViewport(0, 0, 32, 32);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    std::vector<float> values[2];
    unsigned long long reduced = 0;
    for (int i = 0; i < 2; ++i) {
        glBindFramebuffer(GL_FRAMEBUFFER, fb[i]);
        glClear(GL_DEPTH_BUFFER_BIT | (i ? GL_COLOR_BUFFER_BIT : 0));
        gpu::Counters counters;
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (!i) reduced = counters["positionOnlyPipelines"];
        values[i].resize(32 * 32);
        glReadPixels(0, 0, 32, 32, GL_DEPTH_COMPONENT, GL_FLOAT, values[i].data());
    }
    CHECK_GL();
    CHECK_EQ(reduced, 1ull);
    int different = 0;
    for (size_t t = 0; t < values[0].size(); ++t) different += values[0][t] != values[1][t];
    if (different) std::fprintf(stderr, "  %d of 1024 depth texels differ\n", different);
    CHECK_EQ(different, 0);
    CHECK(values[0][16 * 32 + 16] > 0.2f && values[0][16 * 32 + 16] < 0.9f);
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(2, fb);
    glDeleteTextures(2, depth);
    glDeleteTextures(1, &color);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// glInvalidateFramebuffer: the invalidated attachments of the pass in
// progress are not stored, unless the pass draws to them afterwards; the
// others keep their contents.
GPU_TEST(gpu_invalidate_framebuffer_stores_later_draws) {
    static const char* vs = R"(#version 330
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })";
    static const char* fs = R"(#version 330
uniform vec4 color;
out vec4 o;
void main() { o = color; })";
    auto glInvalidateFramebuffer =
        reinterpret_cast<PFN_glInvalidateFramebuffer>(wmgl_get_proc_address("glInvalidateFramebuffer"));
    CHECK(glInvalidateFramebuffer != nullptr);
    if (!glInvalidateFramebuffer) return;
    GLuint p = gpu::program(vs, fs);
    GLuint vao = gpu::quad();
    GLuint tex = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint fb = framebuffer(tex);
    GLuint depth = 0;
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, 16, 16);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, depth);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glViewport(0, 0, 16, 16);
    glUseProgram(p);
    glBindVertexArray(vao);
    const GLint color = glGetUniformLocation(p, "color");
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUniform4f(color, 1, 0, 0, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    // Colour invalidated, then drawn again in the same pass: the draw is stored.
    const GLenum colorAttachment = GL_COLOR_ATTACHMENT0;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &colorAttachment);
    glUniform4f(color, 0, 1, 0, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t green[4] = {0, 255, 0, 255}, blue[4] = {0, 0, 255, 255};
    CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), green));
    // Depth and stencil invalidated at the end of a pass: the colour stays.
    glUniform4f(color, 0, 0, 1, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const GLenum depthStencil = GL_DEPTH_STENCIL_ATTACHMENT;
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &depthStencil);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    std::vector<uint8_t> texels(16 * 16 * 4);
    glBindTexture(GL_TEXTURE_2D, tex);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    CHECK(gpu::near(&texels[(8 * 16 + 8) * 4], blue));
    // A partial invalidation keeps everything: an upload after an invalidation is kept too.
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glInvalidateFramebuffer(GL_FRAMEBUFFER, 1, &colorAttachment);
    std::vector<uint8_t> greenTexels(16 * 16 * 4);
    for (size_t i = 0; i < greenTexels.size(); i += 4) std::memcpy(&greenTexels[i], green, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, greenTexels.data());
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE);
    glUniform4f(color, 0, 0, 1, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
    const uint8_t cyan[4] = {0, 255, 255, 255};
    CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), cyan));
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteRenderbuffers(1, &depth);
    glDeleteTextures(1, &tex);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// A headless CAMetalLayer for a window surface, through the already-loaded ObjC runtime.
static void* headlessMetalLayer() {
    auto getClass = reinterpret_cast<void* (*)(const char*)>(dlsym(RTLD_DEFAULT, "objc_getClass"));
    auto selName = reinterpret_cast<void* (*)(const char*)>(dlsym(RTLD_DEFAULT, "sel_registerName"));
    void* msgSend = dlsym(RTLD_DEFAULT, "objc_msgSend");
    CHECK(getClass && selName && msgSend);
    if (!getClass || !selName || !msgSend) return nullptr;
    void* layer = reinterpret_cast<void* (*)(void*, void*)>(msgSend)(getClass("CAMetalLayer"), selName("layer"));
    CHECK(layer != nullptr);
    return layer;
}

TEST(gpu_window_surface_direct_blit_and_mailbox) {
    gpu::Fixture fixture(64, 64, true, 45);
    CHECK(fixture.ok);
    if (!fixture.ok) return;

    void* layer = headlessMetalLayer();
    if (!layer) return;

    wmgl_surface* win = wmgl_surface_create_window(layer, 1, 64, 64);
    CHECK(win != nullptr);
    if (!win) return;

    CHECK(wmgl_make_current(fixture.context, win, win) != 0);

    GLuint tex = colorTexture(GL_RGBA8, 64, 64, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint fb = framebuffer(tex);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));

    // 1. Deferred full-surface blit materializes cleanly if read back before SwapBuffers.
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glClearColor(0, 1, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    const uint8_t green[4] = {0, 255, 0, 255};
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), green));

    // 2. Deferred blit materializes BEFORE the source FBO is overwritten prior to SwapBuffers.
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    // Overwrite source FBO with red before reading FBO 0: FBO 0 must still hold blue.
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    const uint8_t blue[4] = {0, 0, 255, 255};
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), blue));

    // 3. Interval 0 mailbox slot rotation + deferred blit presentation across multiple swaps.
    wmgl_surface_flush(win, WMGL_FLUSH_INTERVAL, 64, 64, 0);
    for (int frame = 0; frame < 5; ++frame) {
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glClearColor(static_cast<float>(frame * 40) / 255.0f, 0.5f, 0.25f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        const uint8_t want[4] = {static_cast<uint8_t>(frame * 40), 128, 64, 255};
        CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), want));
        CHECK(wmgl_surface_swap(win) != 0);
    }

    // 4. Full-surface FBO -> FBO 0 blit (including non-immutable mipmapped glTexImage2D FBOs)
    //    cancels any pending clear on FBO 0 and defers presentation to SwapBuffers without
    //    opening a render pass on Surface::color_.
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glClearColor(0.2f, 0.8f, 0.4f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    {
        gpu::Counters counters;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fb);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        // Deferred blit cancels the pending FBO 0 clear; fallback tryCopy would resolve it into a pass.
        CHECK_EQ(counters["passes"], 0ull);
        CHECK(wmgl_surface_swap(win) != 0);
        CHECK_EQ(counters["passes"], 0ull);
    }

    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &tex);
    CHECK_GL();
    wmgl_make_current(fixture.context, fixture.surface, fixture.surface);
    wmgl_surface_destroy(win);
}

namespace {

struct MailboxLayerState {
    std::mutex mu;
    std::condition_variable cv;
    int blockOnCall = 0;
    int calls = 0;
    int returnedCalls = 0;
    void* firstTexture = nullptr;
    void* superClass = nullptr;
    void* msgSend = nullptr;
    void* msgSendSuper = nullptr;
    void* selNextDrawable = nullptr;
    void* selSetFramebufferOnly = nullptr;
    void* selTexture = nullptr;
    void* selRetain = nullptr;
};

MailboxLayerState g_mailboxLayer;

struct ObjcSuper {
    void* receiver;
    void* superClass;
};

void testLayerSetFramebufferOnly(void* self, void* sel, signed char /*flag*/) {
    ObjcSuper sup{self, g_mailboxLayer.superClass};
    reinterpret_cast<void (*)(ObjcSuper*, void*, signed char)>(g_mailboxLayer.msgSendSuper)(&sup, sel, 0);
}

void* testLayerNextDrawable(void* self, void* sel) {
    int myCall = 0;
    {
        std::unique_lock<std::mutex> lock(g_mailboxLayer.mu);
        myCall = ++g_mailboxLayer.calls;
        g_mailboxLayer.cv.notify_all();
        g_mailboxLayer.cv.wait(lock, [&] { return g_mailboxLayer.blockOnCall != myCall; });
    }
    ObjcSuper sup{self, g_mailboxLayer.superClass};
    void* drawable = reinterpret_cast<void* (*)(ObjcSuper*, void*)>(g_mailboxLayer.msgSendSuper)(&sup, sel);
    {
        std::lock_guard<std::mutex> lock(g_mailboxLayer.mu);
        if (myCall == 1 && drawable && !g_mailboxLayer.firstTexture) {
            void* tex = reinterpret_cast<void* (*)(void*, void*)>(g_mailboxLayer.msgSend)(drawable, g_mailboxLayer.selTexture);
            if (tex) {
                g_mailboxLayer.firstTexture =
                    reinterpret_cast<void* (*)(void*, void*)>(g_mailboxLayer.msgSend)(tex, g_mailboxLayer.selRetain);
            }
        }
        ++g_mailboxLayer.returnedCalls;
        g_mailboxLayer.cv.notify_all();
    }
    return drawable;
}

}  // namespace

// Interval 0 mailbox presentation must switch to the newest Ready frame that
// completed while nextDrawable waited, rather than presenting the stale frame
// reserved before the wait, and must handle rapid swap bursts cleanly.
TEST(gpu_mailbox_presents_newest_after_next_drawable) {
    gpu::Fixture fixture(64, 64, true, 45);
    CHECK(fixture.ok);
    if (!fixture.ok) return;

    auto getClass = reinterpret_cast<void* (*)(const char*)>(dlsym(RTLD_DEFAULT, "objc_getClass"));
    auto selName = reinterpret_cast<void* (*)(const char*)>(dlsym(RTLD_DEFAULT, "sel_registerName"));
    auto allocClass = reinterpret_cast<void* (*)(void*, const char*, size_t)>(dlsym(RTLD_DEFAULT, "objc_allocateClassPair"));
    auto addMethod =
        reinterpret_cast<signed char (*)(void*, void*, void*, const char*)>(dlsym(RTLD_DEFAULT, "class_addMethod"));
    auto regClass = reinterpret_cast<void (*)(void*)>(dlsym(RTLD_DEFAULT, "objc_registerClassPair"));
    void* msgSend = dlsym(RTLD_DEFAULT, "objc_msgSend");
    void* msgSendSuper = dlsym(RTLD_DEFAULT, "objc_msgSendSuper");
    CHECK(getClass && selName && allocClass && addMethod && regClass && msgSend && msgSendSuper);
    if (!getClass || !selName || !allocClass || !addMethod || !regClass || !msgSend || !msgSendSuper) return;

    static void* layerClass = [&]() -> void* {
        void* base = getClass("CAMetalLayer");
        if (!base) return nullptr;
        g_mailboxLayer.superClass = base;
        g_mailboxLayer.msgSend = msgSend;
        g_mailboxLayer.msgSendSuper = msgSendSuper;
        g_mailboxLayer.selNextDrawable = selName("nextDrawable");
        g_mailboxLayer.selSetFramebufferOnly = selName("setFramebufferOnly:");
        g_mailboxLayer.selTexture = selName("texture");
        g_mailboxLayer.selRetain = selName("retain");
        void* sub = allocClass(base, "WMGLTestBlockingMetalLayer", 0);
        if (!sub) return nullptr;
        addMethod(sub, g_mailboxLayer.selSetFramebufferOnly, reinterpret_cast<void*>(&testLayerSetFramebufferOnly), "v@:B");
        addMethod(sub, g_mailboxLayer.selNextDrawable, reinterpret_cast<void*>(&testLayerNextDrawable), "@@:");
        regClass(sub);
        return sub;
    }();
    CHECK(layerClass != nullptr);
    if (!layerClass) return;

    {
        std::lock_guard<std::mutex> lock(g_mailboxLayer.mu);
        g_mailboxLayer.blockOnCall = 1;
        g_mailboxLayer.calls = 0;
        g_mailboxLayer.returnedCalls = 0;
        g_mailboxLayer.firstTexture = nullptr;
    }

    void* layer = reinterpret_cast<void* (*)(void*, void*)>(msgSend)(layerClass, selName("layer"));
    CHECK(layer != nullptr);
    if (!layer) return;

    wmgl_surface* win = wmgl_surface_create_window(layer, 1, 64, 64);
    CHECK(win != nullptr);
    if (!win) return;
    CHECK(wmgl_make_current(fixture.context, win, win) != 0);
    wmgl_surface_flush(win, WMGL_FLUSH_INTERVAL, 64, 64, 0);

    // Frame 1 (red): presenter reserves it and blocks inside nextDrawable().
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(wmgl_surface_swap(win) != 0);
    {
        std::unique_lock<std::mutex> lock(g_mailboxLayer.mu);
        const bool entered = g_mailboxLayer.cv.wait_for(
            lock, std::chrono::seconds(2), [] { return g_mailboxLayer.calls >= 1; });
        CHECK(entered);
    }

    // Frames 2 (green) and 3 (blue) finish while nextDrawable() is blocked.
    glClearColor(0.0f, 1.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(wmgl_surface_swap(win) != 0);

    glClearColor(0.0f, 0.0f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(wmgl_surface_swap(win) != 0);
    glFinish();
    // Ensure Frame 3's mailbox completion handler has marked its slot Ready.
    std::this_thread::sleep_for(std::chrono::milliseconds(5));

    // Release call #1 (blocking call #2) so the presenter encodes Frame 3.
    {
        std::lock_guard<std::mutex> lock(g_mailboxLayer.mu);
        g_mailboxLayer.blockOnCall = 2;
    }
    g_mailboxLayer.cv.notify_all();
    {
        std::unique_lock<std::mutex> lock(g_mailboxLayer.mu);
        const bool finished = g_mailboxLayer.cv.wait_for(
            lock, std::chrono::seconds(2), [] { return g_mailboxLayer.returnedCalls >= 1; });
        CHECK(finished);
    }

    // Frame 4 drives the presenter into call #2, proving call #1 committed its present.
    glClearColor(1.0f, 1.0f, 0.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    CHECK(wmgl_surface_swap(win) != 0);
    {
        std::unique_lock<std::mutex> lock(g_mailboxLayer.mu);
        const bool entered2 = g_mailboxLayer.cv.wait_for(
            lock, std::chrono::seconds(2), [] { return g_mailboxLayer.calls >= 2; });
        CHECK(entered2);
        g_mailboxLayer.blockOnCall = 0;
    }
    g_mailboxLayer.cv.notify_all();

    CHECK_GL();
    wmgl_make_current(fixture.context, fixture.surface, fixture.surface);
    // Waits for call #1's present to complete on the GPU before reading its drawable.
    wmgl_surface_destroy(win);

    // Call #1's BGRA8 drawable must hold Frame 3 (blue: B=255, G=0, R=0), not stale Frame 1 (red).
    void* tex = g_mailboxLayer.firstTexture;
    CHECK(tex != nullptr);
    if (tex) {
        struct MtlOrigin { size_t x, y, z; };
        struct MtlSize { size_t w, h, d; };
        struct MtlRegion { MtlOrigin origin; MtlSize size; };
        uint8_t bgra[4] = {};
        const MtlRegion region{{32, 32, 0}, {1, 1, 1}};
        reinterpret_cast<void (*)(void*, void*, void*, size_t, MtlRegion, size_t)>(msgSend)(
            tex, selName("getBytes:bytesPerRow:fromRegion:mipmapLevel:"), bgra, 4, region, 0);
        const uint8_t wantBlueBgra[4] = {255, 0, 0, 255};
        CHECK(gpu::near(bgra, wantBlueBgra));
        reinterpret_cast<void (*)(void*, void*)>(msgSend)(tex, selName("release"));
        g_mailboxLayer.firstTexture = nullptr;
    }

    // Rapid interval-0 burst on a fresh headless layer to exercise the bounded-pending path.
    void* burstLayer = reinterpret_cast<void* (*)(void*, void*)>(msgSend)(getClass("CAMetalLayer"), selName("layer"));
    CHECK(burstLayer != nullptr);
    if (burstLayer) {
        wmgl_surface* burstWin = wmgl_surface_create_window(burstLayer, 1, 64, 64);
        CHECK(burstWin != nullptr);
        if (burstWin) {
            CHECK(wmgl_make_current(fixture.context, burstWin, burstWin) != 0);
            wmgl_surface_flush(burstWin, WMGL_FLUSH_INTERVAL, 64, 64, 0);
            for (int i = 0; i < 16; ++i) {
                glBindFramebuffer(GL_FRAMEBUFFER, 0);
                glClearColor(static_cast<float>(i) / 16.0f, 0.25f, 0.75f, 1.0f);
                glClear(GL_COLOR_BUFFER_BIT);
                CHECK(wmgl_surface_swap(burstWin) != 0);
            }
            CHECK_GL();
            wmgl_make_current(fixture.context, fixture.surface, fixture.surface);
            wmgl_surface_destroy(burstWin);
        }
    }
}

// Per-attachment pending clears: clearing multiple FBOs up front merges each
// clear into its own draw pass's load action without extra empty clear passes,
// while sampling an undrawn cleared texture still resolves its clear on demand.
GPU_TEST(gpu_pending_clears_across_multiple_fbos) {
    static const char* vs = R"(#version 330 core
in vec2 position;
out vec2 uv;
void main() {
    uv = position * 0.5 + 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
})";
    static const char* fsConst = R"(#version 330 core
uniform vec4 color;
out vec4 o;
void main() { o = color; })";
    static const char* fsSample = R"(#version 330 core
in vec2 uv;
uniform sampler2D tex;
out vec4 o;
void main() { o = texture(tex, uv); })";

    GLuint pConst = gpu::program(vs, fsConst);
    GLuint pSample = gpu::program(vs, fsSample);
    GLuint vao = gpu::quad();
    GLuint texA = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint texB = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint texC = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint fbA = framebuffer(texA);
    GLuint fbB = framebuffer(texB);
    GLuint fbC = framebuffer(texC);
    glViewport(0, 0, 16, 16);
    glBindVertexArray(vao);
    glFinish();

    // 1. Clear A (red) and B (green), then draw a scissored blue corner into A
    //    and a scissored white corner into B: both clears become load actions
    //    (2 passes total, no empty clear passes).
    {
        gpu::Counters counters;
        glBindFramebuffer(GL_FRAMEBUFFER, fbA);
        glClearColor(1, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_FRAMEBUFFER, fbB);
        glClearColor(0, 1, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);

        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, 8, 8);
        glUseProgram(pConst);
        glBindFramebuffer(GL_FRAMEBUFFER, fbA);
        glUniform4f(glGetUniformLocation(pConst, "color"), 0, 0, 1, 1);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        glBindFramebuffer(GL_FRAMEBUFFER, fbB);
        glUniform4f(glGetUniformLocation(pConst, "color"), 1, 1, 1, 1);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glDisable(GL_SCISSOR_TEST);
        CHECK_EQ(counters["passes"], 2ull);
    }

    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};
    const uint8_t white[4] = {255, 255, 255, 255};
    glBindFramebuffer(GL_FRAMEBUFFER, fbA);
    CHECK(gpu::near(gpu::readRGBA8(12, 12, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(4, 4, 1, 1).data(), blue));
    glBindFramebuffer(GL_FRAMEBUFFER, fbB);
    CHECK(gpu::near(gpu::readRGBA8(12, 12, 1, 1).data(), green));
    CHECK(gpu::near(gpu::readRGBA8(4, 4, 1, 1).data(), white));

    // 2. Clear C (magenta) without drawing to C, then sample C while drawing to B:
    //    C's pending clear must resolve before B samples it.
    glBindFramebuffer(GL_FRAMEBUFFER, fbC);
    glClearColor(1, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, fbB);
    glUseProgram(pSample);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, texC);
    glUniform1i(glGetUniformLocation(pSample, "tex"), 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t magenta[4] = {255, 0, 255, 255};
    CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), magenta));

    // 3. Full-slice blit overwrite cancels a pending clear on the destination
    //    without opening an empty clear pass.
    glFinish();
    {
        gpu::Counters counters;
        glBindFramebuffer(GL_FRAMEBUFFER, fbC);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, fbA);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbC);
        glBlitFramebuffer(0, 0, 16, 16, 0, 0, 16, 16, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        CHECK_EQ(counters["passes"], 0ull);
    }
    glBindFramebuffer(GL_FRAMEBUFFER, fbC);
    CHECK(gpu::near(gpu::readRGBA8(12, 12, 1, 1).data(), red));

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbC);
    glDeleteFramebuffers(1, &fbB);
    glDeleteFramebuffers(1, &fbA);
    glDeleteTextures(1, &texC);
    glDeleteTextures(1, &texB);
    glDeleteTextures(1, &texA);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(pSample);
    glDeleteProgram(pConst);
    CHECK_GL();
}

// A pending clear resolves when a texture sharing its storage is sampled: the
// parent of a texture view, the view itself (another level, layer and
// format), or a second view. Clears of other textures stay pending.
GPU_TEST_VERSION(gpu_pending_clear_sampled_through_view, 43) {
    static const char* vs = R"(#version 430 core
layout(location = 0) in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })";
    static const char* fsView = R"(#version 430 core
layout(binding = 0) uniform sampler2D tex;
out vec4 o;
void main() { o = texelFetch(tex, ivec2(0), 0); })";
    static const char* fsParent = R"(#version 430 core
layout(binding = 0) uniform sampler2DArray tex;
out vec4 o;
void main() { o = texelFetch(tex, ivec3(0, 0, 1), 1); })";
    GLuint pView = gpu::program(vs, fsView), pParent = gpu::program(vs, fsParent), vao = gpu::quad();

    // Both views are level 1, layer 1 of the parent.
    GLuint parent = 0, views[2] = {}, fbParent = 0, fbView = 0;
    glGenTextures(1, &parent);
    glBindTexture(GL_TEXTURE_2D_ARRAY, parent);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 2, GL_RGBA8, 32, 32, 2);
    glGenTextures(2, views);
    glTextureView(views[0], GL_TEXTURE_2D, parent, GL_RGBA8UI, 1, 1, 1, 1);
    glTextureView(views[1], GL_TEXTURE_2D, parent, GL_RGBA8, 1, 1, 1, 1);
    glGenFramebuffers(1, &fbParent);
    glBindFramebuffer(GL_FRAMEBUFFER, fbParent);
    glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, parent, 1, 1);
    glGenFramebuffers(1, &fbView);
    glBindFramebuffer(GL_FRAMEBUFFER, fbView);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, views[0], 0);
    GLuint other = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE), out = colorTexture(GL_RGBA8, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE);
    GLuint fbOther = framebuffer(other), fbOut = framebuffer(out);
    glViewport(0, 0, 16, 16);
    glBindVertexArray(vao);

    enum Cleared { Parent, View };
    const auto check = [&](Cleared cleared, GLuint program, GLenum target, GLuint sampled, GLubyte red) {
        const uint8_t want[4] = {red, 255, 0, 255};
        const uint8_t blue[4] = {0, 0, 255, 255};
        // The programs and views exist before the passes are counted.
        glUseProgram(program);
        glBindTexture(target, sampled);
        glBindFramebuffer(GL_FRAMEBUFFER, fbOut);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        glFinish();
        {
            gpu::Counters counters;
            glBindFramebuffer(GL_FRAMEBUFFER, fbOther);
            glClearColor(0, 0, 1, 1);
            glClear(GL_COLOR_BUFFER_BIT);
            if (cleared == Parent) {
                glBindFramebuffer(GL_FRAMEBUFFER, fbParent);
                glClearColor(static_cast<float>(red) / 255.0f, 1, 0, 1);
                glClear(GL_COLOR_BUFFER_BIT);
            } else {
                glBindFramebuffer(GL_FRAMEBUFFER, fbView);
                const GLuint value[4] = {red, 255, 0, 255};
                glClearBufferuiv(GL_COLOR, 0, value);
            }
            glBindFramebuffer(GL_FRAMEBUFFER, fbOut);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            // The sampled texture's clear and the draw, not the other clear.
            CHECK_EQ(counters["passes"], 2ull);
        }
        CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), want));
        glBindFramebuffer(GL_FRAMEBUFFER, fbOther);
        CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), blue));
    };
    check(Parent, pView, GL_TEXTURE_2D, views[1], 51);
    check(View, pParent, GL_TEXTURE_2D_ARRAY, parent, 102);
    check(View, pView, GL_TEXTURE_2D, views[1], 153);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    const GLuint framebuffers[4] = {fbParent, fbView, fbOther, fbOut};
    glDeleteFramebuffers(4, framebuffers);
    glDeleteTextures(2, views);
    const GLuint textures[3] = {parent, other, out};
    glDeleteTextures(3, textures);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(pView);
    glDeleteProgram(pParent);
    CHECK_GL();
}

// Wine reports a window's resize right before the swap that presents the frame drawn at the old size, so a back
// buffer that grew shows texels no frame has drawn. They hold the old frame's nearest edge texels, not undefined data
// (magenta on Apple GPUs), and the overlap keeps its contents.
TEST(gpu_window_surface_resize_fills_grown_area) {
    gpu::Fixture fixture(64, 64, true, 45);
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    void* layer = headlessMetalLayer();
    if (!layer) return;
    wmgl_surface* win = wmgl_surface_create_window(layer, 1, 64, 64);
    CHECK(win != nullptr);
    if (!win) return;
    CHECK(wmgl_make_current(fixture.context, win, win) != 0);

    // A different colour in each quadrant of the 64x64 frame (GL row 0 at the bottom).
    const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255}, blue[4] = {0, 0, 255, 255},
                  yellow[4] = {255, 255, 0, 255};
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glEnable(GL_SCISSOR_TEST);
    const struct {
        int x, y;
        const uint8_t* color;
    } quadrants[] = {{0, 0, red}, {32, 0, green}, {0, 32, blue}, {32, 32, yellow}};
    for (const auto& q : quadrants) {
        glScissor(q.x, q.y, 32, 32);
        glClearColor(q.color[0] / 255.0f, q.color[1] / 255.0f, q.color[2] / 255.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
    }
    glDisable(GL_SCISSOR_TEST);
    glFinish();

    // Grow both ways, then read before the application draws anything at the new size.
    wmgl_surface_flush(win, WMGL_FLUSH_UPDATED, 96, 80, 0);
    CHECK(gpu::near(gpu::readRGBA8(10, 10, 1, 1).data(), red));      // overlap keeps its contents
    CHECK(gpu::near(gpu::readRGBA8(50, 10, 1, 1).data(), green));
    CHECK(gpu::near(gpu::readRGBA8(10, 50, 1, 1).data(), blue));
    CHECK(gpu::near(gpu::readRGBA8(50, 50, 1, 1).data(), yellow));
    CHECK(gpu::near(gpu::readRGBA8(80, 10, 1, 1).data(), green));    // right of the old frame: its right edge
    CHECK(gpu::near(gpu::readRGBA8(80, 50, 1, 1).data(), yellow));
    CHECK(gpu::near(gpu::readRGBA8(10, 70, 1, 1).data(), blue));     // above it: its top edge
    CHECK(gpu::near(gpu::readRGBA8(50, 70, 1, 1).data(), yellow));
    CHECK(gpu::near(gpu::readRGBA8(90, 75, 1, 1).data(), yellow));   // beyond both: its corner

    // Shrinking keeps what is left.
    wmgl_surface_flush(win, WMGL_FLUSH_UPDATED, 40, 40, 0);
    CHECK(gpu::near(gpu::readRGBA8(10, 10, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(36, 10, 1, 1).data(), green));
    CHECK_GL();

    wmgl_make_current(fixture.context, fixture.surface, fixture.surface);
    wmgl_surface_destroy(win);
}

// WINEMETALGL_MAX_FRAME_RATE where the display cannot keep it: a layer that
// is not on screen takes frames as fast as it can (issue #180). In a child
// process, since the limit is read once.
TEST(gpu_frame_rate_limit_of_a_layer_not_on_screen) {
    constexpr char kChild[] = "WMGL_FRAME_LIMIT_CHILD=1";
    constexpr int kLimit = 36;
    if (!std::getenv("WMGL_FRAME_LIMIT_CHILD")) {
        char exe[4096];
        uint32_t size = sizeof(exe);
        CHECK_EQ(_NSGetExecutablePath(exe, &size), 0);
        std::string limit = "WINEMETALGL_MAX_FRAME_RATE=" + std::to_string(kLimit), child = kChild;
        std::vector<char*> envp;
        for (char** e = environ; e && *e; ++e)
            if (std::strncmp(*e, "WINEMETALGL_MAX_FRAME_RATE=", 27) && std::strncmp(*e, "WMGL_GPU_FROM=", 14)) envp.push_back(*e);
        envp.push_back(limit.data());
        envp.push_back(child.data());
        envp.push_back(nullptr);
        char name[] = "gpu_frame_rate_limit_of_a_layer_not_on_screen";
        char* argv[] = {exe, name, nullptr};
        pid_t pid = 0;
        CHECK_EQ(posix_spawn(&pid, exe, nullptr, nullptr, argv, envp.data()), 0);
        int status = -1;
        if (pid) waitpid(pid, &status, 0);
        CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        return;
    }
    gpu::Fixture fixture;
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    void* layer = headlessMetalLayer();
    if (!layer) return;
    wmgl_surface* win = wmgl_surface_create_window(layer, 1, 64, 64);
    CHECK(win && wmgl_make_current(fixture.context, win, win));
    if (!win) return;
    // Vsync at 144 Hz, which the limit divides: the display is to keep it.
    wmgl_surface_flush(win, WMGL_FLUSH_INTERVAL, 64, 64, 1);
    wmgl_surface_set_refresh(win, 1.0 / 144.0);
    const auto swaps = [&](int n) {
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < n; ++i) {
            glClear(GL_COLOR_BUFFER_BIT);
            CHECK(wmgl_surface_swap(win) != 0);
        }
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    };
    swaps(12);  // it takes a few frames to see that none is shown
    constexpr int kFrames = 24;
    const double rate = kFrames / swaps(kFrames);
    if (rate > kLimit * 1.1) std::fprintf(stderr, "  %.1f frames a second, limited to %d\n", rate, kLimit);
    CHECK(rate <= kLimit * 1.1);
    CHECK_GL();
    wmgl_make_current(fixture.context, fixture.surface, fixture.surface);
    wmgl_surface_destroy(win);
}
