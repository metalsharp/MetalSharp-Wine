// New storage's first contents (texture_storage.mm initStorage), when a
// program makes a great many textures before anything commits.
#include <algorithm>
#include <vector>

#include "gpu.h"

namespace {

// Bytes of `texels` (RGBA8) that are not `want`.
int wrongBytes(const std::vector<uint8_t>& texels, const uint8_t want[4]) {
    int wrong = 0;
    for (size_t i = 0; i < texels.size(); ++i) wrong += texels[i] != want[i % 4];
    return wrong;
}

}  // namespace

// Minecraft's resource loading: every sprite of an atlas is a texture of its
// own, defined without data and then uploaded, before the first draw. A 16x16
// texture has 5 levels to initialise: 125000 render passes here. In one
// command buffer, Metal aborted the process ("Failed to allocate
// IOGPUDeviceShmem") encoding about 97000, and failed the command buffer
// (losing the uploads) from less than half as many.
TEST(gpu_storage_init_many_textures_without_flush) {
    gpu::Fixture fixture;
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    constexpr int kTextures = 25000, kSize = 16;
    std::vector<GLuint> tex(kTextures);
    glGenTextures(kTextures, tex.data());
    std::vector<uint8_t> texels(kSize * kSize * 4);
    const auto colour = [](int i, int c) { return static_cast<uint8_t>(c == 3 ? 255 : (i >> (c * 8)) & 0xff); };
    for (int i = 0; i < kTextures; ++i) {
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, kSize, kSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        for (size_t b = 0; b < texels.size(); ++b) texels[b] = colour(i, static_cast<int>(b % 4));
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, kSize, kSize, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    }
    int wrong = 0;
    for (int i = 0; i < kTextures; i += 499) {
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
        const uint8_t want[4] = {colour(i, 0), colour(i, 1), colour(i, 2), 255};
        wrong += wrongBytes(texels, want) != 0;
    }
    CHECK_EQ(wrong, 0);
    CHECK_GL();
    glDeleteTextures(kTextures, tex.data());
}

// Texels no upload wrote read as zero, and as one in the alpha of a format
// without it, on either side of each command buffer the initialisation is
// split into (3 passes a texture: boundaries fall inside textures too). The
// memory is dirtied first, so that it does not read as zero by chance.
TEST(gpu_storage_init_keeps_unwritten_texels_zero) {
    gpu::Fixture fixture;
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    constexpr int kTextures = 700, kSize = 4;
    std::vector<GLuint> tex(kTextures);
    std::vector<uint8_t> texels(kSize * kSize * 4, 0xab);
    for (int round = 0; round < 2; ++round) {
        glGenTextures(kTextures, tex.data());
        for (int i = 0; i < kTextures; ++i) {
            glBindTexture(GL_TEXTURE_2D, tex[i]);
            const GLenum internal = i % 2 ? GL_RGB8 : GL_RGBA8;
            for (int level = 0; level < 3; ++level)
                glTexImage2D(GL_TEXTURE_2D, level, static_cast<GLint>(internal), kSize >> level, kSize >> level, 0, GL_RGBA,
                             GL_UNSIGNED_BYTE, round ? nullptr : texels.data());
            const uint8_t red[4] = {255, 0, 0, 255};
            if (round) glTexSubImage2D(GL_TEXTURE_2D, 0, 1, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, red);
        }
        if (!round) {
            glFinish();
            glDeleteTextures(kTextures, tex.data());
        }
    }
    int wrong = 0;
    for (int i = 0; i < kTextures; ++i) {
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        const uint8_t alpha = i % 2 ? 255 : 0;
        for (int level = 0; level < 3; ++level) {
            const int size = kSize >> level;
            std::vector<uint8_t> back(static_cast<size_t>(size) * size * 4);
            glGetTexImage(GL_TEXTURE_2D, level, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
            for (int t = 0; t < size * size; ++t) {
                const bool written = level == 0 && t == 2 * kSize + 1;
                const uint8_t want[4] = {static_cast<uint8_t>(written ? 255 : 0), 0, 0, static_cast<uint8_t>(written ? 255 : alpha)};
                for (int c = 0; c < 4; ++c) wrong += back[static_cast<size_t>(t * 4 + c)] != want[c];
            }
        }
    }
    CHECK_EQ(wrong, 0);
    CHECK_GL();
    glDeleteTextures(kTextures, tex.data());
}

// One texture can take more passes than a command buffer is given: a volume
// has one for each plane of each level (512 + 256 + ... here).
TEST(gpu_storage_init_volume_over_several_command_buffers) {
    gpu::Fixture fixture;
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    constexpr int kDepth = 512;
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_3D, tex);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 4, 4, kDepth, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    const std::vector<uint8_t> plane(4 * 4 * 4, 0x5a);
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 300, 4, 4, 1, GL_RGBA, GL_UNSIGNED_BYTE, plane.data());
    std::vector<uint8_t> back(4 * 4 * 4 * kDepth);
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
    int wrong = 0;
    for (size_t i = 0; i < back.size(); ++i) wrong += back[i] != (i / plane.size() == 300 ? 0x5a : 0);
    CHECK_EQ(wrong, 0);
    CHECK_GL();
    glDeleteTextures(1, &tex);
}

// Textures made and uploaded between the draws of a frame: the draws keep
// their order, their render pass goes on, and each samples what was uploaded
// for it.
TEST(gpu_storage_init_inside_a_render_pass) {
    gpu::Fixture fixture;
    CHECK(fixture.ok);
    if (!fixture.ok) return;
    const GLuint p = gpu::program("#version 330 core\nin vec2 position;\nvoid main() { gl_Position = vec4(position, 0.0, 1.0); }\n",
                                  "#version 330 core\nuniform sampler2D t;\nout vec4 color;\n"
                                  "void main() { color = texelFetch(t, ivec2(0), 0); }\n");
    const GLuint vao = gpu::quad();
    glUseProgram(p);
    glBindVertexArray(vao);
    glUniform1i(glGetUniformLocation(p, "t"), 0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    constexpr int kDraws = 64, kPerDraw = 20;
    std::vector<GLuint> tex(kDraws * kPerDraw);
    glGenTextures(static_cast<GLsizei>(tex.size()), tex.data());
    const std::vector<uint8_t> junk(16 * 16 * 4, 0x33);
    gpu::Counters counters;
    for (int d = 0; d < kDraws; ++d) {
        for (int i = 0; i < kPerDraw; ++i) {
            glBindTexture(GL_TEXTURE_2D, tex[static_cast<size_t>(d * kPerDraw + i)]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 16, 16, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, junk.data());
        }
        const uint8_t mine[4] = {static_cast<uint8_t>(d * 3), 200, static_cast<uint8_t>(255 - d), 255};
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, mine);
        glScissor(d, 0, 64 - d, 64);  // each draw covers the right part of the one before
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    }
    CHECK_EQ(counters["commits"], 0ull);
    const std::vector<uint8_t> row = gpu::readRGBA8(0, 7, 64, 1);
    int wrong = 0;
    for (int d = 0; d < kDraws; ++d) {
        const uint8_t want[4] = {static_cast<uint8_t>(d * 3), 200, static_cast<uint8_t>(255 - d), 255};
        wrong += !gpu::near(&row[static_cast<size_t>(d) * 4], want, 0);
    }
    CHECK_EQ(wrong, 0);
    CHECK_GL();
    glDisable(GL_SCISSOR_TEST);
    glDeleteTextures(static_cast<GLsizei>(tex.size()), tex.data());
    glDeleteProgram(p);
}
