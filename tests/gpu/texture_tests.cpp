// Texture specification, sampling and read-back.
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "gpu.h"

namespace {

const char* kQuadVs = R"(#version 330 core
in vec2 position;
out vec2 uv;
void main() { uv = position * 0.5 + 0.5; gl_Position = vec4(position, 0.0, 1.0); })";

// Draws `fs` over the whole framebuffer and returns the centre pixel.
std::vector<uint8_t> drawAndRead(const char* fs, int x = 32, int y = 32) {
    GLuint p = gpu::program(kQuadVs, fs);
    GLuint vao = gpu::quad();
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "tex"), 0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    auto pixel = gpu::readRGBA8(x, y, 1, 1);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    return pixel;
}

GLuint texture2D(GLenum internalFormat, int w, int h, GLenum format, GLenum type, const void* data) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, static_cast<GLint>(internalFormat), w, h, 0, format, type, data);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return tex;
}

}  // namespace

GPU_TEST(gpu_texture_rgba8_sample) {
    const uint8_t texels[4 * 4] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255};
    GLuint tex = texture2D(GL_RGBA8, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D tex; out vec4 o;
void main() { o = texture(tex, uv); })";
    // Texel (0, 0) is the bottom-left quarter.
    const uint8_t red[4] = {255, 0, 0, 255}, white[4] = {255, 255, 255, 255};
    CHECK(gpu::near(drawAndRead(fs, 8, 8).data(), red));
    CHECK(gpu::near(drawAndRead(fs, 56, 56).data(), white));
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_formats_roundtrip) {
    struct Case { GLenum internal, format, type; int bytes; };
    const Case cases[] = {
        {GL_R8, GL_RED, GL_UNSIGNED_BYTE, 1},       {GL_RG8, GL_RG, GL_UNSIGNED_BYTE, 2},
        {GL_RGB8, GL_RGB, GL_UNSIGNED_BYTE, 3},     {GL_RGBA16F, GL_RGBA, GL_FLOAT, 16},
        {GL_R32F, GL_RED, GL_FLOAT, 4},             {GL_RGBA8UI, GL_RGBA_INTEGER, GL_UNSIGNED_BYTE, 4},
        {GL_R32I, GL_RED_INTEGER, GL_INT, 4},       {GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, 4},
        {GL_SRGB8_ALPHA8, GL_RGBA, GL_UNSIGNED_BYTE, 4}, {GL_DEPTH_COMPONENT32F, GL_DEPTH_COMPONENT, GL_FLOAT, 4},
        {GL_DEPTH24_STENCIL8, GL_DEPTH_STENCIL, GL_UNSIGNED_INT_24_8, 4},
    };
    for (const Case& c : cases) {
        const int w = 5, h = 3;
        std::vector<uint8_t> in(static_cast<size_t>(w) * h * c.bytes), out(in.size(), 0xcd);
        for (size_t i = 0; i < in.size(); ++i) in[i] = static_cast<uint8_t>((i * 37 + 11) & 0xff);
        if (c.type == GL_FLOAT) {
            auto* f = reinterpret_cast<float*>(in.data());
            for (size_t i = 0; i < in.size() / 4; ++i) f[i] = c.internal == GL_DEPTH_COMPONENT32F ? (i % 7) / 7.0f : i * 0.25f;
        }
        if (c.internal == GL_DEPTH24_STENCIL8) {
            // Depth is 24-bit; keep values exactly representable through the float storage.
            auto* v = reinterpret_cast<uint32_t*>(in.data());
            for (size_t i = 0; i < in.size() / 4; ++i) v[i] = (static_cast<uint32_t>(i * 4096) << 8) | (i & 0xff);
        }
        GLuint tex = texture2D(c.internal, w, h, c.format, c.type, in.data());
        CHECK_GL();
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, c.format, c.type, out.data());
        CHECK_GL();
        const bool equal = in == out;
        if (!equal) std::fprintf(stderr, "  round trip mismatch for internal format 0x%x\n", c.internal);
        CHECK(equal);
        glDeleteTextures(1, &tex);
    }
}

