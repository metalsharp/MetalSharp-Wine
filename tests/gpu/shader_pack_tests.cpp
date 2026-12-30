// What Minecraft shader packs (through Iris) need beyond the GL they declare:
// each test is a construct a pack failed on.
#include <cstring>
#include <string>

#include "gpu.h"

namespace {

GLuint computeProgram(const char* cs) {
    GLuint p = glCreateProgram();
    GLuint s = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(s, 1, &cs, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[2048] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  compile failed:\n%s\n", log);
    }
    CHECK(ok);
    glAttachShader(p, s);
    glDeleteShader(s);
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  link failed:\n%s\n", log);
    }
    CHECK(linked);
    return p;
}

// `count` 1x1 RGBA8 textures on units 0.., texture i holding (i + 1, 0, 0, 255).
std::vector<GLuint> unitTextures(int count) {
    std::vector<GLuint> textures(static_cast<size_t>(count));
    glGenTextures(count, textures.data());
    for (int i = 0; i < count; ++i) {
        const uint8_t texel[4] = {static_cast<uint8_t>(i + 1), 0, 0, 255};
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i));
        glBindTexture(GL_TEXTURE_2D, textures[static_cast<size_t>(i)]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glActiveTexture(GL_TEXTURE0);
    return textures;
}

const char* const kQuadVs = R"(#version 330 core
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })";

}  // namespace

namespace {

// A fragment or compute shader may sample more than 16 textures where the
// device's argument buffers hold textures (not the GPU of a macOS 15
// virtual machine): the limit says which.
bool moreThan16Samplers() {
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    if (units > 16) return true;
    CHECK_EQ(units, 16);
    std::printf("  skipped: GL_MAX_TEXTURE_IMAGE_UNITS is 16 on this device\n");
    return false;
}

}  // namespace

// A fragment shader samples 24 textures (Photon's deferred pass, Ebin's
// composite): Metal gives a function 16 sampler states, so the rest go
// through the function's argument buffer.
GPU_TEST_VERSION(gpu_pack_fragment_24_samplers, 43) {
    if (!moreThan16Samplers()) return;
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    CHECK(units >= 24);
    std::string fs = "#version 330 core\n";
    for (int i = 0; i < 24; ++i) fs += "uniform sampler2D t" + std::to_string(i) + ";\n";
    // Texture i holds (i + 1) / 255 in red: the sum of the selected ones,
    // 255 times over, names them.
    fs += "uniform int first;\nout vec4 o;\nvoid main() {\n    float sum = 0.0;\n";
    for (int i = 0; i < 24; ++i)
        fs += "    if (" + std::to_string(i) + " >= first) sum += texture(t" + std::to_string(i) + ", vec2(0.5)).r;\n";
    fs += "    o = vec4(sum * 255.0 / 400.0, 0.0, 0.0, 1.0);\n}\n";
    GLuint p = gpu::program(kQuadVs, fs.c_str());
    const std::vector<GLuint> textures = unitTextures(24);
    glUseProgram(p);
    for (int i = 0; i < 24; ++i) glUniform1i(glGetUniformLocation(p, ("t" + std::to_string(i)).c_str()), i);
    GLuint vao = gpu::quad();
    // All 24 (1 + ... + 24 = 300), the last 8 (17 + ... + 24 = 164), then
    // the last one alone after its texture changes.
    const int firsts[2] = {0, 16}, sums[2] = {300, 164};
    for (int k = 0; k < 2; ++k) {
        glUniform1i(glGetUniformLocation(p, "first"), firsts[k]);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
        const uint8_t want[4] = {static_cast<uint8_t>(sums[k] * 255 / 400), 0, 0, 255};
        std::fprintf(stderr, "  from %d: %u (want %u)\n", firsts[k], px[0], want[0]);
        CHECK(gpu::near(px.data(), want, 2));
    }
    const uint8_t texel[4] = {200, 0, 0, 255};
    glActiveTexture(GL_TEXTURE0 + 23);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glActiveTexture(GL_TEXTURE0);
    glUniform1i(glGetUniformLocation(p, "first"), 23);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t want[4] = {static_cast<uint8_t>(200 * 255 / 400), 0, 0, 255};
    std::fprintf(stderr, "  last: %u (want %u)\n", px[0], want[0]);
    CHECK(gpu::near(px.data(), want, 2));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(24, textures.data());
    glDeleteProgram(p);
}

// The same with a storage block in the stage, whose entry the argument
// buffer already held, and with a sampler array past the 16th sampler.
GPU_TEST_VERSION(gpu_pack_fragment_samplers_with_storage_block, 43) {
    if (!moreThan16Samplers()) return;
    std::string fs = "#version 430 core\nlayout(std430, binding = 0) buffer B { float scale; float values[]; };\n";
    for (int i = 0; i < 14; ++i) fs += "uniform sampler2D t" + std::to_string(i) + ";\n";
    fs += "uniform sampler2D more[6];\nout vec4 o;\nvoid main() {\n    float sum = 0.0;\n";
    for (int i = 0; i < 14; ++i) fs += "    sum += texture(t" + std::to_string(i) + ", vec2(0.5)).r;\n";
    fs += "    for (int i = 0; i < 6; ++i) sum += texture(more[i], vec2(0.5)).r;\n";
    fs += "    o = vec4(sum * 255.0 * scale, float(values.length()) / 255.0, 0.0, 1.0);\n}\n";
    GLuint p = gpu::program(kQuadVs, fs.c_str());
    const std::vector<GLuint> textures = unitTextures(20);
    glUseProgram(p);
    for (int i = 0; i < 14; ++i) glUniform1i(glGetUniformLocation(p, ("t" + std::to_string(i)).c_str()), i);
    const GLint more[6] = {14, 15, 16, 17, 18, 19};
    glUniform1iv(glGetUniformLocation(p, "more[0]"), 6, more);
    GLuint b = 0;
    glGenBuffers(1, &b);
    const float data[4] = {1.0f / 400.0f, 0.0f, 0.0f, 0.0f};  // scale and three values
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(data), data, GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t want[4] = {static_cast<uint8_t>(210 * 255 / 400), 3, 0, 255};  // 1 + ... + 20 = 210
    std::fprintf(stderr, "  %u %u (want %u %u)\n", px[0], px[1], want[0], want[1]);
    CHECK(gpu::near(px.data(), want, 2));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &b);
    glDeleteTextures(20, textures.data());
    glDeleteProgram(p);
}

