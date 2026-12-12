// MetalVR interop GPU tests: global IOSurface backing, compute image writes,
// and share-group frame mark fences.
#include <TargetConditionals.h>
#if TARGET_OS_OSX
#include <CoreFoundation/CoreFoundation.h>
#include <IOSurface/IOSurface.h>

#include <cstring>
#include <thread>
#include <vector>

#include "gpu.h"

namespace {

std::vector<uint8_t> readIOSurfaceRGBA8(uint32_t surfaceId, size_t width, size_t height) {
    IOSurfaceRef surf = IOSurfaceLookup(surfaceId);
    CHECK(surf != nullptr);
    if (!surf) return {};
    IOSurfaceLock(surf, kIOSurfaceLockReadOnly, nullptr);
    const uint8_t* base = static_cast<const uint8_t*>(IOSurfaceGetBaseAddress(surf));
    const size_t stride = IOSurfaceGetBytesPerRow(surf);
    std::vector<uint8_t> out(width * height * 4);
    for (size_t y = 0; y < height; ++y)
        std::memcpy(&out[y * width * 4], base + y * stride, width * 4);
    IOSurfaceUnlock(surf, kIOSurfaceLockReadOnly, nullptr);
    CFRelease(surf);
    return out;
}

}  // namespace

GPU_TEST_VERSION(gpu_metalvr_iosurface_interop_and_marks, 43) {
    // 1. Export textures for all three supported MetalVR direct formats.
    GLuint texs[3] = {};
    glGenTextures(3, texs);
    const GLenum fmts[3] = {GL_SRGB8_ALPHA8, GL_RGBA8, GL_RGBA16F};
    uint32_t ids[3] = {};
    for (int i = 0; i < 3; ++i) {
        ids[i] = wmgl_export_texture_iosurface(texs[i], fmts[i], 16, 16);
        CHECK(ids[i] != 0u);
        IOSurfaceRef s = IOSurfaceLookup(ids[i]);
        CHECK(s != nullptr);
        if (s) {
            CHECK_EQ(IOSurfaceGetWidth(s), static_cast<size_t>(16));
            CHECK_EQ(IOSurfaceGetHeight(s), static_cast<size_t>(16));
            CFRelease(s);
        }
    }
    CHECK_EQ(wmgl_export_texture_iosurface(texs[0], GL_RGBA32F, 16, 16), 0u);

    // 2. Render to GL_RGBA8 IOSurface-backed texture via FBO and verify pixels via IOSurface + mark.
    GLuint fbo = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texs[1], 0);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glClearColor(0.0f, 1.0f, 0.25f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    const uint64_t drawMark = wmgl_mark_frame();
    CHECK(wmgl_wait_frame_mark(drawMark, 5000));
    std::vector<uint8_t> pixels = readIOSurfaceRGBA8(ids[1], 16, 16);
    CHECK_EQ(pixels.size(), static_cast<size_t>(16 * 16 * 4));
    if (pixels.size() == 16 * 16 * 4) {
        const uint8_t want[4] = {0, 255, 64, 255};
        CHECK(gpu::near(&pixels[(8 * 16 + 8) * 4], want, 2));
    }

    // 3. Verify image-unit compute shader write on GL_RGBA8 IOSurface texture (requires ShaderWrite usage).
    const char* cs = R"(#version 430 core
layout(local_size_x = 1, local_size_y = 1) in;
layout(rgba8, binding = 0) writeonly uniform image2D img;
void main() {
    imageStore(img, ivec2(gl_GlobalInvocationID.xy), vec4(1.0, 0.0, 0.5, 1.0));
})";
    GLuint sh = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(sh, 1, &cs, nullptr);
    glCompileShader(sh);
    GLint compiled = 0;
    glGetShaderiv(sh, GL_COMPILE_STATUS, &compiled);
    CHECK_EQ(compiled, GL_TRUE);
    GLuint prog = glCreateProgram();
    glAttachShader(prog, sh);
    glLinkProgram(prog);
    glDeleteShader(sh);
    GLint linked = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &linked);
    CHECK_EQ(linked, GL_TRUE);
    if (linked) {
        glUseProgram(prog);
        glBindImageTexture(0, texs[1], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA8);
        glDispatchCompute(16, 16, 1);
        glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        const uint64_t compMark = wmgl_mark_frame();
        CHECK(wmgl_wait_frame_mark(compMark, 5000));
        pixels = readIOSurfaceRGBA8(ids[1], 16, 16);
        const uint8_t wantCompute[4] = {255, 0, 128, 255};
        CHECK(gpu::near(&pixels[0], wantCompute, 2));
    }
    glDeleteProgram(prog);

    // 4. Verify cross-context mark after glFlush() when a shared context has committed work.
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glClearColor(0.25f, 0.5f, 1.0f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glFlush();

    const uint64_t postFlushMark = wmgl_mark_frame();
    CHECK(wmgl_wait_frame_mark(postFlushMark, 5000));
    pixels = readIOSurfaceRGBA8(ids[1], 16, 16);
    const uint8_t wantFlush[4] = {64, 128, 255, 255};
    if (pixels.size() == 16 * 16 * 4) CHECK(gpu::near(&pixels[0], wantFlush, 2));

    // 5. Texels written by the client reach the surface.
    std::vector<uint8_t> texels(16 * 16 * 4, 77);
    glBindTexture(GL_TEXTURE_2D, texs[1]);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    glBindTexture(GL_TEXTURE_2D, 0);
    CHECK(wmgl_wait_frame_mark(wmgl_mark_frame(), 5000));
    pixels = readIOSurfaceRGBA8(ids[1], 16, 16);
    CHECK(pixels == texels);

    // 6. The storage is immutable: the same request answers with the same
    // surface, another size or a texture with storage of its own with none.
    CHECK_EQ(wmgl_export_texture_iosurface(texs[1], GL_RGBA8, 16, 16), ids[1]);
    CHECK_EQ(wmgl_export_texture_iosurface(texs[1], GL_RGBA8, 32, 16), 0u);
    GLuint own = 0;
    glGenTextures(1, &own);
    glBindTexture(GL_TEXTURE_2D, own);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 16, 16);
    glBindTexture(GL_TEXTURE_2D, 0);
    CHECK_EQ(wmgl_export_texture_iosurface(own, GL_RGBA8, 16, 16), 0u);
    glDeleteTextures(1, &own);
    glGenTextures(1, &own);
    CHECK_EQ(wmgl_export_texture_iosurface(own, GL_RGBA8, 1 << 20, 16), 0u);
    CHECK_EQ(wmgl_export_texture_iosurface(0, GL_RGBA8, 16, 16), 0u);
    glDeleteTextures(1, &own);

    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(3, texs);
    CHECK_GL();
}