GPU_TEST(gpu_texture_rgb_alpha_is_one) {
    const uint8_t texel[3] = {10, 20, 30};
    GLuint tex = texture2D(GL_RGB8, 1, 1, GL_RGB, GL_UNSIGNED_BYTE, texel);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D tex; out vec4 o;
void main() { o = texture(tex, uv); })";
    const uint8_t want[4] = {10, 20, 30, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), want));
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_integer_sampler) {
    const uint32_t texel = 4000000000u;
    GLuint tex = texture2D(GL_R32UI, 1, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, &texel);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform usampler2D tex; out vec4 o;
void main() { o = texture(tex, uv).r == 4000000000u ? vec4(0, 1, 0, 1) : vec4(1, 0, 0, 1); })";
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), green));
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_swizzle_and_sampler_object) {
    const uint8_t texel[4 * 4] = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
    GLuint tex = texture2D(GL_RGBA8, 2, 2, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_ZERO);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_G, GL_RED);
    // The texture alone is incomplete (mipmapped min filter, level 1 missing) but
    // the sampler object overrides the filter.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    GLuint sampler = 0;
    glGenSamplers(1, &sampler);
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glBindSampler(0, sampler);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D tex; out vec4 o;
void main() { o = texture(tex, uv); })";
    const uint8_t want[4] = {0, 255, 0, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), want));
    glBindSampler(0, 0);
    // Without the sampler the texture is incomplete and samples (0, 0, 0, 1).
    const uint8_t black[4] = {0, 0, 0, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), black));
    glDeleteSamplers(1, &sampler);
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_generate_mipmap) {
    std::vector<uint8_t> texels(4 * 4 * 4);
    for (int i = 0; i < 16; ++i) {
        const bool white = (i % 2) == ((i / 4) % 2);
        for (int c = 0; c < 3; ++c) texels[i * 4 + c] = white ? 255 : 0;
        texels[i * 4 + 3] = 255;
    }
    GLuint tex = texture2D(GL_RGBA8, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    glGenerateMipmap(GL_TEXTURE_2D);
    GLint w = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 2, GL_TEXTURE_WIDTH, &w);
    CHECK_EQ(w, 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D tex; out vec4 o;
void main() { o = textureLod(tex, uv, 2.0); })";
    const auto pixel = drawAndRead(fs);
    CHECK(pixel[0] > 100 && pixel[0] < 155);
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_array_and_3d) {
    std::vector<uint8_t> layers(2 * 2 * 3 * 4);
    for (int layer = 0; layer < 3; ++layer)
        for (int i = 0; i < 4; ++i) {
            uint8_t* t = &layers[(layer * 4 + i) * 4];
            t[0] = static_cast<uint8_t>(layer * 100);
            t[1] = 7;
            t[2] = 9;
            t[3] = 255;
        }
    GLuint tex[2];
    glGenTextures(2, tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex[0]);
    glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_RGBA8, 2, 2, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, layers.data());
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2DArray tex; out vec4 o;
void main() { o = texture(tex, vec3(uv, 2.0)); })";
    auto pixel = drawAndRead(fs);
    CHECK_EQ(static_cast<int>(pixel[0]), 200);
    glBindTexture(GL_TEXTURE_3D, tex[1]);
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 2, 2, 3, 0, GL_RGBA, GL_UNSIGNED_BYTE, layers.data());
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    std::vector<uint8_t> out(layers.size());
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, out.data());
    CHECK(out == layers);
    const char* fs3 = R"(#version 330 core
in vec2 uv; uniform sampler3D tex; out vec4 o;
void main() { o = texture(tex, vec3(uv, 0.5)); })";
    pixel = drawAndRead(fs3);
    CHECK_EQ(static_cast<int>(pixel[0]), 100);
    glDeleteTextures(2, tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_buffer) {
    const float values[4] = {0.0f, 0.25f, 0.5f, 1.0f};
    GLuint buffer = 0, tex = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TEXTURE_BUFFER, buffer);
    glBufferData(GL_TEXTURE_BUFFER, sizeof(values), values, GL_STATIC_DRAW);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_BUFFER, tex);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32F, buffer);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform samplerBuffer tex; out vec4 o;
void main() { o = vec4(texelFetch(tex, 3).r, texelFetch(tex, 1).r, 0, 1); })";
    const uint8_t want[4] = {255, 64, 0, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), want));
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &buffer);
    CHECK_GL();
}

GPU_TEST(gpu_texture_rgtc_roundtrip) {
    // One BC4 block: endpoints 255 and 0, all indices 0 -> red 255.
    const uint8_t block[8] = {255, 0, 0, 0, 0, 0, 0, 0};
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RED_RGTC1, 4, 4, 0, sizeof(block), block);
    CHECK_GL();
    GLint compressed = 0, size = 0;
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED, &compressed);
    glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_COMPRESSED_IMAGE_SIZE, &size);
    CHECK_EQ(compressed, 1);
    CHECK_EQ(size, 8);
    uint8_t out[8] = {};
    glGetCompressedTexImage(GL_TEXTURE_2D, 0, out);
    CHECK(std::memcmp(out, block, 8) == 0);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D tex; out vec4 o;
void main() { o = texture(tex, uv); })";
    const uint8_t want[4] = {255, 0, 0, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), want));
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