// And a compute shader with 20 samplers.
GPU_TEST_VERSION(gpu_pack_compute_20_samplers, 43) {
    if (!moreThan16Samplers()) return;
    GLint units = 0;
    glGetIntegerv(GL_MAX_COMPUTE_TEXTURE_IMAGE_UNITS, &units);
    CHECK(units >= 20);
    std::string cs = "#version 430 core\nlayout(local_size_x = 1) in;\nlayout(std430, binding = 0) buffer B { float sum; };\n";
    for (int i = 0; i < 20; ++i) cs += "uniform sampler2D t" + std::to_string(i) + ";\n";
    cs += "void main() {\n    float s = 0.0;\n";
    for (int i = 0; i < 20; ++i) cs += "    s += texelFetch(t" + std::to_string(i) + ", ivec2(0), 0).r + textureLod(t" + std::to_string(i) + ", vec2(0.5), 0.0).r;\n";
    cs += "    sum = s * 255.0;\n}\n";
    GLuint p = computeProgram(cs.c_str());
    const std::vector<GLuint> textures = unitTextures(20);
    glUseProgram(p);
    for (int i = 0; i < 20; ++i) glUniform1i(glGetUniformLocation(p, ("t" + std::to_string(i)).c_str()), i);
    GLuint b = 0;
    glGenBuffers(1, &b);
    float sum = -1.0f;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 4, &sum, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 4, &sum);
    std::fprintf(stderr, "  sum %g (want 420)\n", sum);
    CHECK(sum > 419.5f && sum < 420.5f);
    CHECK_GL();
    glDeleteBuffers(1, &b);
    glDeleteTextures(20, textures.data());
    glDeleteProgram(p);
}

// A #version 330 shader defines round(float) itself, a built-in from 1.30 on
// (Miniature, Bliss): desktop GLSL allows it, and precision qualifiers, which
// the built-in's parameters lack, mean nothing there.
GPU_TEST(gpu_pack_redefined_builtin_function) {
    const char* fs = R"(#version 330 core
float round(float x) { return floor(x + 0.5); }
vec3 rescale(vec3 x, vec3 a, vec3 b) { return clamp((x - a) / (b - a), vec3(0.0), vec3(1.0)); }
out vec4 o;
void main() { o = vec4(round(0.4), round(0.6), rescale(vec3(0.5), vec3(0.0), vec3(2.0)).x, 1.0); })";
    GLuint p = gpu::program(kQuadVs, fs);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t want[4] = {0, 255, 64, 255};
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    CHECK(gpu::near(px.data(), want));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Functions named like Metal's library functions that GLSL does not have
// (Photon's length_squared, Noble's log10) are the shader's own.
GPU_TEST(gpu_pack_metal_library_function_names) {
    const char* fs = R"(#version 330 core
float length_squared(vec2 v) { return dot(v, v); }
float length_squared(vec3 v) { return dot(v, v); }
float distance_squared(vec3 a, vec3 b) { return length_squared(a - b); }
float log10(float x) { return log(x) * 0.4342944819; }
float max3(vec3 v) { return max(v.x, max(v.y, v.z)); }
bvec3 disjunction(bvec3 a, bvec3 b) { return bvec3(a.x || b.x, a.y || b.y, a.z || b.z); }
struct decay { float k; };
float conditional(bool c, decay d) { return c ? d.k : 0.0; }
out vec4 o;
void main() {
    bool ok = all(disjunction(bvec3(true, false, true), bvec3(false, true, false)));
    o = vec4(length_squared(vec2(0.5, 0.5)), distance_squared(vec3(1.0), vec3(0.5, 1.0, 1.0)), log10(10.0) * max3(vec3(0.1, 0.75, 0.3)), conditional(ok, decay(1.0)));
})";
    GLuint p = gpu::program(kQuadVs, fs);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t want[4] = {128, 64, 191, 255};
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    std::fprintf(stderr, "  %u %u %u %u\n", px[0], px[1], px[2], px[3]);
    CHECK(gpu::near(px.data(), want));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// A variable read before it is written is zero, as on desktop drivers (Lux's