TEST(gpu_metalvr_shared_context_mark) {
    gpu::Fixture f1(16, 16, true, 43);
    CHECK(f1.ok);
    if (!f1.ok) return;

    const int attribs[] = {0x2091, 4, 0x2092, 3, 0x9126, 1, 0};
    int err = 0;
    wmgl_context* c2 = wmgl_context_create(f1.format, f1.context, attribs, &err);
    CHECK(c2 != nullptr);
    if (!c2) return;

    GLuint tex = 0, fbo = 0;
    glGenTextures(1, &tex);
    const uint32_t id = wmgl_export_texture_iosurface(tex, GL_RGBA8, 16, 16);
    CHECK(id != 0u);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    // The colour comes out of a shader that takes a while, so that the mark
    // below, from a command buffer with nothing in it, would be early if the
    // two did not complete in order.
    const GLuint slow = gpu::program(
        "#version 430 core\nin vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n",
        "#version 430 core\nuniform int count;\nout vec4 color;\nvoid main() {\n"
        "    float x = gl_FragCoord.x * 0.01;\n"
        "    for (int i = 0; i < count; ++i) x = fract(sin(x) * 43758.5453 + 0.1);\n"
        "    color = vec4(0.25, 0.75, x >= 0.0 ? 1.0 : 0.0, 1.0); }\n");
    const GLuint vao = gpu::quad();
    glViewport(0, 0, 16, 16);
    glUseProgram(slow);
    glUniform1i(glGetUniformLocation(slow, "count"), 60000);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glUseProgram(0);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glFlush();

    // Switch to an idle shared context (like MetalVR's worker_rc on xrEndFrame) and mark+wait.
    CHECK(wmgl_make_current(c2, f1.surface, f1.surface));
    const uint64_t mark = wmgl_mark_frame();
    // The thread that waits needs no context.
    bool waited = false;
    std::thread([&] { waited = wmgl_wait_frame_mark(mark, 10000) != 0; }).join();
    CHECK(waited);
    CHECK_EQ(wmgl_mark_frame(), 0ull);  // nothing runs any more
    const std::vector<uint8_t> pixels = readIOSurfaceRGBA8(id, 16, 16);
    CHECK_EQ(pixels.size(), static_cast<size_t>(16 * 16 * 4));
    if (pixels.size() == 16 * 16 * 4) {
        const uint8_t want[4] = {64, 191, 255, 255};
        CHECK(gpu::near(&pixels[0], want, 2));
    }

    CHECK(wmgl_make_current(f1.context, f1.surface, f1.surface));
    glDeleteProgram(slow);
    glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    wmgl_make_current(nullptr, nullptr, nullptr);
    wmgl_context_destroy(c2);
}
#endif  // TARGET_OS_OSX