// S3TC and RGTC blocks of every kind against a reference decoder: on a GPU
// without BC texture compression (WINEMETALGL_BC_TEXTURES=0 forces it) S3TC
// is transcoded to ASTC and RGTC decoded on upload, and the texels must stay
// what the blocks say, or as near as ASTC holds DXT3 and DXT5. A three-colour
// block's transparent texels are checked for their alpha only (as ASTC they
// keep a colour).
GPU_TEST(gpu_texture_bc_blocks_match_reference) {
    const int kSide = 32, kBlocks = (kSide / 4) * (kSide / 4);
    uint32_t seed = 12345;
    auto next = [&] { return seed = seed * 1664525u + 1013904223u; };
    auto bc1Reference = [](const uint8_t* in, bool fourColors, uint8_t out[16][4]) {
        const int c0 = in[0] | in[1] << 8, c1 = in[2] | in[3] << 8;
        double p[4][4];
        for (int i = 0; i < 2; ++i) {
            const int c = i ? c1 : c0;
            p[i][0] = ((c >> 11) & 31) / 31.0, p[i][1] = ((c >> 5) & 63) / 63.0, p[i][2] = (c & 31) / 31.0, p[i][3] = 1.0;
        }
        const bool four = fourColors || c0 > c1;
        for (int k = 0; k < 4; ++k) {
            p[2][k] = four ? (2 * p[0][k] + p[1][k]) / 3 : (p[0][k] + p[1][k]) / 2;
            p[3][k] = four ? (p[0][k] + 2 * p[1][k]) / 3 : 0.0;
        }
        const uint32_t bits = in[4] | in[5] << 8 | in[6] << 16 | static_cast<uint32_t>(in[7]) << 24;
        for (int i = 0; i < 16; ++i)
            for (int k = 0; k < 4; ++k) out[i][k] = static_cast<uint8_t>(std::lround(p[(bits >> (2 * i)) & 3][k] * 255.0));
    };
    auto bc4Reference = [](const uint8_t* in, uint8_t out[16]) {
        const int r0 = in[0], r1 = in[1];
        double p[8] = {static_cast<double>(r0), static_cast<double>(r1)};
        if (r0 > r1) {
            for (int k = 1; k <= 6; ++k) p[k + 1] = ((7 - k) * r0 + k * r1) / 7.0;
        } else {
            for (int k = 1; k <= 4; ++k) p[k + 1] = ((5 - k) * r0 + k * r1) / 5.0;
            p[6] = 0.0, p[7] = 255.0;
        }
        uint64_t bits = 0;
        for (int b = 0; b < 6; ++b) bits |= static_cast<uint64_t>(in[2 + b]) << (8 * b);
        for (int i = 0; i < 16; ++i) out[i] = static_cast<uint8_t>(std::lround(p[(bits >> (3 * i)) & 7]));
    };
    enum Shape { Random, OneAlpha, OneColor, NarrowAlpha };
    struct Case {
        GLenum format;
        int blockBytes;
        int tolerance;
        Shape shape = Random;
    };
    // Every Mac's GPU has BC; an iPhone's is taken not to (the looser bound
    // holds with BC too).
    bool bc = false;
#if defined(__APPLE__) && TARGET_OS_OSX
    const char* forced = std::getenv("WINEMETALGL_BC_TEXTURES");
    bc = !(forced && (forced[0] == '0' || !std::strcmp(forced, "rgba")));
#endif
    // DXT3 and DXT5 as ASTC: a block of one alpha is held as DXT1 is, one of
    // one colour nearly; any other has 4 alpha levels for its 16 or 8, close
    // only where its alpha varies little.
    const int loose = bc ? 2 : 36;
    // BC1 as ASTC: 8-bit endpoints and weights of 21/64 and 43/64 for thirds
    // (7-bit endpoints with transparent texels). GPUs with BC interpolate
    // BC2's and BC3's colours a little differently from the reference.
    for (const Case& c : {Case{GL_COMPRESSED_RGBA_S3TC_DXT1_EXT, 8, 3}, Case{GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 3},
                          Case{GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 16, loose}, Case{GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, loose},
                          Case{GL_COMPRESSED_RGBA_S3TC_DXT3_EXT, 16, 3, OneAlpha},
                          Case{GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, 3, OneAlpha},
                          Case{GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, 3, OneColor},
                          Case{GL_COMPRESSED_RGBA_S3TC_DXT5_EXT, 16, 8, NarrowAlpha}, Case{GL_COMPRESSED_RG_RGTC2, 16, 1}}) {
        std::vector<uint8_t> blocks(static_cast<size_t>(kBlocks) * c.blockBytes);
        for (uint8_t& b : blocks) b = static_cast<uint8_t>(next() >> 24);
        for (int n = 0; n < kBlocks && c.shape != Random; ++n) {
            uint8_t* b = &blocks[static_cast<size_t>(n) * 16];
            if (c.shape == OneAlpha && c.format == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT) {
                std::memset(b, (b[0] & 15) * 17, 8);
            } else if (c.shape == OneAlpha) {
                std::memset(b + 2, 0, 6);
            } else {
                // The eight-value alpha mode (the first above the second),
                // whose values lie on a line.
                if (c.shape == OneColor) b[10] = b[8], b[11] = b[9];
                else b[1] = static_cast<uint8_t>(std::clamp(b[0] + static_cast<int>(next() >> 24) % 41 - 20, 0, 255));
                if (b[0] < b[1]) std::swap(b[0], b[1]);
                if (b[0] == b[1]) b[0] = static_cast<uint8_t>(b[0] ? b[0] : 1), b[1] = static_cast<uint8_t>(b[0] - 1);
            }
        }
        if (c.blockBytes == 8) {
            // A third each: four colours, three colours without and with
            // transparent texels (none in the RGB format, where they are
            // black: see gpu_texture_dxt1_rgb_black_texels).
            for (int n = 0; n < kBlocks; ++n) {
                uint8_t* b = &blocks[static_cast<size_t>(n) * 8];
                int c0 = b[0] | b[1] << 8, c1 = b[2] | b[3] << 8;
                const bool four = n % 3 == 0;
                if ((c0 > c1) != four) std::swap(c0, c1);
                if (c0 == c1) c0 = four ? c0 | 1 : c0, c1 = four ? c1 & ~1 : c1;
                b[0] = static_cast<uint8_t>(c0), b[1] = static_cast<uint8_t>(c0 >> 8);
                b[2] = static_cast<uint8_t>(c1), b[3] = static_cast<uint8_t>(c1 >> 8);
                if (n % 3 == 1 || (n % 3 == 2 && c.format == GL_COMPRESSED_RGB_S3TC_DXT1_EXT))
                    for (int k = 4; k < 8; ++k)  // no index 3
                        for (int i = 0; i < 4; ++i)
                            if (((b[k] >> (2 * i)) & 3) == 3) b[k] = static_cast<uint8_t>(b[k] & ~(1 << (2 * i)));
            }
        }
        std::vector<uint8_t> want(static_cast<size_t>(kSide) * kSide * 4, 0);
        for (int n = 0; n < kBlocks; ++n) {
            const uint8_t* b = &blocks[static_cast<size_t>(n) * c.blockBytes];
            uint8_t texels[16][4] = {};
            if (c.format == GL_COMPRESSED_RG_RGTC2) {
                uint8_t r[16], g[16];
                bc4Reference(b, r);
                bc4Reference(b + 8, g);
                for (int i = 0; i < 16; ++i) texels[i][0] = r[i], texels[i][1] = g[i], texels[i][2] = 0, texels[i][3] = 255;
            } else {
                const bool bc1 = c.blockBytes == 8;
                bc1Reference(bc1 ? b : b + 8, !bc1, texels);
                if (c.format == GL_COMPRESSED_RGBA_S3TC_DXT3_EXT)
                    for (int i = 0; i < 16; ++i) texels[i][3] = static_cast<uint8_t>(((b[i / 2] >> (4 * (i % 2))) & 15) * 17);
                if (c.format == GL_COMPRESSED_RGBA_S3TC_DXT5_EXT) {
                    uint8_t a[16];
                    bc4Reference(b, a);
                    for (int i = 0; i < 16; ++i) texels[i][3] = a[i];
                }
            }
            const int bx = n % (kSide / 4), by = n / (kSide / 4);
            for (int i = 0; i < 16; ++i)
                std::memcpy(&want[(static_cast<size_t>(by * 4 + i / 4) * kSide + bx * 4 + i % 4) * 4], texels[i], 4);
        }
        GLuint tex = 0;
        glGenTextures(1, &tex);
        glBindTexture(GL_TEXTURE_2D, tex);
        glCompressedTexImage2D(GL_TEXTURE_2D, 0, c.format, kSide, kSide, 0, static_cast<GLsizei>(blocks.size()), blocks.data());
        CHECK_GL();
        std::vector<uint8_t> got(want.size(), 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 1);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        CHECK_GL();
        int worst = 0, wrongAlpha = 0;
        for (size_t i = 0; i < want.size(); i += 4) {
            if (c.blockBytes == 8 && want[i + 3] == 0) {
                wrongAlpha += got[i + 3] != 0;
                continue;
            }
            for (int k = 0; k < 4; ++k) worst = std::max(worst, std::abs(static_cast<int>(got[i + k]) - static_cast<int>(want[i + k])));
        }
        if (std::getenv("WMGL_TEST_VERBOSE"))
            std::fprintf(stderr, "  format 0x%x shape %d: worst difference %d\n", c.format, c.shape, worst);
        CHECK(worst <= c.tolerance);
        CHECK_EQ(wrongAlpha, 0);
        if (worst > c.tolerance || wrongAlpha)
            std::fprintf(stderr, "  format 0x%x: worst difference %d (allowed %d), %d transparent texels not transparent\n", c.format,
                         worst, c.tolerance, wrongAlpha);
        // A block-aligned update goes the same way.
        glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 4, 8, 4, 4, c.format, c.blockBytes, blocks.data());
        CHECK_GL();
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got.data());
        int subWorst = 0;
        for (int y = 0; y < 4; ++y)
            for (int x = 0; x < 4; ++x) {
                const uint8_t* g = &got[(static_cast<size_t>(8 + y) * kSide + 4 + x) * 4];
                const uint8_t* w = &want[(static_cast<size_t>(y) * kSide + x) * 4];
                if (c.blockBytes == 8 && w[3] == 0) continue;
                for (int k = 0; k < 4; ++k) subWorst = std::max(subWorst, std::abs(static_cast<int>(g[k]) - static_cast<int>(w[k])));
            }
        CHECK(subWorst <= c.tolerance);
        glDeleteTextures(1, &tex);
        CHECK_GL();
    }
}