// sun: "vec4 albedo; albedo *= color;"), and normalize() of a zero vector is
// zero, not NaN (Soft Voxels Lite's sky light).
GPU_TEST(gpu_pack_zero_initialized_and_zero_normalize) {
    const char* fs = R"(#version 330 core
uniform vec3 zero;
uniform vec4 color;
out vec4 o;
vec3 weight(vec3 light) { return dot(light, vec3(1.0)) * pow(normalize(light), vec3(0.3)); }
void main() {
    vec4 albedo;
    albedo *= color;
    vec3 w = weight(zero);
    o = vec4(albedo.rgb + w + vec3(0.25, 0.0, 0.0), 1.0 - albedo.a);
    if (any(isnan(w))) o = vec4(0.0, 1.0, 0.0, 1.0);
})";
    GLuint p = gpu::program(kQuadVs, fs);
    glUseProgram(p);
    glUniform4f(glGetUniformLocation(p, "color"), 1.0f, 1.0f, 1.0f, 1.0f);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 1, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t want[4] = {64, 0, 0, 255};
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    std::fprintf(stderr, "  %u %u %u %u\n", px[0], px[1], px[2], px[3]);
    CHECK(gpu::near(px.data(), want));
    CHECK_GL();
    glClearColor(0, 0, 0, 0);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// A shared counter used through atomicAdd inside a function other than
// main (Rethinking Voxels' light list).
GPU_TEST_VERSION(gpu_pack_shared_atomic_in_function, 43) {
    const char* cs = R"(#version 430 core
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { int total; int slots[64]; };
shared int count;
shared int taken[64];
void take(int value) {
    int slot = atomicAdd(count, 1);
    if (slot < 64) taken[slot] = value;
    else atomicMin(count, 64);
}
void main() {
    if (gl_LocalInvocationIndex == 0u) count = 0;
    barrier();
    take(int(gl_LocalInvocationIndex) + 1);
    barrier();
    if (gl_LocalInvocationIndex == 0u) total = count;
    slots[gl_LocalInvocationIndex] = taken[gl_LocalInvocationIndex];
})";
    GLuint p = computeProgram(cs);
    std::vector<int32_t> data(65, -1);
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 65 * 4, data.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 65 * 4, data.data());
    CHECK_EQ(data[0], 64);
    long sum = 0;
    for (int i = 1; i <= 64; ++i) sum += data[static_cast<size_t>(i)];
    std::fprintf(stderr, "  count %d, sum %ld (want 2080)\n", data[0], sum);
    CHECK_EQ(sum, 2080L);  // every value once: 1 + ... + 64
    CHECK_GL();
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
}

// 27648 bytes of shared vec3s by GL's count (12 each), 36864 by Metal's (16
// each) with 32768 allowed: the arrays are packed (Photon's sky light).
GPU_TEST_VERSION(gpu_pack_shared_vec3_arrays_fit, 43) {
    const char* cs = R"(#version 430 core
layout(local_size_x = 256) in;
layout(std430, binding = 0) buffer B { vec4 result[9]; };
shared vec3 memory[256][9];
vec3 read(uint i, uint band) { return memory[i][band]; }
void main() {
    uint i = gl_LocalInvocationIndex;
    for (uint band = 0u; band < 9u; ++band) memory[i][band] = vec3(float(i), float(band), 1.0);
    barrier();
    for (uint step = 128u; step > 0u; step >>= 1u) {
        if (i < step)
            for (uint band = 0u; band < 9u; ++band) memory[i][band] += read(i + step, band);
        barrier();
    }
    if (i == 0u)
        for (uint band = 0u; band < 9u; ++band) result[band] = vec4(memory[0][band].zyx, memory[0][band].y);
})";
    GLuint p = computeProgram(cs);
    std::vector<float> data(36, -1.0f);
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 36 * 4, data.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 36 * 4, data.data());
    // Sums over the 256 invocations: x = 0 + ... + 255, y = 256 * band, z = 256.
    for (int band = 0; band < 9; ++band) {
        const float* r = &data[static_cast<size_t>(band) * 4];
        if (band == 2) std::fprintf(stderr, "  band 2: %g %g %g %g\n", r[0], r[1], r[2], r[3]);
        CHECK(r[0] == 256.0f && r[1] == 256.0f * band && r[2] == 32640.0f && r[3] == 256.0f * band);
    }
    CHECK_GL();
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
}

// A compute shader writes a storage block that a later draw's vertex stage
// reads into flat varyings (Noble's sun and sky illuminance).
GPU_TEST_VERSION(gpu_pack_ssbo_compute_write_vertex_read, 43) {
    const char* cs = R"(#version 430 core
layout(local_size_x = 1) in;
layout(std430, binding = 1) restrict buffer illuminanceBuffer {
    vec3 SSBO_coefficients[9];
    vec3 SSBO_direct;
    vec3 SSBO_sky;
};
void fill(out vec3 c[9]) { for (int i = 0; i < 9; ++i) c[i] = vec3(float(i)); }
void main() {
    SSBO_direct = vec3(0.25, 0.5, 0.75);
    SSBO_sky = vec3(1.0, 0.0, 1.0);
    fill(SSBO_coefficients);
})";
    const char* vs = R"(#version 430 core
in vec2 position;
layout(std430, binding = 1) restrict buffer illuminanceBuffer {
    vec3 SSBO_coefficients[9];
    vec3 SSBO_direct;
    vec3 SSBO_sky;
};
flat out vec3 direct;
flat out mat2x3 sky;
void main() {
    direct = SSBO_direct;
    sky = mat2x3(SSBO_sky * SSBO_coefficients[1], SSBO_coefficients[2] * 0.25);
    gl_Position = vec4(position, 0.0, 1.0);
})";
    const char* fs = R"(#version 430 core
flat in vec3 direct;
flat in mat2x3 sky;
out vec4 o;
void main() { o = vec4(gl_FragCoord.x < 20.0 ? direct : gl_FragCoord.x < 40.0 ? sky[0] : sky[1], 1.0); })";
    GLuint compute = computeProgram(cs);
    GLuint p = gpu::program(vs, fs);
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 176, nullptr, GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, b);
    GLuint vao = gpu::quad();
    for (int frame = 0; frame < 2; ++frame) {
        glUseProgram(compute);
        glDispatchCompute(1, 1, 1);
        glUseProgram(p);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        const uint8_t want[3][4] = {{64, 128, 191, 255}, {255, 0, 255, 255}, {128, 128, 128, 255}};
        for (int k = 0; k < 3; ++k) {
            const std::vector<uint8_t> px = gpu::readRGBA8(10 + 20 * k, 32, 1, 1);
            CHECK(gpu::near(px.data(), want[k]));
        }
    }
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    glDeleteProgram(compute);
}

// More shared memory than Metal's 32768 bytes of threadgroup memory
// (RenderPearl's light list: 40964 bytes): the shared variables are in a
// buffer, a copy for each work group, direct and indirect dispatches alike.
GPU_TEST_VERSION(gpu_pack_shared_memory_past_32k, 43) {
    const char* cs = R"(#version 430 core
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { uint sums[]; };
shared struct {
    uint count;
    uint data[5120];
    uint colour[5120];
} sh;
shared uint total;
void add(uint value) { atomicAdd(total, value); }
void main() {
    uint i = gl_LocalInvocationIndex, group = gl_WorkGroupID.y * gl_NumWorkGroups.x + gl_WorkGroupID.x;
    if (i == 0u) { sh.count = 0u; total = 0u; }
    barrier();
    for (uint k = i; k < 5120u; k += 64u) {
        sh.data[k] = k + group;
        sh.colour[k] = 1u;
    }
    atomicAdd(sh.count, 1u);
    barrier();
    uint sum = 0u;
    for (uint k = (i + 1u) % 64u; k < 5120u; k += 64u) sum += sh.data[k] * sh.colour[k];
    add(sum);
    barrier();
    if (i == 0u) sums[group] = total + sh.count;
})";
    GLuint p = computeProgram(cs);
    std::vector<uint32_t> data(6, 0);
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 6 * 4, data.data(), GL_DYNAMIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glUseProgram(p);
    // Group g sums 0 + ... + 5119 + 5120 * g, and counts its 64 invocations.
    const auto check = [&](const char* what) {
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 6 * 4, data.data());
        std::fprintf(stderr, "  %s: %u %u %u %u %u %u\n", what, data[0], data[1], data[2], data[3], data[4], data[5]);
        for (uint32_t g = 0; g < 6; ++g) CHECK_EQ(data[g], 13104640u + 5120u * g + 64u);
        std::fill(data.begin(), data.end(), 0u);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 6 * 4, data.data());
    };
    glDispatchCompute(3, 2, 1);
    check("direct");
    const GLuint groups[3] = {3, 2, 1};
    GLuint indirect = 0;
    glGenBuffers(1, &indirect);
    glBindBuffer(GL_DISPATCH_INDIRECT_BUFFER, indirect);
    glBufferData(GL_DISPATCH_INDIRECT_BUFFER, sizeof(groups), groups, GL_STATIC_DRAW);
    glDispatchComputeIndirect(0);
    check("indirect");
    CHECK_GL();
    glDeleteBuffers(1, &indirect);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
}

// Interface blocks whose members have locations and components of their
// own, several to a location and from more than one block, beside a varying
// without a location (RenderPearl's terrain, with Iris's fog coordinate).
GPU_TEST_VERSION(gpu_pack_block_member_locations, 44) {
    const char* vs = R"(#version 440 core
in vec2 position;
out float fog;
out TBN {
    layout(location = 0, component = 0) flat uint normal;
    layout(location = 0, component = 1) flat uint tangent;
    layout(location = 0, component = 2) flat uint misc;
} v_tbn;
out VertexData {
    layout(location = 1, component = 0) vec2 coord;
    layout(location = 1, component = 2) vec2 light;
    layout(location = 2, component = 0) vec3 tint;
    layout(location = 2, component = 3) float ao;
    layout(location = 0, component = 3) flat uint mid;
    layout(location = 4, component = 0) flat uint size;
} v;
void main() {
    gl_Position = vec4(position, 0.0, 1.0);
    fog = 0.5;
    v_tbn.normal = 10u; v_tbn.tangent = 20u; v_tbn.misc = 30u;
    v.coord = vec2(0.25, 0.5); v.light = vec2(0.75, 1.0);
    v.tint = vec3(0.1, 0.2, 0.3); v.ao = 0.4;
    v.mid = 40u; v.size = 50u;
})";
    const char* fs = R"(#version 440 core