// An RGB-format DXT1 block of three colours whose fourth entry is used:
// opaque black. Without BC on the GPU the texture's levels are ASTC until
// such a block arrives, which ASTC cannot hold; the texture then keeps
// RGBA8, with the levels it already had (WINEMETALGL_BC_TEXTURES=0).
GPU_TEST(gpu_texture_dxt1_rgb_black_texels) {
    const uint8_t red[8] = {0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0};    // four colours (red > blue), all red
    const uint8_t black[8] = {0x1F, 0x00, 0x00, 0xF8, 3, 0, 0, 0};  // three colours: texel 0 black, the rest blue
    const uint8_t green[8] = {0xE0, 0x07, 0x00, 0x00, 0, 0, 0, 0};  // four colours, all green
    uint8_t level0[4 * 8];
    for (int i = 0; i < 4; ++i) std::memcpy(level0 + i * 8, red, 8);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, 8, 0, sizeof(level0), level0);
    glCompressedTexImage2D(GL_TEXTURE_2D, 2, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 2, 2, 0, 8, green);
    glCompressedTexImage2D(GL_TEXTURE_2D, 3, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 1, 1, 0, 8, green);
    uint8_t got[8 * 8 * 4] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got);  // the levels so far are in use
    CHECK_GL();
    glCompressedTexImage2D(GL_TEXTURE_2D, 1, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 4, 4, 0, 8, black);
    CHECK_GL();
    const uint8_t kRed[4] = {255, 0, 0, 255}, kBlue[4] = {0, 0, 255, 255}, kBlack[4] = {0, 0, 0, 255}, kGreen[4] = {0, 255, 0, 255};
    glGetTexImage(GL_TEXTURE_2D, 1, GL_RGBA, GL_UNSIGNED_BYTE, got);
    CHECK(gpu::near(got, kBlack, 0));
    for (int i = 1; i < 16; ++i) CHECK(gpu::near(got + i * 4, kBlue, 1));
    // The levels uploaded before it are kept.
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got);
    for (int i = 0; i < 64; i += 9) CHECK(gpu::near(got + i * 4, kRed, 3));
    glGetTexImage(GL_TEXTURE_2D, 3, GL_RGBA, GL_UNSIGNED_BYTE, got);
    CHECK(gpu::near(got, kGreen, 3));
    // Sampled, the black texel is black.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST_MIPMAP_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 1);
    const char* fs = R"(#version 330 core