in float fog;
in TBN {
    layout(location = 0, component = 0) flat uint normal;
    layout(location = 0, component = 1) flat uint tangent;
    layout(location = 0, component = 2) flat uint misc;
} v_tbn;
in VertexData {
    layout(location = 1, component = 0) vec2 coord;
    layout(location = 1, component = 2) vec2 light;
    layout(location = 2, component = 0) vec3 tint;
    layout(location = 2, component = 3) float ao;
    layout(location = 0, component = 3) flat uint mid;
    layout(location = 4, component = 0) flat uint size;
} v;
out vec4 o;
void main() {
    int k = int(gl_FragCoord.x) / 16;
    vec3 packed = vec3(v_tbn.normal, v_tbn.tangent, v_tbn.misc);
    mat3 v_tbn = mat3(1.0 / 255.0);  // a local named like the block's instance
    if (k == 0) o = vec4(v_tbn * packed, fog);
    else if (k == 1) o = vec4(v.coord, v.light);
    else if (k == 2) o = vec4(v.tint, v.ao);
    else o = vec4(float(v.mid) / 255.0, float(v.size) / 255.0, fog, 1.0);
})";
    GLuint p = gpu::program(vs, fs);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t want[4][4] = {{10, 20, 30, 128}, {64, 128, 191, 255}, {26, 51, 77, 102}, {40, 50, 128, 255}};
    for (int k = 0; k < 4; ++k) {
        const std::vector<uint8_t> px = gpu::readRGBA8(k * 16 + 8, 32, 1, 1);
        std::fprintf(stderr, "  %d: %u %u %u %u\n", k, px[0], px[1], px[2], px[3]);
        CHECK(gpu::near(px.data(), want[k]));
    }
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// One array of all the texture units a fragment shader has
// (GL_MAX_TEXTURE_IMAGE_UNITS), indexed by a uniform: it does not fit the 16
// sampler states, and is not split.
GPU_TEST_VERSION(gpu_pack_sampler_array_of_all_units, 43) {
    if (!moreThan16Samplers()) return;
    GLint units = 0;
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    CHECK_EQ(units, 32);
    const char* fs = R"(#version 430 core
uniform sampler2D t[32];
uniform int pick;
out vec4 o;
void main() {
    float sum = 0.0;
    for (int i = 0; i < 32; ++i) sum += texture(t[i], vec2(0.5)).r;
    o = vec4(sum * 255.0 / 600.0, texture(t[pick], vec2(0.5)).r, 0.0, 1.0);
})";
    GLuint p = gpu::program(kQuadVs, fs);
    const std::vector<GLuint> textures = unitTextures(32);
    glUseProgram(p);
    GLint all[32];
    for (int i = 0; i < 32; ++i) all[i] = i;
    glUniform1iv(glGetUniformLocation(p, "t[0]"), 32, all);
    glUniform1i(glGetUniformLocation(p, "pick"), 29);
    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t want[4] = {static_cast<uint8_t>(528 * 255 / 600), 30, 0, 255};  // 1 + ... + 32 = 528; texture 29 holds 30
    std::fprintf(stderr, "  %u %u (want %u %u)\n", px[0], px[1], want[0], want[1]);
    CHECK(gpu::near(px.data(), want, 2));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(32, textures.data());
    glDeleteProgram(p);
}

// A fragment output that starts at a component other than 0 of an integer
// attachment (RenderPearl writes one field of its RGBA32UI data buffer).
GPU_TEST_VERSION(gpu_pack_fragment_output_component, 44) {
    const char* fs = R"(#version 440 core
layout(location = 1, component = 2) out uint data;
layout(location = 0) out vec3 colour;
void main() { data = 77u; colour = vec3(0.25, 0.5, 0.75); })";
    GLuint p = gpu::program(kQuadVs, fs);
    GLuint textures[2], fb = 0;
    glGenTextures(2, textures);
    glBindTexture(GL_TEXTURE_2D, textures[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    glBindTexture(GL_TEXTURE_2D, textures[1]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32UI, 64, 64);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textures[0], 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, textures[1], 0);
    const GLenum buffers[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, buffers);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    const GLuint zero[4] = {0, 0, 0, 0};
    glClearBufferuiv(GL_COLOR, 1, zero);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    GLuint texel[4] = {9, 9, 9, 9};
    glReadBuffer(GL_COLOR_ATTACHMENT1);
    glReadPixels(32, 32, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, texel);
    std::fprintf(stderr, "  data %u %u %u %u\n", texel[0], texel[1], texel[2], texel[3]);
    CHECK_EQ(texel[2], 77u);
    glReadBuffer(GL_COLOR_ATTACHMENT0);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t want[4] = {64, 128, 191, px[3]};
    CHECK(gpu::near(px.data(), want));
    CHECK_GL();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(2, textures);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Four packed vec4s in an RGBA32UI attachment, read back with texelFetch and
// unpackUnorm4x8 (Arc's G-buffer).
GPU_TEST_VERSION(gpu_pack_packed_unorm_gbuffer, 43) {
    const char* write = R"(#version 430 core
layout(location = 0) out uvec4 data;
void main() {
    data.r = packUnorm4x8(vec4(0.25, 0.5, 0.75, 1.0));
    data.g = packUnorm4x8(vec4(1.0, 0.0, 1.0, 0.0));
    data.b = packUnorm4x8(vec4(0.0));
    data.a = packUnorm4x8(vec4(0.0, 1.0, 0.5, 1.0));
})";
    const char* read = R"(#version 430 core
uniform usampler2D gbuffer;
out vec4 o;
void main() {
    uvec4 data = texelFetch(gbuffer, ivec2(gl_FragCoord.xy), 0);
    o = gl_FragCoord.x < 32.0 ? unpackUnorm4x8(data.r) : unpackUnorm4x8(data.a);
})";
    GLuint pw = gpu::program(kQuadVs, write), pr = gpu::program(kQuadVs, read);
    GLuint texture = 0, fb = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32UI, 64, 64);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fb);
    glBindFramebuffer(GL_FRAMEBUFFER, fb);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    GLuint vao = gpu::quad();
    glUseProgram(pw);
    // Blending is on for the pass in Minecraft; it does not apply to integers.
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glDisable(GL_BLEND);
    GLuint texel[4] = {};
    glReadPixels(1, 1, 1, 1, GL_RGBA_INTEGER, GL_UNSIGNED_INT, texel);
    std::fprintf(stderr, "  stored %08x %08x %08x %08x\n", texel[0], texel[1], texel[2], texel[3]);
    CHECK_EQ(texel[0], 0xffbf8040u);
    CHECK_EQ(texel[3], 0xff80ff00u);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glUseProgram(pr);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t first[4] = {64, 128, 191, 255}, last[4] = {0, 255, 128, 255};
    const std::vector<uint8_t> a = gpu::readRGBA8(8, 32, 1, 1), b = gpu::readRGBA8(48, 32, 1, 1);
    std::fprintf(stderr, "  read %u %u %u %u, %u %u %u %u\n", a[0], a[1], a[2], a[3], b[0], b[1], b[2], b[3]);
    CHECK(gpu::near(a.data(), first));
    CHECK(gpu::near(b.data(), last));
    CHECK_GL();
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &texture);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(pw);
    glDeleteProgram(pr);
}

// Depth written through a geometry shader under glClipControl's ZERO_TO_ONE
// (Minecraft 26 draws that way, and Iris's shadow passes with it).
GPU_TEST_VERSION(gpu_pack_geometry_shader_zero_to_one_depth, 45) {
    const char* vs = R"(#version 450 core
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 450 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
void main() {
    for (int v = 0; v < 3; v++) {
        gl_Position = gl_in[v].gl_Position;
        (gl_Position.z = 0.25, EmitVertex());
    }
    EndPrimitive();
})";
    const char* fs = R"(#version 450 core
out vec4 o;
void main() { o = vec4(gl_FragCoord.z, 0.0, 0.0, 1.0); })";
    GLuint p = glCreateProgram();
    const char* sources[3] = {vs, gs, fs};
    const GLenum kinds[3] = {GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
    for (int i = 0; i < 3; ++i) {
        GLuint s = glCreateShader(kinds[i]);
        glShaderSource(s, 1, &sources[i], nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        CHECK(ok);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glBindAttribLocation(p, 0, "position");
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    CHECK(linked);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    for (int mode = 0; mode < 2; ++mode) {
        glClipControl(GL_LOWER_LEFT, mode ? GL_ZERO_TO_ONE : GL_NEGATIVE_ONE_TO_ONE);
        glClearDepth(1.0);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        // Two triangles of a list (the quad is a strip).
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDrawArrays(GL_TRIANGLES, 1, 3);
        const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
        float depth = -1.0f;
        glReadPixels(32, 32, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth);
        std::fprintf(stderr, "  %s: gl_FragCoord.z %u/255, depth %g\n", mode ? "0..1" : "-1..1", px[0], depth);
        const float want = mode ? 0.25f : 0.625f;
        CHECK(depth > want - 0.01f && depth < want + 0.01f);
        CHECK(px[0] >= static_cast<int>(want * 255) - 2 && px[0] <= static_cast<int>(want * 255) + 2);
    }
    glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Depth drawn through a geometry shader, copied to another texture, then
// drawn over again: the copy keeps what was there when it was made (Iris
// copies the shadow map before the translucent shadow draws; Arc draws both
// through a geometry shader).
GPU_TEST_VERSION(gpu_pack_depth_copy_between_geometry_draws, 45) {
    const char* vs = R"(#version 450 core
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 450 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
uniform float depth;
void main() {
    for (int v = 0; v < 3; v++) {
        gl_Position = gl_in[v].gl_Position;
        gl_Position.z = depth * 2.0 - 1.0;
        EmitVertex();
    }
    EndPrimitive();
})";
    const char* fs = R"(#version 450 core
void main() {})";
    GLuint p = glCreateProgram();
    const char* sources[3] = {vs, gs, fs};
    const GLenum kinds[3] = {GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
    for (int i = 0; i < 3; ++i) {
        GLuint s = glCreateShader(kinds[i]);
        glShaderSource(s, 1, &sources[i], nullptr);
        glCompileShader(s);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glBindAttribLocation(p, 0, "position");
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    CHECK(linked);
    GLuint vao = gpu::quad();
    for (int how = 0; how < 3; ++how) {
        GLuint depth[2], fb[2];
        glGenTextures(2, depth);
        glGenFramebuffers(2, fb);
        for (int i = 0; i < 2; ++i) {
            glBindTexture(GL_TEXTURE_2D, depth[i]);
            glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, 64, 64);
            glBindFramebuffer(GL_FRAMEBUFFER, fb[i]);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth[i], 0);
            const GLenum none = GL_NONE;
            glDrawBuffers(1, &none);
            glClearDepth(1.0);
            glClear(GL_DEPTH_BUFFER_BIT);
        }
        glUseProgram(p);
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(GL_LEQUAL);
        glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
        glUniform1f(glGetUniformLocation(p, "depth"), 0.6f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDrawArrays(GL_TRIANGLES, 1, 3);
        if (how == 0) {
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fb[0]);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fb[1]);
            glBlitFramebuffer(0, 0, 64, 64, 0, 0, 64, 64, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
        } else if (how == 1) {
            glBindTexture(GL_TEXTURE_2D, depth[1]);
            glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, 64, 64);
        } else {
            // What Iris uses with GL 4.3, the pass still open.
            auto copyImage = reinterpret_cast<PFN_glCopyImageSubData>(wmgl_get_proc_address("glCopyImageSubData"));
            copyImage(depth[0], GL_TEXTURE_2D, 0, 0, 0, 0, depth[1], GL_TEXTURE_2D, 0, 0, 0, 0, 64, 64, 1);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, fb[0]);
        glUniform1f(glGetUniformLocation(p, "depth"), 0.2f);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glDrawArrays(GL_TRIANGLES, 1, 3);
        float first = -1.0f, copy = -1.0f;
        glReadPixels(32, 32, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &first);
        glBindFramebuffer(GL_FRAMEBUFFER, fb[1]);
        glReadPixels(32, 32, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &copy);
        std::fprintf(stderr, "  %s: drawn %g, copy %g (want 0.2, 0.6)\n", how == 2 ? "glCopyImageSubData" : how ? "glCopyTexSubImage2D" : "glBlitFramebuffer", first, copy);
        CHECK(first > 0.19f && first < 0.21f);
        CHECK(copy > 0.59f && copy < 0.61f);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        glDeleteFramebuffers(2, fb);
        glDeleteTextures(2, depth);
    }
    glDisable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Where a geometry shader's primitives land in a texture: the upper half
// (y > 0) is the upper rows, in a framebuffer object as in the window, with
// either clip origin and depth mode.
GPU_TEST_VERSION(gpu_pack_geometry_shader_orientation, 45) {
    const char* vs = R"(#version 450 core
in vec2 position;
void main() { gl_Position = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 450 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
out vec2 at;
void main() {
    for (int v = 0; v < 3; v++) {
        // The upper right quarter of what the vertex shader drew.
        gl_Position = vec4(gl_in[v].gl_Position.xy * 0.5 + 0.5, 0.0, 1.0);
        at = gl_Position.xy;
        EmitVertex();
    }
    EndPrimitive();
})";
    const char* fs = R"(#version 450 core
in vec2 at;
out vec4 o;
void main() { o = vec4(at, gl_FragCoord.y / 64.0, 1.0); })";
    GLuint p = glCreateProgram();
    const char* sources[3] = {vs, gs, fs};
    const GLenum kinds[3] = {GL_VERTEX_SHADER, GL_GEOMETRY_SHADER, GL_FRAGMENT_SHADER};
    for (int i = 0; i < 3; ++i) {
        GLuint s = glCreateShader(kinds[i]);
        glShaderSource(s, 1, &sources[i], nullptr);
        glCompileShader(s);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glBindAttribLocation(p, 0, "position");
    glLinkProgram(p);
    GLuint vao = gpu::quad();
    GLuint texture = 0, fb = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 64, 64);
    glGenFramebuffers(1, &fb);
    glUseProgram(p);
    for (int target = 0; target < 2; ++target)
        for (int depthMode = 0; depthMode < 2; ++depthMode) {
            glBindFramebuffer(GL_FRAMEBUFFER, target ? fb : 0);
            if (target) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
            glClipControl(GL_LOWER_LEFT, depthMode ? GL_ZERO_TO_ONE : GL_NEGATIVE_ONE_TO_ONE);
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glDrawArrays(GL_TRIANGLES, 0, 3);
            glDrawArrays(GL_TRIANGLES, 1, 3);
            const std::vector<uint8_t> upper = gpu::readRGBA8(48, 56, 1, 1), lower = gpu::readRGBA8(48, 8, 1, 1);
            std::fprintf(stderr, "  %s, depth %s: upper right %u %u %u %u, lower right %u %u %u %u\n", target ? "texture" : "window",
                         depthMode ? "0..1" : "-1..1", upper[0], upper[1], upper[2], upper[3], lower[0], lower[1], lower[2], lower[3]);
            // (48.5, 56.5) of 64: x 0.516, y 0.766 in clip space.
            const uint8_t want[4] = {132, 195, 225, 255}, none[4] = {0, 0, 0, 0};
            CHECK(gpu::near(upper.data(), want, 3));
            CHECK(gpu::near(lower.data(), none));
        }
    glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    CHECK_GL();
    glDeleteFramebuffers(1, &fb);
    glDeleteTextures(1, &texture);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// A storage block the stage declares and never reads has no entry in the
// function's argument buffer: the blocks after it, and the samplers past the
// 16th, are found all the same (Arc's lighting passes include a light list
// block they do not use, before 21 samplers).
GPU_TEST_VERSION(gpu_pack_unused_storage_block_before_others, 43) {
    if (!moreThan16Samplers()) return;
    std::string fs = "#version 430 core\n"
                     "layout(std430, binding = 0) buffer Unused { vec4 nothing[]; };\n"
                     "layout(std430, binding = 1) buffer Scene { float scale; vec3 tint; };\n"
                     "layout(std430, binding = 2) buffer AlsoUnused { int count; };\n"
                     "layout(std430, binding = 3) buffer Last { float bias; };\n";
    for (int i = 0; i < 20; ++i) fs += "uniform sampler2D t" + std::to_string(i) + ";\n";
    fs += "out vec4 o;\nvoid main() {\n    float sum = 0.0;\n";
    for (int i = 0; i < 20; ++i) fs += "    sum += texture(t" + std::to_string(i) + ", vec2(0.5)).r;\n";
    fs += "    o = vec4(sum * 255.0 * scale, tint.y, texture(t19, vec2(0.5)).r * 255.0 / 100.0 + bias, 1.0);\n}\n";
    GLuint p = gpu::program(kQuadVs, fs.c_str());
    const std::vector<GLuint> textures = unitTextures(20);
    glUseProgram(p);
    for (int i = 0; i < 20; ++i) glUniform1i(glGetUniformLocation(p, ("t" + std::to_string(i)).c_str()), i);
    GLuint buffers[2];
    glGenBuffers(2, buffers);
    const float scene[8] = {1.0f / 400.0f, 0, 0, 0, 0.0f, 0.5f, 0.0f, 0};  // scale; tint at 16
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[0]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(scene), scene, GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[0]);
    const float bias = 0.25f;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[1]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 4, &bias, GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[1]);
    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t want[4] = {static_cast<uint8_t>(210 * 255 / 400), 128, static_cast<uint8_t>((0.2f + 0.25f) * 255), 255};
    std::fprintf(stderr, "  %u %u %u (want %u %u %u)\n", px[0], px[1], px[2], want[0], want[1], want[2]);
    CHECK(gpu::near(px.data(), want, 2));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(2, buffers);
    glDeleteTextures(20, textures.data());
    glDeleteProgram(p);
}