uniform sampler2D tex; out vec4 o;
void main() { o = texelFetch(tex, ivec2(0, 0), 0); })";
    CHECK(gpu::near(drawAndRead(fs).data(), kBlack, 0));
    // Later uploads to it stay right, with and without such blocks.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 4, 4, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, black);
    glCompressedTexSubImage2D(GL_TEXTURE_2D, 0, 0, 4, 4, 4, GL_COMPRESSED_RGB_S3TC_DXT1_EXT, 8, green);
    CHECK_GL();
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, got);
    CHECK(gpu::near(got + (4 * 8 + 4) * 4, kBlack, 0));
    CHECK(gpu::near(got + (4 * 8 + 5) * 4, kBlue, 1));
    CHECK(gpu::near(got + (4 * 8 + 0) * 4, kGreen, 1));
    CHECK(gpu::near(got, kRed, 3));
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_errors) {
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, -1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_SHORT_5_6_5, nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8UI, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindTexture(GL_TEXTURE_3D, tex);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindTexture(GL_TEXTURE_2D, 12345);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_ENUM));
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, -1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    // Proxy: too large is not an error, it zeroes the proxy image.
    glTexImage2D(GL_PROXY_TEXTURE_2D, 0, GL_RGBA8, 1 << 20, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_GL();
    GLint w = -1;
    glGetTexLevelParameteriv(GL_PROXY_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
    CHECK_EQ(w, 0);
    CHECK(glIsTexture(tex));
    glDeleteTextures(1, &tex);
    CHECK(!glIsTexture(tex));
    CHECK_GL();
}

GPU_TEST(gpu_texture_rectangle_fetch) {
    const uint8_t texels[4] = {32, 64, 96, 128};
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_RECTANGLE, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_RECTANGLE, 0, GL_R8, 2, 2, 0, GL_RED, GL_UNSIGNED_BYTE, texels);
    CHECK_GL();
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2DRect tex; out vec4 o;
void main() { o = vec4(texelFetch(tex, ivec2(1, 0)).r, texture(tex, vec2(0.5, 1.5)).r, 0, 1); })";
    const uint8_t want[4] = {64, 96, 0, 255};
    CHECK(gpu::near(drawAndRead(fs).data(), want));
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

GPU_TEST(gpu_texture_multisample_integer_fetch) {
    // Render into a multisampled RGB10_A2UI texture, then fetch a sample with usampler2DMS.
    GLuint ms = 0, fb = 0;
    glGenTextures(1, &ms);
    glBindTexture(GL_TEXTURE_2D_MULTISAMPLE, ms);
    glTexImage2DMultisample(GL_TEXTURE_2D_MULTISAMPLE, 4, GL_RGB10_A2UI, 8, 8, GL_TRUE);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D_MULTISAMPLE, ms, 0);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    const char* writeFs = R"(#version 330 core
out uvec4 o;
void main() { o = uvec4(4u, 5u, 6u, 1u); })";
    GLuint writer = gpu::program(R"(#version 330 core
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })", writeFs);
    GLuint vao = gpu::quad();
    glViewport(0, 0, 8, 8);
    glUseProgram(writer);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 64, 64);
    const char* readFs = R"(#version 330 core
in vec2 uv; uniform usampler2DMS tex; out vec4 o;
void main() { uvec4 v = texelFetch(tex, ivec2(2, 2), 1); o = vec4(float(v.r) / 8.0, float(v.g) / 8.0, float(v.b) / 8.0, 1.0); })";
    const uint8_t want[4] = {128, 159, 191, 255};
    CHECK(gpu::near(drawAndRead(readFs).data(), want, 2));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(writer);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &ms);
    CHECK_GL();
}

GPU_TEST(gpu_texture_lod_bias_vertex) {
    // TEXTURE_LOD_BIAS applies to explicit-LOD lookups too (GL 3.3 section 3.8.11).
    static const uint8_t colors[9][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {255, 255, 0}, {0, 255, 255},
                                         {255, 0, 255}, {255, 128, 128}, {128, 255, 128}, {128, 128, 255}};
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int level = 0, size = 256; level <= 8; ++level, size >>= 1) {
        std::vector<uint8_t> data(static_cast<size_t>(size) * size * 3);
        for (size_t i = 0; i < data.size(); i += 3) std::memcpy(&data[i], colors[level], 3);
        glTexImage2D(GL_TEXTURE_2D, level, GL_RGB, size, size, 0, GL_RGB, GL_UNSIGNED_BYTE, data.data());
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    const float bias = 2.519684f;
    glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_LOD_BIAS, &bias);
    GLuint p = gpu::program(R"(#version 330 core
in vec2 position; out vec4 tex; uniform sampler2D texture0; uniform float lodbase;
void main() { gl_Position = vec4(position, 0.0, 1.0); tex = textureLod(texture0, position * 0.5 + 0.5, lodbase); })",
                            R"(#version 330 core
in vec4 tex; out vec4 frag; void main() { frag = tex; })");
    glUseProgram(p);
    glUniform1f(glGetUniformLocation(p, "lodbase"), 0.0f);
    GLuint vao = gpu::quad();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(0, 0, 1, 1);
    const uint8_t want[4] = {132, 132, 122, 255};
    CHECK(gpu::near(px.data(), want, 5));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

// Uploads between draws of one pass: a texture the command buffer has
// sampled gets the upload in order (the draw before it sees the old texels),
// one it has not used may get it ahead (the draw after it sees the new).
GPU_TEST(gpu_texture_upload_between_draws_keeps_order) {
    static const char* vs = R"(#version 330
in vec2 position;
uniform float x;
out vec2 uv;
void main() { uv = vec2(0.5); gl_Position = vec4(position.x * 0.25 + x, position.y, 0.0, 1.0); })";
    static const char* fs = R"(#version 330
in vec2 uv;
uniform sampler2D tex;
out vec4 o;
void main() { o = texture(tex, uv); })";
    GLuint p = gpu::program(vs, fs);
    GLuint vao = gpu::quad();
    const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255}, blue[4] = {0, 0, 255, 255};
    GLuint tex[2];
    glGenTextures(2, tex);
    for (GLuint t : tex) {
        glBindTexture(GL_TEXTURE_2D, t);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, red);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glFinish();
    glUseProgram(p);
    glBindVertexArray(vao);
    const GLint x = glGetUniformLocation(p, "x");
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    // tex[0]: sampled, then uploaded, then sampled again.
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glUniform1f(x, -0.75f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, green);
    glUniform1f(x, -0.25f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    // tex[1]: not used yet in this command buffer: uploaded, then sampled.
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, blue);
    glUniform1f(x, 0.25f);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    const int y = viewport[3] / 2, w = viewport[2];
    CHECK(gpu::near(gpu::readRGBA8(w * 1 / 8, y, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(w * 3 / 8, y, 1, 1).data(), green));
    CHECK(gpu::near(gpu::readRGBA8(w * 5 / 8, y, 1, 1).data(), blue));
    glDeleteTextures(2, tex);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// glTexSubImage2D from a pixel unpack buffer in the stored layout: a GPU
// copy in command order, after GPU writes to the buffer, with the unpack
// row length and skips applied.
GPU_TEST(gpu_texture_upload_from_unpack_buffer) {
    std::vector<uint32_t> texels(16 * 16);
    for (size_t i = 0; i < texels.size(); ++i) texels[i] = 0xff000000u | static_cast<uint32_t>(i * 2654435761u >> 8);
    GLuint source = 0, pbo = 0, tex = 0;
    glGenBuffers(1, &source);
    glBindBuffer(GL_COPY_READ_BUFFER, source);
    glBufferData(GL_COPY_READ_BUFFER, texels.size() * 4, texels.data(), GL_STATIC_DRAW);
    glGenBuffers(1, &pbo);
    glBindBuffer(GL_COPY_WRITE_BUFFER, pbo);
    glBufferData(GL_COPY_WRITE_BUFFER, texels.size() * 4, nullptr, GL_STREAM_DRAW);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, texels.size() * 4);  // GPU-written
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 8, 8);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 16);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 4);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 2);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 8, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
    std::vector<uint32_t> back(8 * 8);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, back.data());
    bool same = true;
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) same = same && back[static_cast<size_t>(y * 8 + x)] == texels[static_cast<size_t>((y + 2) * 16 + x + 4)];
    CHECK(same);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &pbo);
    glDeleteBuffers(1, &source);
    CHECK_GL();
}