// 12 filtered samplers + 10 fetch-only samplers (22 textures total, including
// 1D, 2D, 3D, unsigned integer, and textureSize): all 22 stay on discrete
// Metal texture slots without spilling into an argument buffer.
GPU_TEST_VERSION(gpu_pack_fragment_mixed_fetch_and_sampled, 43) {
    std::string fs = "#version 430 core\n";
    for (int i = 0; i < 12; ++i) fs += "uniform sampler2D s" + std::to_string(i) + ";\n";
    for (int i = 0; i < 7; ++i) fs += "uniform sampler2D f" + std::to_string(i) + ";\n";
    fs += "uniform usampler2D fu;\nuniform sampler3D f3d;\nuniform sampler1D f1d;\nout vec4 o;\n"
          "void main() {\n    float sum = 0.0;\n";
    for (int i = 0; i < 12; ++i) fs += "    sum += texture(s" + std::to_string(i) + ", vec2(0.5)).r;\n";
    for (int i = 0; i < 7; ++i) fs += "    sum += texelFetch(f" + std::to_string(i) + ", ivec2(0), 0).r;\n";
    fs += "    float u = float(texelFetch(fu, ivec2(0), 0).r) / 255.0;\n"
          "    float v3 = texelFetch(f3d, ivec3(0), 0).r;\n"
          "    float v1 = texelFetch(f1d, 0, 0).r;\n"
          "    float sz = float(textureSize(f0, 0).x + textureSize(f3d, 0).z + textureSize(f1d, 0));\n"
          "    o = vec4(sum * 255.0 / 255.0, u, (v3 + v1) * 0.5, sz / 10.0);\n}\n";
    GLuint p = gpu::program(kQuadVs, fs.c_str());
    const std::vector<GLuint> t2d = unitTextures(19);
    GLuint extra[3] = {};
    glGenTextures(3, extra);
    // Unit 19: usampler2D (R8UI = 100)
    glActiveTexture(GL_TEXTURE0 + 19);
    glBindTexture(GL_TEXTURE_2D, extra[0]);
    const uint8_t uval = 100;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8UI, 1, 1, 0, GL_RED_INTEGER, GL_UNSIGNED_BYTE, &uval);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // Unit 20: sampler3D (1x1x2 RGBA8, r = 200)
    glActiveTexture(GL_TEXTURE0 + 20);
    glBindTexture(GL_TEXTURE_3D, extra[1]);
    const uint8_t v3data[8] = {200, 0, 0, 255, 200, 0, 0, 255};
    glTexImage3D(GL_TEXTURE_3D, 0, GL_RGBA8, 1, 1, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, v3data);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_3D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    // Unit 21: sampler1D (2x1 RGBA8, r = 100)
    glActiveTexture(GL_TEXTURE0 + 21);
    glBindTexture(GL_TEXTURE_1D, extra[2]);
    const uint8_t v1data[8] = {100, 0, 0, 255, 100, 0, 0, 255};
    glTexImage1D(GL_TEXTURE_1D, 0, GL_RGBA8, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, v1data);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_1D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glActiveTexture(GL_TEXTURE0);

    glUseProgram(p);
    for (int i = 0; i < 12; ++i) glUniform1i(glGetUniformLocation(p, ("s" + std::to_string(i)).c_str()), i);
    for (int i = 0; i < 7; ++i) glUniform1i(glGetUniformLocation(p, ("f" + std::to_string(i)).c_str()), 12 + i);
    glUniform1i(glGetUniformLocation(p, "fu"), 19);
    glUniform1i(glGetUniformLocation(p, "f3d"), 20);
    glUniform1i(glGetUniformLocation(p, "f1d"), 21);

    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK_GL();
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    // sum of 1..19 = 190; u = 100; (200 + 100)/2 = 150; sz = 1 + 2 + 2 = 5 -> 5/10 * 255 = 128
    const uint8_t want[4] = {190, 100, 150, 128};
    CHECK(gpu::near(px.data(), want, 2));
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(3, extra);
    glDeleteTextures(19, t2d.data());
    glDeleteProgram(p);
}