// Depth comparisons clamp the reference to [0, 1] for fixed-point depth
// formats and not for floating-point ones (GL 4.6 section 8.23.1). Metal
// stores 24-bit depth as Depth32Float and compared it unclamped: OpenMW's
// shadow maps (DEPTH_COMPONENT24) shadowed everything beyond their far plane
// (issue #42). texture, textureProj and textureGather, past both ends.
GPU_TEST(gpu_texture_shadow_reference_clamp) {
    GLuint p = gpu::program(R"(#version 400 core
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })",
                            R"(#version 400 core
uniform sampler2DShadow shadow;
uniform float ref;
out vec4 o;
void main() {
    o = vec4(texture(shadow, vec3(0.5, 0.5, ref)), textureProj(shadow, vec4(1.0, 1.0, 2.0 * ref, 2.0)),
             textureGather(shadow, vec2(0.5), ref).x, 1.0);
})");
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "shadow"), 0);
    GLuint vao = gpu::quad();
    struct Case {
        float clear;
        GLenum func;
        float ref;
    } cases[] = {{1.0f, GL_LEQUAL, 1.5f}, {0.0f, GL_GEQUAL, -0.5f}};
    for (GLenum format : {GLenum(GL_DEPTH_COMPONENT16), GLenum(GL_DEPTH_COMPONENT24), GLenum(GL_DEPTH24_STENCIL8),
                          GLenum(GL_DEPTH_COMPONENT32F)}) {
        const bool fixedPoint = format != GL_DEPTH_COMPONENT32F;
        GLuint tex = 0, fb = 0;
        glGenTextures(1, &tex);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, tex);
        glTexStorage2D(GL_TEXTURE_2D, 1, format, 4, 4);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        glGenFramebuffers(1, &fb);
        for (const Case& c : cases) {
            glBindFramebuffer(GL_FRAMEBUFFER, fb);
            glFramebufferTexture2D(GL_FRAMEBUFFER, format == GL_DEPTH24_STENCIL8 ? GL_DEPTH_STENCIL_ATTACHMENT : GL_DEPTH_ATTACHMENT,
                                   GL_TEXTURE_2D, tex, 0);
            glClearDepth(c.clear);
            glClear(GL_DEPTH_BUFFER_BIT);
            glClearDepth(1.0);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, c.func);
            glUniform1f(glGetUniformLocation(p, "ref"), c.ref);
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
            const auto px = gpu::readRGBA8(32, 32, 1, 1);
            // Clamped, the reference equals the stored depth and the comparison passes.
            const uint8_t want = fixedPoint ? 255 : 0;
            for (int k = 0; k < 3; ++k)
                if (px[k] != want) {
                    std::printf("  format 0x%x, reference %g: lookup %d gave %d, want %d\n", format, c.ref, k, px[k], want);
                    CHECK(false);
                }
        }
        CHECK_GL();
        glDeleteFramebuffers(1, &fb);
        glDeleteTextures(1, &tex);
    }
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Samplers a program declares but never uses are inactive and take no
// texture slot, as in GL: Iris shader packs declare dozens through shared
// headers and use a few per program (Rethinking Voxels' prepare1 failed to
// link with "too many samplers in one stage").
GPU_TEST(gpu_texture_unused_samplers_inactive) {
    std::string fs = "#version 330 core\nin vec2 uv;\nout vec4 o;\n";
    for (int i = 0; i < 24; ++i) fs += "uniform sampler2D t" + std::to_string(i) + ";\n";
    fs += "void main() { o = vec4(texture(t3, uv).r * 0.0, texture(t20, uv).g, 0.0, 1.0); }\n";
    static const char* vs = R"(#version 330 core
in vec2 position;
out vec2 uv;
void main() { uv = position * 0.5 + 0.5; gl_Position = vec4(position, 0.0, 1.0); })";
    GLuint p = gpu::program(vs, fs.c_str());
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    CHECK(linked == GL_TRUE);
    if (!linked) return;
    const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    GLuint tex[2];
    glGenTextures(2, tex);
    for (int i = 0; i < 2; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        glBindTexture(GL_TEXTURE_2D, tex[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, i ? green : red);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    }
    glActiveTexture(GL_TEXTURE0);
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "t3"), 0);
    glUniform1i(glGetUniformLocation(p, "t20"), 1);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), green));
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(2, tex);
    glDeleteProgram(p);
    CHECK_GL();
}

// Foundry Mari's #version 330 viewport shaders (issue #88): a sampler array
// indexed by a uniform, and locals named dfdx and dfdy, which are Metal
// functions, next to the dFdx calls that become them.
GPU_TEST(gpu_texture_variable_indexed_sampler_array_330) {
    const uint8_t colors[3][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {0, 0, 255, 255}};
    GLuint tex[3];
    for (int i = 0; i < 3; ++i) {
        glActiveTexture(GL_TEXTURE0 + i);
        tex[i] = texture2D(GL_RGBA8, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, colors[i]);
    }
    glActiveTexture(GL_TEXTURE0);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D tiles[3]; uniform int layer; out vec4 o;
void main() {
    vec3 F = vec3(uv, 0.0);
    vec3 dfdx = dFdx(F);
    vec3 dfdy = dFdy(F);
    o = texture(tiles[layer], uv) + vec4(step(1.0, length(cross(dfdx, dfdy))) * 0.0);
})";
    GLuint p = gpu::program(kQuadVs, fs);
    GLuint vao = gpu::quad();
    glUseProgram(p);
    const GLint units[3] = {0, 1, 2};
    glUniform1iv(glGetUniformLocation(p, "tiles"), 3, units);
    for (int i = 0; i < 3; ++i) {
        glUniform1i(glGetUniformLocation(p, "layer"), i);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), colors[i]));
    }
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    glDeleteTextures(3, tex);
    CHECK_GL();
}

// Packed float textures (R11F_G11F_B10F, RGB9_E5) stay bit-exact for client
// uploads and cross-format glCopyImageSubData while render-target R11F_G11F_B10F
// textures render, mipmap, and sample cleanly without forcing PixelFormatView.
GPU_TEST(gpu_packed_float_bit_exact_and_render_target) {
    using PfnTexStorage2D = void (*)(GLenum, GLsizei, GLenum, GLsizei, GLsizei);
    using PfnCopyImageSubData = void (*)(GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint,
                                         GLint, GLint, GLsizei, GLsizei, GLsizei);
    auto texStorage2D = reinterpret_cast<PfnTexStorage2D>(wmgl_get_proc_address("glTexStorage2D"));
    auto copyImageSubData = reinterpret_cast<PfnCopyImageSubData>(wmgl_get_proc_address("glCopyImageSubData"));
    CHECK(texStorage2D != nullptr);
    CHECK(copyImageSubData != nullptr);
    if (!texStorage2D || !copyImageSubData) return;

    const uint32_t rawBits[2] = {0xe7e20000u, 0x0000c001u};  // non-canonical encodings
    for (GLenum internal : {GL_RGB9_E5, GL_R11F_G11F_B10F}) {
        const GLenum type = internal == GL_RGB9_E5 ? GL_UNSIGNED_INT_5_9_9_9_REV : GL_UNSIGNED_INT_10F_11F_11F_REV;
        // 1. Direct client upload -> readback must stay bit-exact.
        GLuint t = 0;
        glGenTextures(1, &t);
        glBindTexture(GL_TEXTURE_2D, t);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexImage2D(GL_TEXTURE_2D, 0, internal, 2, 1, 0, GL_RGB, type, rawBits);
        uint32_t out[2] = {};
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RGB, type, out);
        CHECK(out[0] == rawBits[0] && out[1] == rawBits[1]);
        glDeleteTextures(1, &t);

        // 2. Cross-format CopyImageSubData (R32UI -> packed float -> R32UI) into
        //    an unuploaded storage must also preserve exact bits.
        GLuint src = 0, mid = 0, dst = 0;
        glGenTextures(1, &src);
        glGenTextures(1, &mid);
        glGenTextures(1, &dst);
        glBindTexture(GL_TEXTURE_2D, src);
        texStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 2, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, rawBits);
        glBindTexture(GL_TEXTURE_2D, mid);
        texStorage2D(GL_TEXTURE_2D, 1, internal, 2, 1);
        glBindTexture(GL_TEXTURE_2D, dst);
        texStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 2, 1);
        copyImageSubData(src, GL_TEXTURE_2D, 0, 0, 0, 0, mid, GL_TEXTURE_2D, 0, 0, 0, 0, 2, 1, 1);
        copyImageSubData(mid, GL_TEXTURE_2D, 0, 0, 0, 0, dst, GL_TEXTURE_2D, 0, 0, 0, 0, 2, 1, 1);
        uint32_t copyOut[2] = {};
        glBindTexture(GL_TEXTURE_2D, dst);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, copyOut);
        CHECK(copyOut[0] == rawBits[0] && copyOut[1] == rawBits[1]);
        glDeleteTextures(1, &src);
        glDeleteTextures(1, &mid);
        glDeleteTextures(1, &dst);
    }

    // 3. Render-target R11F_G11F_B10F (no client upload) -> render -> mipmap -> sample.
    GLuint rt = 0, fbo = 0;
    glGenTextures(1, &rt);
    glBindTexture(GL_TEXTURE_2D, rt);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R11F_G11F_B10F, 16, 16, 0, GL_RGB, GL_FLOAT, nullptr);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, rt, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    glViewport(0, 0, 16, 16);
    glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    glGenerateMipmap(GL_TEXTURE_2D);

    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, 64, 64);
    const char* fs = R"(#version 330 core
in vec2 uv; uniform sampler2D s; out vec4 o;
void main() { o = vec4(textureLod(s, uv, 3.0).rgb, 1.0); })";
    GLuint p = gpu::program(kQuadVs, fs);
    GLuint vao = gpu::quad();
    glUseProgram(p);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, rt);
    glUniform1i(glGetUniformLocation(p, "s"), 0);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t expected[4] = {64, 128, 191, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), expected, 4));

    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &rt);
    CHECK_GL();
}
