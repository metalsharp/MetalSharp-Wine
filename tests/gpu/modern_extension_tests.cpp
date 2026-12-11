// Shader extensions for compute-heavy OpenGL 4.6 programs (issues #137, #139):
// 64-bit integers and their atomics, subgroup operations, float atomics.
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>

#include "gpu.h"

namespace {

GLuint computeProgram(const char* cs, bool expectOk = true) {
    GLuint p = glCreateProgram();
    GLuint s = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(s, 1, &cs, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok && expectOk) {
        char log[4096] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  compile failed:\n%s\n", log);
    }
    glAttachShader(p, s);
    glDeleteShader(s);
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked && expectOk) {
        char log[8192] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  link failed:\n%s\n", log);
    }
    if (expectOk) CHECK(linked);
    return p;
}

template <typename T>
std::vector<T> readBuffer(GLuint buffer, size_t count) {
    std::vector<T> out(count);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffer);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(count * sizeof(T)), out.data());
    return out;
}

template <typename T>
GLuint storageBuffer(GLuint binding, const std::vector<T>& data) {
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, binding, b);
    glBufferData(GL_SHADER_STORAGE_BUFFER, static_cast<GLsizeiptr>(data.size() * sizeof(T)), data.data(), GL_DYNAMIC_DRAW);
    return b;
}

// Entry points the shared test list (gpu.h) leaves out.
template <typename T>
T proc(const char* name) {
    T p = reinterpret_cast<T>(wmgl_get_proc_address(name));
    CHECK(p != nullptr);
    return p;
}

bool advertised(const char* name) {
    GLint n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    for (GLint i = 0; i < n; ++i)
        if (!std::strcmp(reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i))), name)) return true;
    return false;
}

}  // namespace

// GL_ARB_gpu_shader_int64: 64-bit arithmetic, shifts, conversions and packing.
GPU_TEST_VERSION(gpu_int64_arithmetic, 46) {
    CHECK(advertised("GL_ARB_gpu_shader_int64"));
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer B { int64_t s[4]; uint64_t u[4]; u64vec2 v; };
uniform int64_t k;
void main() {
    s[0] = s[0] * int64_t(3) + k;
    s[1] = -s[1] >> 4;
    u[0] = (u[0] << 33) | 7ul;
    u[1] = packUint2x32(uvec2(0x89abcdefu, 0x01234567u));
    u[2] = uint64_t(unpackInt2x32(s[2]).y);
    u[3] = doubleBitsToUint64(1.0);
    v = v + u64vec2(1ul, 0xffffffffffffffffUL);
})");
    auto glUniform1i64ARB = proc<PFN_glUniform1i64ARB>("glUniform1i64ARB");
    auto glGetUniformi64vARB = proc<PFN_glGetUniformi64vARB>("glGetUniformi64vARB");
    std::vector<int64_t> data = {1000000000000ll, 4096ll << 30, -2, 0, 5, 0, 0, 0, 10, 20};
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    glUniform1i64ARB(glGetUniformLocation(p, "k"), -7);
    CHECK_GL();
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<int64_t> got = readBuffer<int64_t>(b, 10);
    CHECK_EQ(got[0], 3000000000000ll - 7);
    CHECK_EQ(got[1], -((4096ll << 30) >> 4));
    CHECK_EQ(static_cast<uint64_t>(got[4]), (5ull << 33) | 7ull);
    CHECK_EQ(static_cast<uint64_t>(got[5]), 0x0123456789abcdefull);
    CHECK_EQ(static_cast<uint64_t>(got[6]), ~0ull);  // int(-1), sign-extended
    CHECK_EQ(static_cast<uint64_t>(got[7]), 0x3ff0000000000000ull);
    CHECK_EQ(got[8], 11);
    CHECK_EQ(got[9], 19);
    GLint64 read = 0;
    glGetUniformi64vARB(p, glGetUniformLocation(p, "k"), &read);
    CHECK_EQ(read, -7);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_NV_shader_atomic_int64: 64-bit atomics on storage buffers and shared
// memory (compute_rasterizer's depth test is an atomicMin of depth << 32 | id).
GPU_TEST_VERSION(gpu_int64_atomics, 46) {
    if (!advertised("GL_NV_shader_atomic_int64")) return;  // Metal 3 GPUs
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_NV_shader_atomic_int64 : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { uint64_t lowest; uint64_t highest; uint64_t sum; int64_t ssum;
                                       uint64_t ored; uint64_t anded; uint64_t xored; uint64_t swapped; uint64_t exchanged; uint64_t shared_sum; };
shared uint64_t local_sum;
void main() {
    uint i = gl_LocalInvocationIndex;
    if (i == 0u) local_sum = 0ul;
    barrier();
    uint64_t key = (uint64_t(100u - i) << 32) | uint64_t(i);
    atomicMin(lowest, key);
    atomicMax(highest, key);
    atomicAdd(sum, 0x100000001ul);
    atomicAdd(ssum, -int64_t(i));
    atomicOr(ored, 1ul << (i % 64u));
    atomicAnd(anded, ~(1ul << ((i + 32u) % 64u)));
    atomicXor(xored, 1ul << 40);
    atomicCompSwap(swapped, 0x1111111122222222ul, 0x3333333344444444ul);
    if (i == 5u) atomicExchange(exchanged, 0xfedcba9876543210ul);
    atomicAdd(local_sum, uint64_t(i) << 31);
    barrier();
    if (i == 0u) shared_sum = local_sum;
})");
    std::vector<uint64_t> data = {~0ull, 0, 0xffffffffull, 0, 0, ~0ull, 0, 0x1111111122222222ull, 0, 0};
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint64_t> got = readBuffer<uint64_t>(b, 10);
    CHECK_EQ(got[0], (37ull << 32) | 63ull);
    CHECK_EQ(got[1], 100ull << 32);
    CHECK_EQ(got[2], 0xffffffffull + 64 * 0x100000001ull);
    CHECK_EQ(static_cast<int64_t>(got[3]), -2016ll);
    CHECK_EQ(got[4], ~0ull);
    CHECK_EQ(got[5], 0ull);
    CHECK_EQ(got[6], 0ull);
    CHECK_EQ(got[7], 0x3333333344444444ull);
    CHECK_EQ(got[8], 0xfedcba9876543210ull);
    CHECK_EQ(got[9], 2016ull << 31);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_ARB_shader_ballot: ballots, broadcasts and the subgroup masks.
GPU_TEST_VERSION(gpu_shader_ballot, 46) {
    CHECK(advertised("GL_ARB_shader_ballot"));
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_ARB_shader_ballot : require
layout(local_size_x = 32) in;
layout(std430, binding = 0) buffer B { uint size; uint invocation[32]; uint64_t ballot; uint first; uint read5; uint64_t eq; uint64_t lt; };
void main() {
    uint i = gl_SubGroupInvocationARB;
    if (gl_LocalInvocationIndex == 0u) size = gl_SubGroupSizeARB;
    invocation[gl_LocalInvocationIndex] = i;
    uint64_t b = ballotARB((i & 1u) == 1u);
    uint f = readFirstInvocationARB(i + 100u);
    uint r = readInvocationARB(i * 2u, 5u);
    if (gl_LocalInvocationIndex == 3u) { ballot = b; first = f; read5 = r; eq = gl_SubGroupEqMaskARB; lt = gl_SubGroupLtMaskARB; }
})");
    std::vector<uint32_t> data(48, 0xdeadbeefu);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint32_t> got = readBuffer<uint32_t>(b, 48);
    CHECK_EQ(got[0], 32u);
    for (uint32_t k = 0; k < 32; ++k) CHECK_EQ(got[1 + k], k);
    // ballot at word 34 (8-byte aligned), then first, read5, eq, lt.
    CHECK_EQ(got[34], 0xaaaaaaaau);
    CHECK_EQ(got[35], 0u);
    CHECK_EQ(got[36], 100u);
    CHECK_EQ(got[37], 10u);
    CHECK_EQ(got[38], 1u << 3);
    CHECK_EQ(got[39], 0u);
    CHECK_EQ(got[40], 7u);
    CHECK_EQ(got[41], 0u);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_KHR_shader_subgroup: the queries, and the operations of each feature it reports.
GPU_TEST_VERSION(gpu_khr_shader_subgroup, 46) {
    CHECK(advertised("GL_KHR_shader_subgroup"));
    GLint size = 0, stages = 0, features = 0, quadAll = -1;
    glGetIntegerv(GL_SUBGROUP_SIZE_KHR, &size);
    glGetIntegerv(GL_SUBGROUP_SUPPORTED_STAGES_KHR, &stages);
    glGetIntegerv(GL_SUBGROUP_SUPPORTED_FEATURES_KHR, &features);
    glGetIntegerv(GL_SUBGROUP_QUAD_ALL_STAGES_KHR, &quadAll);
    CHECK_GL();
    CHECK_EQ(size, 32);
    CHECK((stages & GL_COMPUTE_SHADER_BIT) && (stages & GL_FRAGMENT_SHADER_BIT));
    const GLint wanted = GL_SUBGROUP_FEATURE_BASIC_BIT_KHR | GL_SUBGROUP_FEATURE_VOTE_BIT_KHR |
                         GL_SUBGROUP_FEATURE_ARITHMETIC_BIT_KHR | GL_SUBGROUP_FEATURE_BALLOT_BIT_KHR |
                         GL_SUBGROUP_FEATURE_SHUFFLE_BIT_KHR | GL_SUBGROUP_FEATURE_SHUFFLE_RELATIVE_BIT_KHR |
                         GL_SUBGROUP_FEATURE_CLUSTERED_BIT_KHR | GL_SUBGROUP_FEATURE_QUAD_BIT_KHR;
    CHECK_EQ(features & wanted, wanted);
    CHECK(quadAll == GL_FALSE || quadAll == GL_TRUE);
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_KHR_shader_subgroup_basic : require
#extension GL_KHR_shader_subgroup_vote : require
#extension GL_KHR_shader_subgroup_ballot : require
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_shuffle : require
#extension GL_KHR_shader_subgroup_shuffle_relative : require
#extension GL_KHR_shader_subgroup_clustered : require
#extension GL_KHR_shader_subgroup_quad : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { uint r[64][12]; };
void main() {
    uint i = gl_SubgroupInvocationID;
    uint l = gl_LocalInvocationIndex;
    r[l][0] = gl_SubgroupSize;
    r[l][1] = gl_NumSubgroups * 100u + gl_SubgroupID;
    r[l][2] = uint(subgroupAll(i < 64u)) + 2u * uint(subgroupAny(i == 7u)) + 4u * uint(subgroupAllEqual(i));
    r[l][3] = subgroupBallot(i < 4u).x;
    r[l][4] = subgroupBroadcastFirst(i + 1000u);
    r[l][5] = subgroupAdd(i);
    r[l][6] = subgroupExclusiveAdd(1u);
    r[l][7] = subgroupMax(i);
    r[l][8] = subgroupShuffle(i, 31u - i) + 100u * subgroupShuffleXor(i, 1u);
    r[l][9] = subgroupShuffleDown(i, 1u);
    r[l][10] = subgroupClusteredAdd(i, 4u);
    r[l][11] = subgroupQuadBroadcast(i, 2u) + 100u * subgroupQuadSwapHorizontal(i);
    subgroupBarrier();
    subgroupMemoryBarrierBuffer();
    if (subgroupElect()) r[l][0] += 1000u;
})");
    std::vector<uint32_t> data(64 * 12, 0);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint32_t> got = readBuffer<uint32_t>(b, 64 * 12);
    for (uint32_t l = 0; l < 64; ++l) {
        const uint32_t* r = &got[l * 12];
        const uint32_t i = l % 32;
        CHECK_EQ(r[0], i == 0 ? 1032u : 32u);
        CHECK_EQ(r[1], 200u + l / 32);
        CHECK_EQ(r[2], 3u);
        CHECK_EQ(r[3], 0xfu);
        CHECK_EQ(r[4], 1000u);
        CHECK_EQ(r[5], 496u);
        CHECK_EQ(r[6], i);
        CHECK_EQ(r[7], 31u);
        CHECK_EQ(r[8], (31 - i) + 100 * (i ^ 1));
        if (i < 31) CHECK_EQ(r[9], i + 1);
        CHECK_EQ(r[10], (i & ~3u) * 4 + 6);
        CHECK_EQ(r[11], (i & ~3u) + 2 + 100 * (i ^ 1));
    }
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_KHR_shader_subgroup in fragment shaders.
GPU_TEST_VERSION(gpu_khr_shader_subgroup_fragment, 46) {
    GLuint p = gpu::program("#version 460 core\nlayout(location = 0) in vec2 position;\n"
                            "void main() { gl_Position = vec4(position, 0.0, 1.0); }\n",
                            "#version 460 core\n#extension GL_KHR_shader_subgroup_basic : require\n"
                            "#extension GL_KHR_shader_subgroup_arithmetic : require\n"
                            "#extension GL_KHR_shader_subgroup_quad : require\nout vec4 o;\nvoid main() {\n"
                            "    float x = subgroupQuadSwapHorizontal(gl_FragCoord.x) - gl_FragCoord.x;\n"
                            "    o = vec4(abs(x) == 1.0, subgroupMax(1.0), gl_SubgroupSize == 32u, 1.0);\n}\n");
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK_GL();
    const std::vector<uint8_t> px = gpu::readRGBA8(5, 50, 1, 1);
    CHECK_EQ(px[0], 255);
    CHECK_EQ(px[1], 255);
    CHECK_EQ(px[2], 255);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// GL_NV_shader_atomic_float: atomicAdd and atomicExchange of floats in
// storage buffers and shared memory, and of r32f images.
GPU_TEST_VERSION(gpu_float_atomics, 46) {
    CHECK(advertised("GL_NV_shader_atomic_float"));
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_NV_shader_atomic_float : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { float sum; float exchanged; float shared_sum; float image_sum; float image_old; };
layout(r32f, binding = 0) uniform coherent image2D img;
shared float local_sum;
void main() {
    uint i = gl_LocalInvocationIndex;
    if (i == 0u) local_sum = 0.0;
    barrier();
    atomicAdd(sum, 0.5);
    if (i == 9u) atomicExchange(exchanged, 2.5);
    atomicAdd(local_sum, 0.25);
    imageAtomicAdd(img, ivec2(1, 0), 1.0);
    barrier();
    if (i == 0u) shared_sum = local_sum;
})");
    std::vector<float> data = {1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    GLuint b = storageBuffer(0, data);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, 2, 1);
    const float zero[2] = {0.0f, 3.0f};
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED, GL_FLOAT, zero);
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32F);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    const std::vector<float> got = readBuffer<float>(b, 5);
    CHECK_EQ(got[0], 33.0f);
    CHECK_EQ(got[1], 2.5f);
    CHECK_EQ(got[2], 16.0f);
    float texels[2] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, texels);
    CHECK_EQ(texels[1], 67.0f);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// compute_rasterizer's depth test: atomicMin of (depth << 32 | point) with
// an unused result, natively on GPUs that have 64-bit atomic min and max,
// many invocations to a few words.
GPU_TEST_VERSION(gpu_int64_atomic_min_only, 46) {
    if (!advertised("GL_NV_shader_atomic_int64")) return;  // Metal 3 GPUs
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_NV_shader_atomic_int64 : require
layout(local_size_x = 256) in;
layout(std430, binding = 0) buffer B { uint64_t pixels[16]; };
void main() {
    uint id = gl_GlobalInvocationID.x;
    uint64_t depth = uint64_t((id * 2654435761u) % 100000u + 7u);
    atomicMin(pixels[id % 16u], (depth << 32) | uint64_t(id));
})");
    std::vector<uint64_t> data(16, ~0ull);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(64, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint64_t> got = readBuffer<uint64_t>(b, 16);
    std::vector<uint64_t> want(16, ~0ull);
    for (uint32_t id = 0; id < 64 * 256; ++id) {
        const uint64_t depth = (id * 2654435761u) % 100000u + 7u;
        want[id % 16] = std::min(want[id % 16], (depth << 32) | id);
    }
    for (int k = 0; k < 16; ++k) CHECK_EQ(got[k], want[k]);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// 64-bit atomics whose results are used take the lock table: every
// invocation of many groups gets a distinct previous value.
GPU_TEST_VERSION(gpu_int64_atomics_contended, 46) {
    if (!advertised("GL_NV_shader_atomic_int64")) return;  // Metal 3 GPUs
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_NV_shader_atomic_int64 : require
layout(local_size_x = 256) in;
layout(std430, binding = 0) buffer B { uint64_t counter; uint64_t highest; uint64_t sum_of_old; uint seen[]; };
void main() {
    uint64_t old = atomicAdd(counter, 0x100000000ul + 1ul);
    atomicMax(highest, old);
    atomicAdd(sum_of_old, old & 0xfffffffful);
    atomicOr(seen[uint(old & 0xfffffffful) / 32u], 1u << (uint(old & 0xfffffffful) % 32u));
})");
    const uint32_t n = 32 * 256;
    std::vector<uint32_t> data(6 + n / 32, 0);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(32, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint32_t> got = readBuffer<uint32_t>(b, data.size());
    const uint64_t counter = got[0] | uint64_t{got[1]} << 32, highest = got[2] | uint64_t{got[3]} << 32,
                   sum = got[4] | uint64_t{got[5]} << 32;
    CHECK_EQ(counter, (uint64_t{n} << 32) | n);
    CHECK_EQ(highest, (uint64_t{n - 1} << 32) | (n - 1));
    CHECK_EQ(sum, uint64_t{n} * (n - 1) / 2);
    bool all = true;
    for (uint32_t k = 0; k < n / 32; ++k) all &= got[6 + k] == ~0u;
    CHECK(all);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// 64-bit atomics in a fragment shader: one add per pixel with the result
// unused (two 32-bit atomics), and an exchange whose result is used (locks).
GPU_TEST_VERSION(gpu_int64_atomics_fragment, 46) {
    if (!advertised("GL_NV_shader_atomic_int64")) return;  // Metal 3 GPUs
    GLuint p = gpu::program("#version 460 core\nlayout(location = 0) in vec2 position;\n"
                            "void main() { gl_Position = vec4(position, 0.0, 1.0); }\n",
                            "#version 460 core\n#extension GL_ARB_gpu_shader_int64 : require\n"
                            "#extension GL_NV_shader_atomic_int64 : require\n"
                            "layout(std430, binding = 0) buffer B { uint64_t count; uint64_t last; uint64_t carried; };\n"
                            "out vec4 o;\nvoid main() {\n"
                            "    atomicAdd(count, 0xffffffffful);\n"
                            "    uint64_t was = atomicExchange(last, uint64_t(gl_FragCoord.x) << 40);\n"
                            "    atomicAdd(carried, (was >> 40) == 0ul ? 1ul : 0ul);\n"
                            "    o = vec4(1.0);\n}\n");
    std::vector<uint64_t> data(3, 0);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint64_t> got = readBuffer<uint64_t>(b, 3);
    CHECK_EQ(got[0], 64ull * 64ull * 0xffffffffful);
    CHECK((got[1] >> 40) < 64);
    // Pixels in column 0 store 0 and the first exchange reads the initial 0.
    CHECK(got[2] >= 1 && got[2] <= 65);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// An r32f image float atomics use is read and written as floats too, also
// as an element of an image array.
GPU_TEST_VERSION(gpu_float_image_atomics_load_store, 46) {
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_NV_shader_atomic_float : require
layout(local_size_x = 16) in;
layout(r32f, binding = 0) uniform coherent image2D imgs[2];
layout(std430, binding = 0) buffer B { float before; float swapped; float after; };
void main() {
    uint i = gl_LocalInvocationIndex;
    if (i == 0u) before = imageLoad(imgs[1], ivec2(0, 0)).x;
    memoryBarrierImage();
    barrier();
    imageAtomicAdd(imgs[1], ivec2(0, 0), 0.5);
    if (i == 3u) swapped = imageAtomicExchange(imgs[1], ivec2(1, 0), -4.0);
    barrier();
    memoryBarrierImage();
    if (i == 0u) {
        after = imageLoad(imgs[1], ivec2(0, 0)).x;
        imageStore(imgs[1], ivec2(1, 0), vec4(imageLoad(imgs[1], ivec2(1, 0)).x * 2.0));
    }
})");
    std::vector<float> data(3, 0.0f);
    GLuint b = storageBuffer(0, data);
    GLuint tex[2] = {};
    glGenTextures(2, tex);
    const float texels[2] = {1.25f, 9.0f};
    for (GLuint t : tex) {
        glBindTexture(GL_TEXTURE_2D, t);
        glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, 2, 1);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED, GL_FLOAT, texels);
    }
    glBindImageTexture(0, tex[0], 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32F);
    glBindImageTexture(1, tex[1], 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32F);
    glUseProgram(p);
    glUniform1iv(glGetUniformLocation(p, "imgs[0]"), 1, std::vector<GLint>{0}.data());
    glUniform1iv(glGetUniformLocation(p, "imgs[1]"), 1, std::vector<GLint>{1}.data());
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
    const std::vector<float> got = readBuffer<float>(b, 3);
    CHECK_EQ(got[0], 1.25f);
    CHECK_EQ(got[1], 9.0f);
    CHECK_EQ(got[2], 9.25f);
    float out[2] = {};
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, out);
    CHECK_EQ(out[0], 9.25f);
    CHECK_EQ(out[1], -8.0f);
    GLint format = 0;
    glGetProgramResourceiv(p, GL_UNIFORM, glGetProgramResourceIndex(p, GL_UNIFORM, "imgs[0]"), 1,
                           std::vector<GLenum>{GL_TYPE}.data(), 1, nullptr, &format);
    CHECK_EQ(format, GL_IMAGE_2D);  // still a float image to the program
    glDeleteTextures(2, tex);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_ARB_sparse_buffer: sparse storage, its page size, commitment and errors;
// committed pages hold what shaders and copies write.
GPU_TEST_VERSION(gpu_sparse_buffer, 46) {
    CHECK(advertised("GL_ARB_sparse_buffer"));
    auto commitment = proc<void (*)(GLenum, GLintptr, GLsizeiptr, GLboolean)>("glBufferPageCommitmentARB");
    auto namedCommitment = proc<void (*)(GLuint, GLintptr, GLsizeiptr, GLboolean)>("glNamedBufferPageCommitmentARB");
    GLint page = 0;
    glGetIntegerv(GL_SPARSE_BUFFER_PAGE_SIZE_ARB, &page);
    CHECK_EQ(page, 65536);
    GLuint b = 0;
    glGenBuffers(1, &b);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, b);
    glBufferStorage(GL_SHADER_STORAGE_BUFFER, 4 * page, nullptr, GL_SPARSE_STORAGE_BIT_ARB | GL_MAP_READ_BIT);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    const GLsizeiptr size = 4 * page + 100;  // the last page is partial
    glBufferStorage(GL_SHADER_STORAGE_BUFFER, size, nullptr, GL_SPARSE_STORAGE_BIT_ARB | GL_DYNAMIC_STORAGE_BIT);
    CHECK_GL();
    GLint flags = 0;
    proc<void (*)(GLenum, GLenum, GLint*)>("glGetBufferParameteriv")(GL_SHADER_STORAGE_BUFFER, GL_BUFFER_STORAGE_FLAGS, &flags);
    CHECK_EQ(flags, GL_SPARSE_STORAGE_BIT_ARB | GL_DYNAMIC_STORAGE_BIT);
    commitment(GL_SHADER_STORAGE_BUFFER, 0, page, GL_TRUE);
    commitment(GL_SHADER_STORAGE_BUFFER, 3 * page, page + 100, GL_TRUE);  // to the end: any size
    namedCommitment(b, page, page, GL_TRUE);
    CHECK_GL();
    commitment(GL_SHADER_STORAGE_BUFFER, 1, page, GL_TRUE);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    commitment(GL_SHADER_STORAGE_BUFFER, 0, page + 1, GL_TRUE);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    commitment(GL_SHADER_STORAGE_BUFFER, 4 * page, page, GL_TRUE);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    commitment(GL_SHADER_STORAGE_BUFFER, -page, page, GL_TRUE);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    commitment(GL_TEXTURE_2D, 0, page, GL_TRUE);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_ENUM));
    GLuint plain = 0;
    glGenBuffers(1, &plain);
    glBindBuffer(GL_COPY_READ_BUFFER, plain);
    glBufferStorage(GL_COPY_READ_BUFFER, page, nullptr, GL_DYNAMIC_STORAGE_BIT);
    commitment(GL_COPY_READ_BUFFER, 0, page, GL_TRUE);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    // Not mappable.
    CHECK(glMapBufferRange(GL_SHADER_STORAGE_BUFFER, 0, 16, GL_MAP_READ_BIT) == nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    // A shader writes the committed pages, at their ends; an upload and a copy too.
    GLuint p = computeProgram(R"(#version 460 core
layout(local_size_x = 4) in;
layout(std430, binding = 0) buffer B { uint words[]; };
void main() {
    uint i = gl_LocalInvocationIndex;
    uint word = i == 3u ? (4u * 65536u + 96u) / 4u : (i * 65536u + 65532u) / 4u;
    if (i != 2u) words[word] = 0xc0de0000u + i;
})");
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, b);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const uint32_t upload = 0x5eed;
    glBufferSubData(GL_SHADER_STORAGE_BUFFER, page, 4, &upload);
    glBindBuffer(GL_COPY_WRITE_BUFFER, b);
    glCopyBufferSubData(GL_SHADER_STORAGE_BUFFER, GL_COPY_WRITE_BUFFER, page, 3 * page, 4);
    uint32_t got[4] = {};
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, page - 4, 4, &got[0]);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 2 * page - 4, 4, &got[1]);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, size - 4, 4, &got[2]);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 3 * page, 4, &got[3]);
    CHECK_EQ(got[0], 0xc0de0000u);
    CHECK_EQ(got[1], 0xc0de0001u);
    CHECK_EQ(got[2], 0xc0de0003u);
    CHECK_EQ(got[3], 0x5eedu);
    commitment(GL_SHADER_STORAGE_BUFFER, 0, size, GL_FALSE);
    CHECK_GL();
    glDeleteProgram(p);
    glDeleteBuffers(1, &plain);
    glDeleteBuffers(1, &b);
    CHECK_GL();
}

// GL_ARB_shader_ballot and GL_ARB_shader_group_vote in a vertex shader, and
// int64 values through vertex outputs (flat varyings).
GPU_TEST_VERSION(gpu_ballot_vote_int64_vertex, 46) {
    GLuint p = gpu::program(R"(#version 460 core
#extension GL_ARB_shader_ballot : require
#extension GL_ARB_gpu_shader_int64 : require
layout(location = 0) in vec2 pos;
flat out uint64_t big;
flat out uint size;
flat out int all;
void main() {
    uint64_t mask = ballotARB(true);
    size = gl_SubGroupSizeARB;
    all = allInvocations(pos.x > -2.0) && !anyInvocation(pos.x > 2.0) && mask != 0ul ? 1 : 0;
    big = (uint64_t(readFirstInvocationARB(7u)) << 40) | 5ul;
    gl_Position = vec4(pos, 0.0, 1.0);
})",
                            R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
flat in uint64_t big;
flat in uint size;
flat in int all;
out vec4 color;
void main() {
    bool ok = big == ((7ul << 40) | 5ul) && size == 32u && all == 1;
    color = ok ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
})");
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), green));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// 64-bit integer varyings of every shape: vectors, arrays, blocks, next to
// float varyings (their locations must agree between the stages).
GPU_TEST_VERSION(gpu_int64_varyings, 46) {
    const char* common = R"(
#extension GL_ARB_gpu_shader_int64 : require
)";
    std::string vs = std::string("#version 460 core\n") + common + R"(
layout(location = 0) in vec2 pos;
flat out int64_t s;
out vec2 tint;
flat out u64vec2 v2;
flat out i64vec3 v3;
flat out u64vec4 v4;
flat out int64_t arr[2];
flat out i64vec3 arr3[2];
out Block { flat uint64_t a; vec2 b; flat i64vec4 c; } blk;
void main() {
    s = -0x123456789abl;
    tint = vec2(0.25, 0.75);
    v2 = u64vec2(0xfedcba9876543210ul, 3ul);
    v3 = i64vec3(-1l, 0x7fffffffffffffffl, -0x100000000l);
    v4 = u64vec4(1ul << 63, 2ul, 0xffffffff00000000ul, 42ul);
    arr[0] = 5l; arr[1] = -(1l << 40);
    arr3[0] = i64vec3(1l, 2l, 3l); arr3[1] = i64vec3(-4l, 5l << 33, -6l);
    blk.a = 0xdeadbeefcafef00dul;
    blk.b = vec2(0.5, 0.125);
    blk.c = i64vec4(-7l, 8l << 50, 9l, -(10l << 31));
    gl_Position = vec4(pos, 0.0, 1.0);
})";
    std::string fs = std::string("#version 460 core\n") + common + R"(
flat in int64_t s;
in vec2 tint;
flat in u64vec2 v2;
flat in i64vec3 v3;
flat in u64vec4 v4;
flat in int64_t arr[2];
flat in i64vec3 arr3[2];
in Block { flat uint64_t a; vec2 b; flat i64vec4 c; } blk;
out vec4 color;
void main() {
    bool ok = s == -0x123456789abl && abs(tint.x - 0.25) < 0.01 && abs(tint.y - 0.75) < 0.01 &&
              v2 == u64vec2(0xfedcba9876543210ul, 3ul) &&
              v3 == i64vec3(-1l, 0x7fffffffffffffffl, -0x100000000l) &&
              v4 == u64vec4(1ul << 63, 2ul, 0xffffffff00000000ul, 42ul) &&
              arr[0] == 5l && arr[1] == -(1l << 40) &&
              arr3[0] == i64vec3(1l, 2l, 3l) && arr3[1] == i64vec3(-4l, 5l << 33, -6l) &&
              blk.a == 0xdeadbeefcafef00dul && abs(blk.b.x - 0.5) < 0.01 && abs(blk.b.y - 0.125) < 0.01 &&
              blk.c == i64vec4(-7l, 8l << 50, 9l, -(10l << 31));
    color = ok ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
})";
    GLuint p = gpu::program(vs.c_str(), fs.c_str());
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), green));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

namespace {
GLuint programOf(std::initializer_list<std::pair<GLenum, const char*>> stages) {
    GLuint p = glCreateProgram();
    for (const auto& [kind, source] : stages) {
        GLuint s = glCreateShader(kind);
        glShaderSource(s, 1, &source, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[4096] = {};
            glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            std::fprintf(stderr, "  compile failed:\n%s\n", log);
        }
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[8192] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  link failed:\n%s\n", log);
    }
    CHECK(linked);
    return p;
}

void checkGreenQuad(GLuint p, GLenum mode, GLsizei count) {
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(mode, 0, count);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), green));
    glDeleteVertexArrays(1, &vao);
}
}  // namespace

// 64-bit integer varyings through the emulated geometry and tessellation stages.
GPU_TEST_VERSION(gpu_int64_varyings_geometry_tessellation, 46) {
    const char* vs = R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
layout(location = 0) in vec2 pos;
flat out u64vec3 big;
void main() { big = u64vec3(0x0123456789abcdeful, uint64_t(gl_VertexID) << 36, ~0ul); gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* gs = R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
flat in u64vec3 big[];
flat out u64vec3 outBig;
flat out int64_t sum;
void main() {
    for (int i = 0; i < 3; ++i) {
        outBig = big[0];
        sum = int64_t(big[0].y + big[1].y + big[2].y) - 1l;
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
})";
    const char* fs = R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
flat in u64vec3 outBig;
flat in int64_t sum;
out vec4 color;
void main() {
    bool ok = outBig.x == 0x0123456789abcdeful && outBig.z == ~0ul && (outBig.y & 0xfffffffffuL) == 0ul && sum >= 2l << 36;
    color = ok ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
})";
    GLuint p = programOf({{GL_VERTEX_SHADER, vs}, {GL_GEOMETRY_SHADER, gs}, {GL_FRAGMENT_SHADER, fs}});
    checkGreenQuad(p, GL_TRIANGLE_STRIP, 4);
    glDeleteProgram(p);

    const char* tcs = R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
layout(vertices = 3) out;
flat in u64vec3 big[];
flat out i64vec2 ctl[];
void main() {
    ctl[gl_InvocationID] = i64vec2(int64_t(big[gl_InvocationID].x), -int64_t(gl_InvocationID) << 40);
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_TessLevelInner[0] = 1.0;
    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 1.0;
})";
    const char* tes = R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
layout(triangles) in;
flat in i64vec2 ctl[];
flat out u64vec3 outBig;
flat out int64_t sum;
void main() {
    outBig = u64vec3(uint64_t(ctl[0].x), 0ul, ~0ul);
    sum = -(ctl[0].y + ctl[1].y + ctl[2].y) + (2l << 36);
    gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position +
                  gl_TessCoord.z * gl_in[2].gl_Position;
})";
    // The quad as two patches of three vertices.
    p = programOf({{GL_VERTEX_SHADER, vs}, {GL_TESS_CONTROL_SHADER, tcs}, {GL_TESS_EVALUATION_SHADER, tes}, {GL_FRAGMENT_SHADER, fs}});
    glUseProgram(p);
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    GLuint vao = gpu::quad();
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_PATCHES, 0, 3);
    glDrawArrays(GL_PATCHES, 1, 3);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), green));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_ARB_compute_variable_group_size: the group size of each dispatch, read
// through gl_LocalGroupSizeARB; dispatch and query errors; limits.
GPU_TEST_VERSION(gpu_compute_variable_group_size, 46) {
    CHECK(advertised("GL_ARB_compute_variable_group_size"));
    auto dispatchGroupSize = proc<void (*)(GLuint, GLuint, GLuint, GLuint, GLuint, GLuint)>("glDispatchComputeGroupSizeARB");
    GLint invocations = 0, sizes[3] = {};
    glGetIntegerv(GL_MAX_COMPUTE_VARIABLE_GROUP_INVOCATIONS_ARB, &invocations);
    CHECK(invocations >= 512);
    for (GLuint d = 0; d < 3; ++d) glGetIntegeri_v(GL_MAX_COMPUTE_VARIABLE_GROUP_SIZE_ARB, d, &sizes[d]);
    CHECK(sizes[0] >= 512 && sizes[1] >= 512 && sizes[2] >= 64);
    CHECK_GL();
    GLuint p = computeProgram(R"(#version 430 core
#extension GL_ARB_compute_variable_group_size : require
layout(local_size_variable) in;
layout(std430, binding = 0) buffer B { uint total; uvec4 size; uint ids[]; };
void main() {
    atomicAdd(total, 1u);
    if (gl_GlobalInvocationID == uvec3(0u)) size = uvec4(gl_LocalGroupSizeARB, gl_LocalGroupSizeARB.x * 2u);
    uint index = gl_GlobalInvocationID.x + gl_GlobalInvocationID.y * gl_NumWorkGroups.x * gl_LocalGroupSizeARB.x;
    ids[index] = gl_LocalInvocationIndex;
})");
    GLint active = 0;
    glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &active);
    CHECK_EQ(active, 0);  // the stand-in uniform is hidden
    std::vector<uint32_t> data(8 + 4096, 0);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    GLint size[3] = {};
    glGetProgramiv(p, GL_COMPUTE_WORK_GROUP_SIZE, size);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glDispatchCompute(1, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    dispatchGroupSize(1, 1, 1, 0, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    dispatchGroupSize(1, 1, 1, 1024, 2, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    dispatchGroupSize(1, 1, 1, 1, 1, 65);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    dispatchGroupSize(3, 2, 1, 48, 5, 1);  // 6 groups of 240
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    std::vector<uint32_t> got = readBuffer<uint32_t>(b, 8 + 3 * 48 * 2 * 5);
    CHECK_EQ(got[0], 6u * 240u);
    CHECK_EQ(got[4], 48u);
    CHECK_EQ(got[5], 5u);
    CHECK_EQ(got[6], 1u);
    CHECK_EQ(got[7], 96u);
    // Invocation (x = 50, y = 7): group (1, 1), local (2, 2): index 2 + 2 * 48.
    CHECK_EQ(got[8 + 50 + 7 * 3 * 48], 2u + 2u * 48u);
    dispatchGroupSize(1, 1, 1, 1024, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    got = readBuffer<uint32_t>(b, 8);
    CHECK_EQ(got[0], 6u * 240u + 1024u);
    CHECK_EQ(got[4], 1024u);
    CHECK_GL();
    // A fixed-size program does not take a group size.
    GLuint fixed = computeProgram(R"(#version 430 core
layout(local_size_x = 4) in;
layout(std430, binding = 0) buffer B { uint total; };
void main() { atomicAdd(total, 1u); })");
    glUseProgram(fixed);
    dispatchGroupSize(1, 1, 1, 4, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    // gl_WorkGroupSize is no constant with a variable size.
    GLuint bad = computeProgram(R"(#version 430 core
#extension GL_ARB_compute_variable_group_size : require
layout(local_size_variable) in;
layout(std430, binding = 0) buffer B { uint total; };
void main() { total = gl_WorkGroupSize.x; })", false);
    GLint linked = 1;
    glGetProgramiv(bad, GL_LINK_STATUS, &linked);
    CHECK_EQ(linked, 0);
    glDeleteProgram(bad);
    glDeleteProgram(fixed);
    glDeleteProgram(p);
    glDeleteBuffers(1, &b);
    CHECK_GL();
}

// GL_ARB_fragment_shader_interlock: read-modify-write of an image (and a
// storage buffer) by overlapping fragments of one draw, ordered by the
// interlock (Metal raster order groups): no update is lost.
GPU_TEST_VERSION(gpu_fragment_shader_interlock, 46) {
    if (!advertised("GL_ARB_fragment_shader_interlock")) return;  // raster order groups
    const char* vs = R"(#version 460 core
layout(location = 0) in vec2 pos;
void main() { gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* fs = R"(#version 460 core
#extension GL_ARB_fragment_shader_interlock : require
layout(pixel_interlock_ordered) in;
layout(r32ui, binding = 0) uniform coherent uimage2D counts;
layout(std430, binding = 0) coherent buffer B { uint sums[]; };
out vec4 color;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    beginInvocationInterlockARB();
    uint c = imageLoad(counts, p).x;
    imageStore(counts, p, uvec4(c + 1u));
    uint i = uint(p.y) * 64u + uint(p.x);
    sums[i] = sums[i] * 2u + 1u;
    endInvocationInterlockARB();
    color = vec4(0.0, 1.0, 0.0, 1.0);
})";
    GLuint p = gpu::program(vs, fs);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 64, 64);
    std::vector<uint32_t> zeros(64 * 64, 0);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 64, 64, GL_RED_INTEGER, GL_UNSIGNED_INT, zeros.data());
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
    GLuint b = storageBuffer(0, zeros);
    // 64 full-screen quads in one draw: 64 overlapping fragments per pixel.
    std::vector<float> quads;
    for (int q = 0; q < 64; ++q)
        for (float v : {-1.f, -1.f, 1.f, -1.f, -1.f, 1.f, -1.f, 1.f, 1.f, -1.f, 1.f, 1.f}) quads.push_back(v);
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(quads.size() * sizeof(float)), quads.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glUseProgram(p);
    glDrawArrays(GL_TRIANGLES, 0, 64 * 6);
    glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    std::vector<uint32_t> counts(64 * 64, 0);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, counts.data());
    const std::vector<uint32_t> sums = readBuffer<uint32_t>(b, 64 * 64);
    size_t wrong = 0;
    for (size_t i = 0; i < counts.size(); ++i) wrong += counts[i] != 64u || sums[i] != 0xffffffffu;
    CHECK_EQ(wrong, size_t{0});
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &b);
    glDeleteTextures(1, &tex);
    glDeleteProgram(p);
    CHECK_GL();
}

#define CHECK_NEAR(a, b, tolerance) CHECK(std::fabs((a) - (b)) <= (tolerance))

namespace {

// Samples a 2x2 (level 0) R32F texture at its centre with `minFilter` and
// the reduction mode, through a texture's or a sampler object's state. With
// `border`: at (0, 0.25), half on a CLAMP_TO_BORDER border of 0.6 (emulated
// in the shader: Metal has no such border colour) and half on texel (0, 0).
float reducedSample(GLenum minFilter, GLenum mode, bool samplerObject, bool border = false) {
    const char* cs = R"(#version 430
layout(local_size_x = 1) in;
uniform sampler2D t;
uniform vec2 at;
layout(std430, binding = 0) buffer B { float r[]; };
void main() { r[0] = textureLod(t, at, 0.0).r; })";
    GLuint p = computeProgram(cs);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    const float level0[4] = {0.0f, 0.25f, 0.5f, 1.0f};
    const float level1[1] = {0.75f};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, 2, 2, 0, GL_RED, GL_FLOAT, level0);
    glTexImage2D(GL_TEXTURE_2D, 1, GL_R32F, 1, 1, 0, GL_RED, GL_FLOAT, level1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 1);
    GLuint sampler = 0;
    if (samplerObject) {
        glGenSamplers(1, &sampler);
        glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(minFilter));
        glSamplerParameteri(sampler, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glSamplerParameteri(sampler, GL_TEXTURE_REDUCTION_MODE_ARB, static_cast<GLint>(mode));
        glBindSampler(0, sampler);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, static_cast<GLint>(minFilter));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_REDUCTION_MODE_ARB, static_cast<GLint>(mode));
    }
    if (border) {
        const float color[4] = {0.6f, 0.6f, 0.6f, 1.0f};
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
        glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, color);
        if (sampler) {
            glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_BORDER);
            proc<void (*)(GLuint, GLenum, const GLfloat*)>("glSamplerParameterfv")(sampler, GL_TEXTURE_BORDER_COLOR, color);
        }
    }
    GLuint b = storageBuffer(0, std::vector<float>{-1.0f});
    glUseProgram(p);
    glUniform2f(glGetUniformLocation(p, "at"), border ? 0.0f : 0.5f, border ? 0.25f : 0.5f);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const float r = readBuffer<float>(b, 1)[0];
    glBindSampler(0, 0);
    if (sampler) glDeleteSamplers(1, &sampler);
    glDeleteBuffers(1, &b);
    glDeleteTextures(1, &tex);
    glDeleteProgram(p);
    return r;
}

}  // namespace

// GL_ARB_texture_filter_minmax: the minimum or maximum of the texels a
// linear filter would weigh, from texture and sampler object state.
GPU_TEST_VERSION(gpu_texture_filter_minmax, 46) {
    if (!advertised("GL_ARB_texture_filter_minmax")) return;  // macOS 15
    for (bool samplerObject : {false, true}) {
        for (GLenum filter : {GL_LINEAR, GL_LINEAR_MIPMAP_NEAREST}) {
            CHECK_NEAR(reducedSample(filter, GL_WEIGHTED_AVERAGE_ARB, samplerObject), 0.4375f, 0.01f);
            CHECK_NEAR(reducedSample(filter, GL_MIN, samplerObject), 0.0f, 0.001f);
            CHECK_NEAR(reducedSample(filter, GL_MAX, samplerObject), 1.0f, 0.001f);
        }
        CHECK_NEAR(reducedSample(GL_NEAREST, GL_MAX, samplerObject), 1.0f, 0.001f);  // the texel at (0.5, 0.5)
        CHECK_NEAR(reducedSample(GL_LINEAR, GL_WEIGHTED_AVERAGE_ARB, samplerObject, true), 0.3f, 0.01f);
        CHECK_NEAR(reducedSample(GL_LINEAR, GL_MIN, samplerObject, true), 0.0f, 0.001f);
        CHECK_NEAR(reducedSample(GL_LINEAR, GL_MAX, samplerObject, true), 0.6f, 0.001f);
    }
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    GLint mode = 0;
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_REDUCTION_MODE_ARB, &mode);
    CHECK_EQ(mode, GLint{GL_WEIGHTED_AVERAGE_ARB});
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_REDUCTION_MODE_ARB, GL_LINEAR);
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_ENUM});
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_REDUCTION_MODE_ARB, GL_MAX);
    glGetTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_REDUCTION_MODE_ARB, &mode);
    CHECK_EQ(mode, GLint{GL_MAX});
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

// GL_ARB_seamless_cubemap_per_texture: a texture and sampler parameter,
// FALSE at first (Metal samples cube maps seamlessly either way).
GPU_TEST_VERSION(gpu_seamless_cubemap_per_texture, 46) {
    CHECK(advertised("GL_ARB_seamless_cubemap_per_texture"));
    GLuint tex = 0, sampler = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_CUBE_MAP, tex);
    GLint v = -1;
    glGetTexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_SEAMLESS, &v);
    CHECK_EQ(v, GLint{GL_FALSE});
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_SEAMLESS, GL_TRUE);
    glGetTexParameteriv(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_SEAMLESS, &v);
    CHECK_EQ(v, GLint{GL_TRUE});
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_CUBE_MAP_SEAMLESS, 2);
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_VALUE});
    glGenSamplers(1, &sampler);
    proc<void (*)(GLuint, GLenum, GLint*)>("glGetSamplerParameteriv")(sampler, GL_TEXTURE_CUBE_MAP_SEAMLESS, &v);
    CHECK_EQ(v, GLint{GL_FALSE});
    glSamplerParameteri(sampler, GL_TEXTURE_CUBE_MAP_SEAMLESS, GL_TRUE);
    proc<void (*)(GLuint, GLenum, GLint*)>("glGetSamplerParameteriv")(sampler, GL_TEXTURE_CUBE_MAP_SEAMLESS, &v);
    CHECK_EQ(v, GLint{GL_TRUE});
    glDeleteSamplers(1, &sampler);
    glDeleteTextures(1, &tex);
    CHECK_GL();
}

// GL_EXT_depth_bounds_test: a quad drawn over a depth buffer holding 0.25
// on the left and 0.75 on the right, with bounds [0.5, 1]: only the right
// half is drawn. The fragments' own depth does not matter.
GPU_TEST_VERSION(gpu_depth_bounds_test, 46) {
    if (!advertised("GL_EXT_depth_bounds_test")) return;  // macOS 15
    auto depthBounds = proc<void (*)(GLclampd, GLclampd)>("glDepthBoundsEXT");
    GLuint fbo = 0, color = 0, depth = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &color);
    glBindRenderbuffer(GL_RENDERBUFFER, color);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 64, 64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, color);
    glGenRenderbuffers(1, &depth);
    glBindRenderbuffer(GL_RENDERBUFFER, depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, 64, 64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, depth);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), GLenum{GL_FRAMEBUFFER_COMPLETE});
    glViewport(0, 0, 64, 64);
    const char* vs = R"(#version 460 core
layout(location = 0) in vec2 pos;
uniform float z;
void main() { gl_Position = vec4(pos, z, 1.0); })";
    const char* fs = R"(#version 460 core
uniform vec4 c;
out vec4 color;
void main() { color = c; })";
    GLuint p = gpu::program(vs, fs);
    glUseProgram(p);
    const float quad[] = {-1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, 1};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glClearColor(0, 0, 0, 1);
    glClearDepth(1.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    // Depth 0.25 on the left, 0.75 on the right (z -0.5 and 0.5).
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_ALWAYS);
    glEnable(GL_SCISSOR_TEST);
    glUniform4f(glGetUniformLocation(p, "c"), 0, 0, 0, 1);
    for (int half = 0; half < 2; ++half) {
        glScissor(half * 32, 0, 32, 64);
        glUniform1f(glGetUniformLocation(p, "z"), half ? 0.5f : -0.5f);
        glDrawArrays(GL_TRIANGLES, 0, 6);
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    auto isEnabled = proc<GLboolean (*)(GLenum)>("glIsEnabled");
    CHECK(!isEnabled(GL_DEPTH_BOUNDS_TEST_EXT));
    depthBounds(0.5, 1.0);
    glEnable(GL_DEPTH_BOUNDS_TEST_EXT);
    CHECK(isEnabled(GL_DEPTH_BOUNDS_TEST_EXT));
    GLdouble bounds[2] = {};
    proc<void (*)(GLenum, GLdouble*)>("glGetDoublev")(GL_DEPTH_BOUNDS_EXT, bounds);
    CHECK_EQ(bounds[0], 0.5);
    CHECK_EQ(bounds[1], 1.0);
    glUniform1f(glGetUniformLocation(p, "z"), -0.9f);  // its own depth is outside the bounds
    glUniform4f(glGetUniformLocation(p, "c"), 0, 1, 0, 1);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    uint8_t left[4] = {}, right[4] = {};
    glReadPixels(16, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
    glReadPixels(48, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, right);
    CHECK_EQ(int(left[1]), 0);
    CHECK_EQ(int(right[1]), 255);
    // Off: both halves.
    glDisable(GL_DEPTH_BOUNDS_TEST_EXT);
    glUniform4f(glGetUniformLocation(p, "c"), 0, 0, 1, 1);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glReadPixels(16, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, left);
    CHECK_EQ(int(left[2]), 255);
    depthBounds(0.75, 0.25);
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_VALUE});
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteRenderbuffers(1, &depth);
    glDeleteRenderbuffers(1, &color);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_EXT_shader_image_load_store: a GLSL 1.30 fragment shader's size
// qualifiers (an integer image's atomics, a float image read in its unit's
// format) and glBindImageTextureEXT.
GPU_TEST_VERSION(gpu_ext_shader_image_load_store, 46) {
    CHECK(advertised("GL_EXT_shader_image_load_store"));
    auto bindImage = proc<void (*)(GLuint, GLuint, GLint, GLboolean, GLint, GLenum, GLint)>("glBindImageTextureEXT");
    auto barrier = proc<void (*)(GLbitfield)>("glMemoryBarrierEXT");
    CHECK(bindImage && barrier);
    if (!bindImage || !barrier) return;
    const char* vs = R"(#version 130
in vec2 pos;
void main() { gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* fs = R"(#version 130
#extension GL_EXT_shader_image_load_store : require
layout(size1x32) coherent uniform uimage2D counts;
layout(size4x32) uniform image2D source;
uniform layout(size1x32) image2D sink;
out vec4 color;
void main() {
    ivec2 p = ivec2(gl_FragCoord.xy);
    imageAtomicAdd(counts, p, 1u);
    vec4 s = imageLoad(source, p);
    imageStore(sink, p, vec4(s.g * 2.0));
    color = vec4(0.0, 1.0, 0.0, 1.0);
})";
    GLuint p = gpu::program(vs, fs);
    CHECK(p != 0);
    if (!p) return;
    glBindAttribLocation(p, 0, "pos");
    glLinkProgram(p);
    GLuint tex[3] = {};
    glGenTextures(3, tex);
    std::vector<uint32_t> zeros(16 * 16, 0);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 16, 16);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RED_INTEGER, GL_UNSIGNED_INT, zeros.data());
    // An RGBA32F unit for the size4x32 float image, read in that format.
    std::vector<float> source(16 * 16 * 4, 0.25f);
    glBindTexture(GL_TEXTURE_2D, tex[1]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA32F, 16, 16);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 16, 16, GL_RGBA, GL_FLOAT, source.data());
    glBindTexture(GL_TEXTURE_2D, tex[2]);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, 16, 16);
    bindImage(0, tex[0], 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
    bindImage(1, tex[1], 0, GL_FALSE, 0, GL_READ_ONLY, GL_RGBA32F);
    bindImage(2, tex[2], 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32F);
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "counts"), 0);
    glUniform1i(glGetUniformLocation(p, "source"), 1);
    glUniform1i(glGetUniformLocation(p, "sink"), 2);
    GLuint fbo = 0, rb = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 16, 16);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    glViewport(0, 0, 16, 16);
    const float quad[] = {-1, -1, 1, -1, -1, 1, -1, 1, 1, -1, 1, 1};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    barrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
    std::vector<uint32_t> counts(16 * 16);
    glBindTexture(GL_TEXTURE_2D, tex[0]);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, counts.data());
    std::vector<float> sink(16 * 16);
    glBindTexture(GL_TEXTURE_2D, tex[2]);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, sink.data());
    size_t wrong = 0;
    for (size_t i = 0; i < counts.size(); ++i) wrong += counts[i] != 2u || sink[i] != 0.5f;
    CHECK_EQ(wrong, size_t{0});
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &fbo);
    glDeleteRenderbuffers(1, &rb);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(3, tex);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_ARB_shading_language_include: named strings, absolute and relative
// includes (search paths, the including string's directory), include
// guards, an include in an #if not taken, and the errors.
GPU_TEST_VERSION(gpu_shading_language_include, 46) {
    CHECK(advertised("GL_ARB_shading_language_include"));
    auto namedString = proc<void (*)(GLenum, GLint, const GLchar*, GLint, const GLchar*)>("glNamedStringARB");
    auto deleteNamedString = proc<void (*)(GLint, const GLchar*)>("glDeleteNamedStringARB");
    auto isNamedString = proc<GLboolean (*)(GLint, const GLchar*)>("glIsNamedStringARB");
    auto getNamedString = proc<void (*)(GLint, const GLchar*, GLsizei, GLint*, GLchar*)>("glGetNamedStringARB");
    auto getNamedStringiv = proc<void (*)(GLint, const GLchar*, GLenum, GLint*)>("glGetNamedStringivARB");
    auto compileInclude = proc<void (*)(GLuint, GLsizei, const GLchar* const*, const GLint*)>("glCompileShaderIncludeARB");
    namedString(GL_SHADER_INCLUDE_ARB, -1, "/lib/guard.glsl", -1, "#ifndef GUARD\n#define GUARD\n#include \"value.glsl\"\n#endif\n");
    namedString(GL_SHADER_INCLUDE_ARB, -1, "/lib/value.glsl", -1, "const uint kValue = 40u;\n#include \"guard.glsl\"\n");
    namedString(GL_SHADER_INCLUDE_ARB, 10, "/other/twoXX", -1, "uint two() { return 2u; }\n");  // "/other/two"
    CHECK_GL();
    CHECK(isNamedString(-1, "/lib/./guard.glsl"));
    CHECK(isNamedString(-1, "/other/two"));
    CHECK(!isNamedString(-1, "/other/twoXX"));
    CHECK(!isNamedString(-1, "lib/value.glsl"));  // not absolute: FALSE, no error
    GLint length = 0;
    getNamedStringiv(-1, "/other/two", GL_NAMED_STRING_LENGTH_ARB, &length);
    CHECK_EQ(length, GLint{27});
    char text[8] = {};
    GLint got = 0;
    getNamedString(-1, "/other/../other/two", sizeof(text), &got, text);
    CHECK_EQ(got, GLint{7});
    CHECK_EQ(std::string(text), std::string("uint tw"));
    CHECK_GL();
    namedString(GL_SHADER_INCLUDE_ARB, -1, "relative.glsl", -1, "");
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_VALUE});
    namedString(GL_SHADER_INCLUDE_ARB, -1, "/a//b", -1, "");
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_VALUE});
    namedString(GL_FRAGMENT_SHADER, -1, "/a", -1, "");
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_ENUM});
    deleteNamedString(-1, "/missing");
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_OPERATION});
    getNamedStringiv(-1, "/missing", GL_NAMED_STRING_LENGTH_ARB, &length);
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_OPERATION});

    const char* cs = R"(#version 430
#extension GL_ARB_shading_language_include : require
#include "/lib/guard.glsl"
#include <guard.glsl>
#include "two"
#if 0
#include "/not/there.glsl"
#endif
layout(local_size_x = 1) in;
layout(std430, binding = 0) buffer B { uint r[]; };
void main() { r[0] = kValue + two(); })";
    GLuint s = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(s, 1, &cs, nullptr);
    // Without search paths the relative includes find nothing.
    glCompileShader(s);
    GLint ok = 1;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    CHECK(!ok);
    const char* paths[] = {"/lib", "/other"};
    compileInclude(s, 2, paths, nullptr);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    CHECK(ok);
    if (!ok) {
        char log[2048] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "%s\n", log);
    }
    // Named strings are read when the shader compiles, not when it links.
    namedString(GL_SHADER_INCLUDE_ARB, -1, "/lib/value.glsl", -1, "const uint kValue = 1000u;\n");
    GLuint p = glCreateProgram();
    glAttachShader(p, s);
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    CHECK(ok);
    GLuint b = storageBuffer(0, std::vector<uint32_t>{0});
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    CHECK_EQ(readBuffer<uint32_t>(b, 1)[0], 42u);
    const char* bad[] = {"lib"};
    compileInclude(s, 1, bad, nullptr);
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_VALUE});
    for (const char* name : {"/lib/guard.glsl", "/lib/value.glsl", "/other/two"}) deleteNamedString(-1, name);
    CHECK(!isNamedString(-1, "/other/two"));
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    glDeleteShader(s);
    CHECK_GL();
}

namespace {

// The share of a one-pixel 4x framebuffer's samples a rectangle of NDC
// [x0, x1] x [y0, y1] covers, with the given sample locations (or the
// default ones), resolved.
float coveredShare(GLuint program, float x0, float x1, float y0, float y1, const float* locations) {
    GLuint fbo = 0, rb = 0, resolveFbo = 0, resolveRb = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorageMultisample(GL_RENDERBUFFER, 4, GL_RGBA8, 1, 1);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    auto parameter = proc<void (*)(GLenum, GLenum, GLint)>("glFramebufferParameteri");
    auto sampleLocations = proc<void (*)(GLenum, GLuint, GLsizei, const GLfloat*)>("glFramebufferSampleLocationsfvARB");
    if (locations) {
        sampleLocations(GL_FRAMEBUFFER, 0, 4, locations);
        parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_PROGRAMMABLE_SAMPLE_LOCATIONS_ARB, GL_TRUE);
    }
    glViewport(0, 0, 1, 1);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    const float quad[] = {x0, y0, x1, y0, x0, y1, x0, y1, x1, y0, x1, y1};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glUseProgram(program);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glGenFramebuffers(1, &resolveFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, resolveFbo);
    glGenRenderbuffers(1, &resolveRb);
    glBindRenderbuffer(GL_RENDERBUFFER, resolveRb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 1, 1);
    glFramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, resolveRb);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glBlitFramebuffer(0, 0, 1, 1, 0, 0, 1, 1, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, resolveFbo);
    uint8_t pixel[4] = {};
    glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteFramebuffers(1, &fbo);
    glDeleteFramebuffers(1, &resolveFbo);
    glDeleteRenderbuffers(1, &rb);
    glDeleteRenderbuffers(1, &resolveRb);
    return pixel[1] / 255.0f;
}

}  // namespace

// GL_ARB_sample_locations: rasterization at the programmed locations
// (in GL's pixel space, y up), and their state and queries.
GPU_TEST_VERSION(gpu_sample_locations, 46) {
    if (!advertised("GL_ARB_sample_locations")) return;  // GPUs without programmable sample positions
    const char* vs = R"(#version 460 core
layout(location = 0) in vec2 pos;
void main() { gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* fs = R"(#version 460 core
out vec4 color;
void main() { color = vec4(0.0, 1.0, 0.0, 1.0); })";
    GLuint p = gpu::program(vs, fs);
    // The left half of the pixel: half the default samples.
    CHECK_NEAR(coveredShare(p, -1, 0, -1, 1, nullptr), 0.5f, 0.02f);
    const float left[8] = {0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f};
    const float right[8] = {0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f, 0.75f, 0.5f};
    const float low[8] = {0.5f, 0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f, 0.25f};
    const float mixed[8] = {0.25f, 0.5f, 0.25f, 0.5f, 0.25f, 0.5f, 0.75f, 0.5f};
    CHECK_NEAR(coveredShare(p, -1, 0, -1, 1, left), 1.0f, 0.02f);
    CHECK_NEAR(coveredShare(p, -1, 0, -1, 1, right), 0.0f, 0.02f);
    CHECK_NEAR(coveredShare(p, -1, 0, -1, 1, mixed), 0.75f, 0.02f);
    // The bottom half (GL window y below the pixel's centre).
    CHECK_NEAR(coveredShare(p, -1, 1, -1, 0, low), 1.0f, 0.02f);
    CHECK_NEAR(coveredShare(p, -1, 1, 0, 1, low), 0.0f, 0.02f);

    GLint v = 0;
    glGetIntegerv(GL_SAMPLE_LOCATION_SUBPIXEL_BITS_ARB, &v);
    CHECK_EQ(v, 4);
    glGetIntegerv(GL_SAMPLE_LOCATION_PIXEL_GRID_WIDTH_ARB, &v);
    CHECK_EQ(v, 1);
    GLint table = 0;
    glGetIntegerv(GL_PROGRAMMABLE_SAMPLE_LOCATION_TABLE_SIZE_ARB, &table);
    CHECK(table >= 4);
    auto sampleLocations = proc<void (*)(GLenum, GLuint, GLsizei, const GLfloat*)>("glFramebufferSampleLocationsfvARB");
    auto namedSampleLocations = proc<void (*)(GLuint, GLuint, GLsizei, const GLfloat*)>("glNamedFramebufferSampleLocationsfvARB");
    auto getMultisample = proc<void (*)(GLenum, GLuint, GLfloat*)>("glGetMultisamplefv");
    auto getParameter = proc<void (*)(GLenum, GLenum, GLint*)>("glGetFramebufferParameteriv");
    auto parameter = proc<void (*)(GLenum, GLenum, GLint)>("glFramebufferParameteri");
    sampleLocations(GL_FRAMEBUFFER, static_cast<GLuint>(table), 1, left);
    CHECK_EQ(glGetError(), GLenum{GL_INVALID_VALUE});
    // The default framebuffer has the state too; locations are clamped and
    // kept in sixteenths.
    const float odd[2] = {1.5f, 0.3f};
    namedSampleLocations(0, 1, 1, odd);
    float got[2] = {};
    getMultisample(GL_PROGRAMMABLE_SAMPLE_LOCATION_ARB, 1, got);
    CHECK_EQ(got[0], 15.0f / 16.0f);
    CHECK_EQ(got[1], 4.0f / 16.0f);
    getMultisample(GL_PROGRAMMABLE_SAMPLE_LOCATION_ARB, 0, got);
    CHECK_EQ(got[0], 0.5f);
    getParameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_PROGRAMMABLE_SAMPLE_LOCATIONS_ARB, &v);
    CHECK_EQ(v, GLint{GL_FALSE});
    parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_PROGRAMMABLE_SAMPLE_LOCATIONS_ARB, GL_TRUE);
    getParameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_PROGRAMMABLE_SAMPLE_LOCATIONS_ARB, &v);
    CHECK_EQ(v, GLint{GL_TRUE});
    parameter(GL_FRAMEBUFFER, GL_FRAMEBUFFER_PROGRAMMABLE_SAMPLE_LOCATIONS_ARB, GL_FALSE);
    proc<void (*)()>("glEvaluateDepthValuesARB")();
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_EXT_separate_shader_objects in a core context: programs linked
// together (not separable) mixed per stage, user varyings matched by name,
// and glUseProgram after it.
GPU_TEST_VERSION(gpu_ext_separate_shader_objects, 46) {
    CHECK(advertised("GL_EXT_separate_shader_objects"));
    auto useStage = proc<void (*)(GLenum, GLuint)>("glUseShaderProgramEXT");
    auto active = proc<void (*)(GLuint)>("glActiveProgramEXT");
    const char* vsRed = R"(#version 460 core
layout(location = 0) in vec2 pos;
out vec4 tint;
void main() { gl_Position = vec4(pos, 0.0, 1.0); tint = vec4(1.0, 0.0, 0.0, 1.0); })";
    const char* fsPlain = R"(#version 460 core
in vec4 tint;
out vec4 color;
void main() { color = tint; })";
    const char* vsGreen = R"(#version 460 core
layout(location = 0) in vec2 pos;
out vec4 tint;
void main() { gl_Position = vec4(pos, 0.0, 1.0); tint = vec4(0.0, 1.0, 0.0, 1.0); })";
    const char* fsScaled = R"(#version 460 core
in vec4 tint;
uniform float scale;
out vec4 color;
void main() { color = tint * scale; })";
    GLuint a = gpu::program(vsRed, fsPlain), b = gpu::program(vsGreen, fsScaled);
    useStage(GL_VERTEX_SHADER, b);    // green
    useStage(GL_FRAGMENT_SHADER, b);  // scaled
    useStage(GL_VERTEX_SHADER, a);    // red after all
    active(b);
    glUniform1f(glGetUniformLocation(b, "scale"), 0.5f);
    CHECK_GL();
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    CHECK(px[0] > 120 && px[0] < 136 && px[1] == 0);  // red, halved
    glDeleteVertexArrays(1, &vao);
    glUseProgram(a);
    GLint current = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    CHECK_EQ(current, static_cast<GLint>(a));
    glDeleteProgram(a);
    glDeleteProgram(b);
    CHECK_GL();
}

// GL_ARB_bindless_texture (issues #137, #139): texture and image handles from
// default-block uniforms, uniform and storage blocks, constructors and
// function arguments; bound-mode sampler uniforms beside them; the
// residency, uniform and immutability rules.
namespace {

struct BindlessProcs {
    PFN_glGetTextureHandleARB getTextureHandle = proc<PFN_glGetTextureHandleARB>("glGetTextureHandleARB");
    PFN_glGetTextureSamplerHandleARB getTextureSamplerHandle =
        proc<PFN_glGetTextureSamplerHandleARB>("glGetTextureSamplerHandleARB");
    PFN_glMakeTextureHandleResidentARB makeResident = proc<PFN_glMakeTextureHandleResidentARB>("glMakeTextureHandleResidentARB");
    PFN_glMakeTextureHandleNonResidentARB makeNonResident =
        proc<PFN_glMakeTextureHandleNonResidentARB>("glMakeTextureHandleNonResidentARB");
    PFN_glIsTextureHandleResidentARB isResident = proc<PFN_glIsTextureHandleResidentARB>("glIsTextureHandleResidentARB");
    PFN_glGetImageHandleARB getImageHandle = proc<PFN_glGetImageHandleARB>("glGetImageHandleARB");
    PFN_glMakeImageHandleResidentARB makeImageResident = proc<PFN_glMakeImageHandleResidentARB>("glMakeImageHandleResidentARB");
    PFN_glMakeImageHandleNonResidentARB makeImageNonResident =
        proc<PFN_glMakeImageHandleNonResidentARB>("glMakeImageHandleNonResidentARB");
    PFN_glIsImageHandleResidentARB isImageResident = proc<PFN_glIsImageHandleResidentARB>("glIsImageHandleResidentARB");
    PFN_glUniformHandleui64ARB uniformHandle = proc<PFN_glUniformHandleui64ARB>("glUniformHandleui64ARB");
    PFN_glProgramUniformHandleui64vARB programUniformHandles =
        proc<PFN_glProgramUniformHandleui64vARB>("glProgramUniformHandleui64vARB");
    PFN_glGetUniformui64vARB getUniformui64 = proc<PFN_glGetUniformui64vARB>("glGetUniformui64vARB");
    PFN_glGetActiveUniform getActiveUniform = proc<PFN_glGetActiveUniform>("glGetActiveUniform");
    PFN_glGetUniformiv getUniformiv = proc<PFN_glGetUniformiv>("glGetUniformiv");
    PFN_glUniform2ui uniform2ui = proc<PFN_glUniform2ui>("glUniform2ui");
};

GLuint solidTexture(GLenum target, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    GLuint t = 0;
    glGenTextures(1, &t);
    glBindTexture(target, t);
    const uint8_t texel[4] = {r, g, b, a};
    glTexStorage2D(target, 1, GL_RGBA8, 1, 1);
    glTexSubImage2D(target, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(target, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(target, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return t;
}

bool nearColor(const float* got, float r, float g, float b, float a) {
    const float want[4] = {r, g, b, a};
    for (int i = 0; i < 4; ++i)
        if (std::fabs(got[i] - want[i]) > 0.01f) return false;
    return true;
}

}  // namespace

GPU_TEST_VERSION(gpu_bindless_texture, 46) {
    if (!advertised("GL_ARB_bindless_texture")) return;  // Metal 3 GPUs
    BindlessProcs gl;
    const GLuint a = solidTexture(GL_TEXTURE_2D, 255, 0, 0, 255), b = solidTexture(GL_TEXTURE_2D, 0, 255, 0, 255),
                 c = solidTexture(GL_TEXTURE_2D, 0, 0, 255, 255), d = solidTexture(GL_TEXTURE_2D, 255, 255, 0, 255),
                 e = solidTexture(GL_TEXTURE_2D, 0, 255, 255, 255), image = solidTexture(GL_TEXTURE_2D, 0, 0, 0, 0);
    GLuint sampler = 0;
    glGenSamplers(1, &sampler);
    glSamplerParameteri(sampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);

    const GLuint64 ha = gl.getTextureHandle(a), hb = gl.getTextureSamplerHandle(b, sampler), hc = gl.getTextureHandle(c),
                   hd = gl.getTextureHandle(d), himg = gl.getImageHandle(image, 0, GL_FALSE, 0, GL_RGBA8);
    CHECK_GL();
    CHECK(ha && hb && hc && hd && himg);
    CHECK(ha != hb && ha != hc && hc != hd && hd != himg);
    // One handle per texture, or texture and sampler, or image parameters.
    CHECK(gl.getTextureHandle(a) == ha);
    CHECK(gl.getTextureSamplerHandle(b, sampler) == hb);
    CHECK(gl.getTextureHandle(b) != hb);
    CHECK(gl.getImageHandle(image, 0, GL_FALSE, 0, GL_RGBA8) == himg);
    CHECK_GL();

    for (GLuint64 h : {ha, hb, hc, hd}) gl.makeResident(h);
    gl.makeImageResident(himg, GL_WRITE_ONLY);
    CHECK_GL();
    CHECK(gl.isResident(ha) == GL_TRUE);
    CHECK(gl.isImageResident(himg) == GL_TRUE);
    gl.makeResident(ha);  // already resident
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(gl.isResident(himg) == GL_FALSE);  // an image handle is not a texture handle
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(gl.isResident(0x7fffffffull) == GL_FALSE);
    CHECK(glGetError() == GL_INVALID_OPERATION);

    // A texture with handles keeps its parameters and image sizes; its
    // texels and a sampler's parameters likewise.
    glBindTexture(GL_TEXTURE_2D, a);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glSamplerParameteri(sampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    // An incomplete texture has no handle.
    GLuint incomplete = 0;
    glGenTextures(1, &incomplete);
    glBindTexture(GL_TEXTURE_2D, incomplete);
    CHECK(gl.getTextureHandle(incomplete) == 0);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(gl.getTextureHandle(0) == 0);
    CHECK(glGetError() == GL_INVALID_VALUE);

    const GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(local_size_x = 1) in;
layout(bindless_sampler) uniform sampler2D direct;
uniform sampler2D bound;
layout(bindless_image, rgba8) writeonly uniform image2D img;
layout(std140, binding = 0) uniform Handles { sampler2D fromBlock; uvec2 raw; } h;
layout(std430, binding = 1) buffer Many { sampler2D many[]; } m;
layout(std430, binding = 2) buffer Out { vec4 results[5]; uvec2 back; };
vec4 helper(sampler2D s) { return textureLod(s, vec2(0.5), 0.0); }
void main() {
    results[0] = textureLod(direct, vec2(0.5), 0.0);
    results[1] = textureLod(h.fromBlock, vec2(0.5), 0.0);
    sampler2D local = sampler2D(h.raw);
    results[2] = helper(local);
    results[3] = textureLod(m.many[1], vec2(0.5), 0.0);
    results[4] = helper(bound);
    imageStore(img, ivec2(0), vec4(0.25, 0.5, 0.75, 1.0));
    back = uvec2(m.many[0]);
})");
    // Reflection: the handle uniforms are samplers and images.
    const GLint directLocation = glGetUniformLocation(p, "direct"), boundLocation = glGetUniformLocation(p, "bound"),
                imgLocation = glGetUniformLocation(p, "img");
    CHECK(directLocation >= 0 && boundLocation >= 0 && imgLocation >= 0);
    GLint count = 0;
    glGetProgramiv(p, GL_ACTIVE_UNIFORMS, &count);
    for (GLint i = 0; i < count; ++i) {
        char name[64] = {};
        GLint size = 0;
        GLenum type = 0;
        gl.getActiveUniform(p, static_cast<GLuint>(i), sizeof(name), nullptr, &size, &type, name);
        if (!std::strcmp(name, "direct") || !std::strcmp(name, "bound") || !std::strcmp(name, "h.fromBlock"))
            CHECK(type == GL_SAMPLER_2D);
        if (!std::strcmp(name, "img")) CHECK(type == GL_IMAGE_2D);
    }

    glUseProgram(p);
    gl.uniformHandle(directLocation, ha);
    gl.programUniformHandles(p, imgLocation, 1, &himg);
    glUniform1i(boundLocation, 3);
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, e);
    glActiveTexture(GL_TEXTURE0);
    CHECK_GL();
    // Handles go only into bindless_sampler and bindless_image uniforms.
    gl.uniformHandle(boundLocation, ha);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    GLuint64 value = 0;
    gl.getUniformui64(p, directLocation, &value);
    CHECK(value == ha);
    GLint unit = -1;
    gl.getUniformiv(p, boundLocation, &unit);
    CHECK(unit == 3);

    struct {
        GLuint64 fromBlock;
        GLuint raw[2];
    } handles = {hb, {static_cast<GLuint>(hc), static_cast<GLuint>(hc >> 32)}};
    GLuint ubo = 0;
    glGenBuffers(1, &ubo);
    glBindBufferBase(GL_UNIFORM_BUFFER, 0, ubo);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(handles), &handles, GL_STATIC_DRAW);
    const GLuint many = storageBuffer<GLuint64>(1, {ha, hd});
    const GLuint out = storageBuffer<float>(2, std::vector<float>(22, -1.0f));
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    CHECK_GL();
    const std::vector<float> results = readBuffer<float>(out, 20);
    CHECK(nearColor(&results[0], 1, 0, 0, 1));   // uniform handle
    CHECK(nearColor(&results[4], 0, 1, 0, 1));   // uniform block member
    CHECK(nearColor(&results[8], 0, 0, 1, 1));   // sampler2D(uvec2) through a function
    CHECK(nearColor(&results[12], 1, 1, 0, 1));  // storage block array
    CHECK(nearColor(&results[16], 0, 1, 1, 1));  // bound sampler uniform (texture unit 3)
    const std::vector<GLuint64> back = readBuffer<GLuint64>(out, 11);
    CHECK(back[10] == ha);  // uvec2(sampler2D)

    // The image handle's texture took the store; sampled through a texture
    // handle made after its storage became writable.
    const GLuint64 himgTexture = gl.getTextureHandle(image);
    gl.makeResident(himgTexture);
    gl.uniformHandle(directLocation, himgTexture);
    // Bound mode again for the bound uniform, now on unit 4 (incomplete: black).
    glUniform1i(boundLocation, 4);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    CHECK_GL();
    const std::vector<float> second = readBuffer<float>(out, 20);
    CHECK(nearColor(&second[0], 0.25f, 0.5f, 0.75f, 1.0f));
    CHECK(nearColor(&second[16], 0, 0, 0, 1));

    // Texels may still change under a handle.
    const uint8_t white[4] = {255, 255, 255, 255};
    glBindTexture(GL_TEXTURE_2D, a);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, white);
    CHECK_GL();
    gl.uniformHandle(directLocation, ha);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    const std::vector<float> third = readBuffer<float>(out, 4);
    CHECK(nearColor(&third[0], 1, 1, 1, 1));

    // Residency ends; deleting a texture deletes its handles.
    gl.makeNonResident(hd);
    CHECK(gl.isResident(hd) == GL_FALSE);
    gl.makeNonResident(hd);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glDeleteTextures(1, &d);
    CHECK(gl.isResident(hd) == GL_FALSE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    gl.makeImageNonResident(himg);
    CHECK_GL();

    GLuint textures[] = {a, b, c, e, image, incomplete};
    glDeleteTextures(6, textures);
    glDeleteSamplers(1, &sampler);
    glDeleteBuffers(1, &ubo);
    glDeleteBuffers(1, &many);
    glDeleteBuffers(1, &out);
    glDeleteProgram(p);
    CHECK_GL();
}

// Handles in vertex and fragment shaders: a depth comparison through a
// handle, a handle passed from the vertex stage as a flat varying, and a
// handle uniform switched to bound mode and back.
GPU_TEST_VERSION(gpu_bindless_texture_draw, 46) {
    if (!advertised("GL_ARB_bindless_texture")) return;  // Metal 3 GPUs
    BindlessProcs gl;
    const GLuint green = solidTexture(GL_TEXTURE_2D, 0, 255, 0, 255), red = solidTexture(GL_TEXTURE_2D, 255, 0, 0, 255);
    GLuint depth = 0;
    glGenTextures(1, &depth);
    glBindTexture(GL_TEXTURE_2D, depth);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_DEPTH_COMPONENT32F, 1, 1);
    const float half = 0.5f;
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &half);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LESS);
    const GLuint64 hgreen = gl.getTextureHandle(green), hdepth = gl.getTextureHandle(depth);
    gl.makeResident(hgreen);
    gl.makeResident(hdepth);
    CHECK_GL();
    const GLuint p = programOf({{GL_VERTEX_SHADER, R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(location = 0) in vec2 position;
uniform uvec2 fromVertex;
flat out sampler2D passed;
void main() {
    passed = sampler2D(fromVertex);
    gl_Position = vec4(position, 0.0, 1.0);
})"},
                                {GL_FRAGMENT_SHADER, R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(bindless_sampler) uniform;
flat in sampler2D passed;
uniform sampler2DShadow shadowMap;
uniform sampler2D either;
out vec4 color;
void main() {
    // 0.25 < 0.5 passes GL_LESS; 0.75 does not.
    float lit = texture(shadowMap, vec3(0.5, 0.5, 0.25)) - texture(shadowMap, vec3(0.5, 0.5, 0.75));
    color = vec4(texture(either, vec2(0.5)).r, texture(passed, vec2(0.5)).g, 0.0, lit);
})"}});
    glUseProgram(p);
    // layout(bindless_sampler) uniform; makes every sampler uniform take handles.
    gl.uniformHandle(glGetUniformLocation(p, "shadowMap"), hdepth);
    gl.uniformHandle(glGetUniformLocation(p, "either"), hgreen);
    gl.uniform2ui(glGetUniformLocation(p, "fromVertex"), static_cast<GLuint>(hgreen), static_cast<GLuint>(hgreen >> 32));
    CHECK_GL();
    GLuint vao = gpu::quad();
    auto drawn = [&] {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        return gpu::readRGBA8(32, 32, 1, 1);
    };
    std::vector<uint8_t> px = drawn();
    const uint8_t fromHandles[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), fromHandles));
    // Bound mode: the unit's texture.
    glUniform1i(glGetUniformLocation(p, "either"), 2);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, red);
    glActiveTexture(GL_TEXTURE0);
    px = drawn();
    const uint8_t fromUnit[4] = {255, 255, 0, 255};
    CHECK(gpu::near(px.data(), fromUnit));
    // And a handle again.
    gl.uniformHandle(glGetUniformLocation(p, "either"), hgreen);
    px = drawn();
    CHECK(gpu::near(px.data(), fromHandles));
    CHECK_GL();

    // A handle as a vertex attribute: a current value, then an array.
    const GLuint q = programOf({{GL_VERTEX_SHADER, R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(location = 0) in vec2 position;
layout(location = 1) in sampler2D fromAttrib;
flat out sampler2D passed;
void main() {
    passed = fromAttrib;
    gl_Position = vec4(position, 0.0, 1.0);
})"},
                                {GL_FRAGMENT_SHADER, R"(#version 460 core
#extension GL_ARB_bindless_texture : require
flat in sampler2D passed;
out vec4 color;
void main() { color = texture(passed, vec2(0.5)); }
)"}});
    glUseProgram(q);
    auto attribL1ui64 = proc<PFN_glVertexAttribL1ui64ARB>("glVertexAttribL1ui64ARB");
    auto getAttribLui64 = proc<PFN_glGetVertexAttribLui64vARB>("glGetVertexAttribLui64vARB");
    auto attribLPointer = proc<PFN_glVertexAttribLPointer>("glVertexAttribLPointer");
    attribL1ui64(1, hgreen);
    GLuint64EXT current[4] = {};
    getAttribLui64(1, GL_CURRENT_VERTEX_ATTRIB, current);
    CHECK(current[0] == hgreen);
    px = drawn();
    CHECK(gpu::near(px.data(), fromHandles));
    const GLuint64 hred = gl.getTextureHandle(red);
    gl.makeResident(hred);
    const GLuint64 perVertex[4] = {hred, hred, hred, hred};
    GLuint attribs = 0;
    glGenBuffers(1, &attribs);
    glBindBuffer(GL_ARRAY_BUFFER, attribs);
    glBufferData(GL_ARRAY_BUFFER, sizeof(perVertex), perVertex, GL_STATIC_DRAW);
    attribLPointer(1, 1, GL_UNSIGNED_INT64_ARB, 0, nullptr);
    glEnableVertexAttribArray(1);
    CHECK_GL();
    px = drawn();
    const uint8_t redPixel[4] = {255, 0, 0, 255};
    CHECK(gpu::near(px.data(), redPixel));
    glDisableVertexAttribArray(1);
    glDeleteBuffers(1, &attribs);
    glDeleteProgram(q);
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    GLuint textures[] = {green, red, depth};
    glDeleteTextures(3, textures);
    glDeleteProgram(p);
    CHECK_GL();
}

// Handles of other targets: a layered cube map image (stored and sized
// through the handle), a 2D array texture and a buffer texture.
GPU_TEST_VERSION(gpu_bindless_texture_targets, 46) {
    if (!advertised("GL_ARB_bindless_texture")) return;  // Metal 3 GPUs
    BindlessProcs gl;
    GLuint cube = 0, array = 0, bufferTexture = 0, texels = 0;
    glGenTextures(1, &cube);
    glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
    glTexStorage2D(GL_TEXTURE_CUBE_MAP, 1, GL_RGBA8, 2, 2);
    glTexParameteri(GL_TEXTURE_CUBE_MAP, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glGenTextures(1, &array);
    glBindTexture(GL_TEXTURE_2D_ARRAY, array);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 1, 1, 3);
    const uint8_t layers[12] = {255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255};
    glTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, 0, 1, 1, 3, GL_RGBA, GL_UNSIGNED_BYTE, layers);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    const float values[4] = {1.0f, 2.0f, 3.0f, 4.0f};
    glGenBuffers(1, &texels);
    glBindBuffer(GL_TEXTURE_BUFFER, texels);
    glBufferData(GL_TEXTURE_BUFFER, sizeof(values), values, GL_STATIC_DRAW);
    glGenTextures(1, &bufferTexture);
    glBindTexture(GL_TEXTURE_BUFFER, bufferTexture);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32F, texels);
    CHECK_GL();

    const GLuint64 himage = gl.getImageHandle(cube, 0, GL_TRUE, 0, GL_RGBA8), harray = gl.getTextureHandle(array),
                   hbuffer = gl.getTextureHandle(bufferTexture);
    CHECK(himage && harray && hbuffer);
    // A layered handle needs a layered target; a layer must exist.
    CHECK(gl.getImageHandle(bufferTexture, 0, GL_TRUE, 0, GL_R32F) == 0);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK(gl.getImageHandle(cube, 0, GL_FALSE, 6, GL_RGBA8) == 0);
    CHECK(glGetError() == GL_INVALID_VALUE);
    // The buffer of a buffer texture with a handle keeps its storage.
    glBufferData(GL_TEXTURE_BUFFER, sizeof(values), values, GL_STATIC_DRAW);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32F, texels);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    gl.makeImageResident(himage, GL_READ_WRITE);
    gl.makeResident(harray);
    gl.makeResident(hbuffer);
    CHECK_GL();

    const GLuint q = computeProgram(R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(local_size_x = 1) in;
layout(bindless_image, rgba8) uniform imageCube faces;
layout(std430, binding = 0) buffer Handles { uvec2 layered, texels; };
layout(std430, binding = 1) buffer Out { vec4 layer; float texel; int pad; ivec2 cubeSize; };
void main() {
    imageStore(faces, ivec3(1, 1, 3), vec4(1.0, 0.5, 0.0, 1.0));
    cubeSize = imageSize(faces);
    layer = texture(sampler2DArray(layered), vec3(0.5, 0.5, 2.0));
    texel = texelFetch(samplerBuffer(texels), 3).r;
})");
    glUseProgram(q);
    gl.uniformHandle(glGetUniformLocation(q, "faces"), himage);
    const GLuint handles = storageBuffer<GLuint64>(0, {harray, hbuffer});
    const GLuint out = storageBuffer<float>(1, std::vector<float>(8, -1.0f));
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    CHECK_GL();
    const std::vector<float> results = readBuffer<float>(out, 5);
    CHECK(nearColor(&results[0], 0, 0, 1, 1));
    CHECK(std::fabs(results[4] - 4.0f) < 1e-6f);
    const std::vector<GLint> size = readBuffer<GLint>(out, 8);
    CHECK(size[6] == 2 && size[7] == 2);
    // The store went to face 3 (-Y), texel (1, 1).
    uint8_t face[16] = {};
    glBindTexture(GL_TEXTURE_CUBE_MAP, cube);
    glGetTexImage(GL_TEXTURE_CUBE_MAP_NEGATIVE_Y, 0, GL_RGBA, GL_UNSIGNED_BYTE, face);
    const uint8_t stored[4] = {255, 128, 0, 255};
    CHECK(gpu::near(face + 12, stored));
    CHECK_GL();

    GLuint textures[] = {cube, array, bufferTexture};
    glDeleteTextures(3, textures);
    glDeleteBuffers(1, &texels);
    glDeleteBuffers(1, &handles);
    glDeleteBuffers(1, &out);
    glDeleteProgram(q);
    CHECK_GL();
}

// 64-bit atomics whose result a function returns (the parser keeps a returned
// value outside the block's instructions), and 64-bit atomics in each stage:
// a vertex shader with a geometry shader or with transform feedback (which
// both capture its outputs), a geometry shader and a tessellation evaluation
// shader.
GPU_TEST_VERSION(gpu_int64_atomics_stages, 46) {
    if (!advertised("GL_NV_shader_atomic_int64")) return;  // Metal 3 GPUs
    {
        GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_NV_shader_atomic_int64 : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { uint64_t head; uint64_t highest; uint slots[]; };
uint64_t allocate(uint64_t n) { return atomicAdd(head, n); }
uint64_t raise(uint64_t v) { return atomicMax(highest, v); }
void main() {
    uint at = uint(allocate(1ul));
    uint64_t before = raise(uint64_t(gl_GlobalInvocationID.x) + 1ul);
    atomicAdd(slots[at], before <= 256ul ? 1u : 100u);
})");
        std::vector<uint32_t> data(4 + 256, 0);
        GLuint b = storageBuffer(0, data);
        glUseProgram(p);
        glDispatchCompute(4, 1, 1);
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        const std::vector<uint32_t> got = readBuffer<uint32_t>(b, data.size());
        CHECK_EQ(got[0], 256u);
        CHECK_EQ(got[2], 256u);
        bool once = true;
        for (int k = 0; k < 256; ++k) once &= got[4 + k] == 1u;
        CHECK(once);
        glDeleteBuffers(1, &b);
        glDeleteProgram(p);
    }

    // Counts the invocations (an add whose result is unused) and exchanges a
    // value whose result is used (the lock table).
    const char* counting = R"(
layout(std430, binding = 0) buffer B { uint64_t count; uint64_t last; uint64_t seen; };
void count64(uint64_t v) {
    atomicAdd(count, 1ul);
    uint64_t was = atomicExchange(last, v);
    atomicOr(seen, was == 0ul ? 0ul : 1ul);
}
)";
    auto source = [&](const char* head, const char* body) {
        return std::string(head) + counting + body;
    };
    const char* int64Head = "#version 460 core\n#extension GL_ARB_gpu_shader_int64 : require\n"
                            "#extension GL_NV_shader_atomic_int64 : require\n";
    const std::string vsAtomic = source(int64Head, R"(layout(location = 0) in vec2 pos;
out vec4 color;
void main() { count64(uint64_t(gl_VertexID) + 1ul); color = vec4(0.0, 1.0, 0.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); })");
    const char* vsPlain = R"(#version 460 core
layout(location = 0) in vec2 pos;
out vec4 color;
void main() { color = vec4(0.0, 1.0, 0.0, 1.0); gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* gsPlain = R"(#version 460 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec4 color[];
out vec4 gcolor;
void main() {
    for (int i = 0; i < 3; ++i) { gcolor = color[i]; gl_Position = gl_in[i].gl_Position; EmitVertex(); }
})";
    const std::string gsAtomic = source(int64Head, R"(layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec4 color[];
out vec4 gcolor;
void main() {
    count64(uint64_t(gl_PrimitiveIDIn) + 1ul);
    for (int i = 0; i < 3; ++i) { gcolor = color[i]; gl_Position = gl_in[i].gl_Position; EmitVertex(); }
})");
    const char* fsVertex = "#version 460 core\nin vec4 color;\nout vec4 o;\nvoid main() { o = color; }\n";
    const char* fsGeometry = "#version 460 core\nin vec4 gcolor;\nout vec4 o;\nvoid main() { o = gcolor; }\n";
    auto run = [&](GLuint p, GLenum mode, GLsizei first, GLsizei count, uint64_t atLeast, const char* what) {
        std::vector<uint64_t> data(3, 0);
        GLuint b = storageBuffer(0, data);
        glUseProgram(p);
        GLuint vao = gpu::quad();
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(mode, first, count);
        if (mode == GL_PATCHES) glDrawArrays(mode, first + 1, count);
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        const std::vector<uint64_t> got = readBuffer<uint64_t>(b, 3);
        const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
        const uint8_t green[4] = {0, 255, 0, 255};
        if (got[0] < atLeast || got[1] == 0 || got[2] != 1 || !gpu::near(px.data(), green))
            std::fprintf(stderr, "  %s: count %llu last %llu seen %llu pixel %u %u %u\n", what,
                         static_cast<unsigned long long>(got[0]), static_cast<unsigned long long>(got[1]),
                         static_cast<unsigned long long>(got[2]), px[0], px[1], px[2]);
        CHECK(got[0] >= atLeast);
        CHECK(got[1] != 0);
        CHECK_EQ(got[2], 1ull);
        CHECK(gpu::near(px.data(), green));
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &b);
    };

    GLuint p = programOf({{GL_VERTEX_SHADER, vsAtomic.c_str()}, {GL_GEOMETRY_SHADER, gsPlain}, {GL_FRAGMENT_SHADER, fsGeometry}});
    run(p, GL_TRIANGLE_STRIP, 0, 4, 4, "vertex with a geometry shader");
    glDeleteProgram(p);

    p = programOf({{GL_VERTEX_SHADER, vsPlain}, {GL_GEOMETRY_SHADER, gsAtomic.c_str()}, {GL_FRAGMENT_SHADER, fsGeometry}});
    run(p, GL_TRIANGLE_STRIP, 0, 4, 2, "geometry");
    glDeleteProgram(p);

    const char* tcs = R"(#version 460 core
layout(vertices = 3) out;
in vec4 color[];
out vec4 tcolor[];
void main() {
    tcolor[gl_InvocationID] = color[gl_InvocationID];
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_TessLevelInner[0] = 1.0;
    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 1.0;
})";
    const std::string tesAtomic = source(int64Head, R"(layout(triangles) in;
in vec4 tcolor[];
out vec4 gcolor;
void main() {
    count64(uint64_t(gl_PrimitiveID) + 1ul);
    gcolor = tcolor[0];
    gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position +
                  gl_TessCoord.z * gl_in[2].gl_Position;
})");
    p = programOf({{GL_VERTEX_SHADER, vsPlain}, {GL_TESS_CONTROL_SHADER, tcs}, {GL_TESS_EVALUATION_SHADER, tesAtomic.c_str()},
                   {GL_FRAGMENT_SHADER, fsGeometry}});
    glPatchParameteri(GL_PATCH_VERTICES, 3);
    run(p, GL_PATCHES, 0, 3, 6, "tessellation evaluation");
    glDeleteProgram(p);

    // Transform feedback of the vertex shader's outputs.
    p = glCreateProgram();
    for (const auto& [kind, src] : {std::pair<GLenum, const char*>{GL_VERTEX_SHADER, vsAtomic.c_str()},
                                    std::pair<GLenum, const char*>{GL_FRAGMENT_SHADER, fsVertex}}) {
        GLuint s = glCreateShader(kind);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    const char* varyings[] = {"color"};
    glTransformFeedbackVaryings(p, 1, varyings, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  transform feedback link failed:\n%s\n", log);
    }
    CHECK(linked);
    if (linked) {
        GLuint xfb = 0;
        glGenBuffers(1, &xfb);
        glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, xfb);
        glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 6 * 16, nullptr, GL_DYNAMIC_READ);
        std::vector<uint64_t> data(3, 0);
        GLuint b = storageBuffer(0, data);
        glUseProgram(p);
        GLuint vao = gpu::quad();
        glBeginTransformFeedback(GL_TRIANGLES);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glEndTransformFeedback();
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        const std::vector<uint64_t> got = readBuffer<uint64_t>(b, 3);
        CHECK(got[0] >= 3);
        CHECK(got[1] != 0);
        CHECK_EQ(got[2], 1ull);
        float captured[12] = {};
        glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, xfb);
        glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(captured), captured);
        CHECK(captured[1] == 1.0f && captured[5] == 1.0f && captured[11] == 1.0f);
        glDeleteVertexArrays(1, &vao);
        glDeleteBuffers(1, &b);
        glDeleteBuffers(1, &xfb);
    }
    glDeleteProgram(p);
    CHECK_GL();
}

// A vertex shader's 64-bit add whose result is unused (two 32-bit atomics
// alone) and a fragment shader's add whose result is used (the lock table),
// on the same counter over many draws: the program's stages all take the
// locks and every update counts. (The race this prevents is rare on the GPU;
// the host test int64_atomics_program_wide_locks checks the stages agree.)
GPU_TEST_VERSION(gpu_int64_atomics_mixed_stages, 46) {
    if (!advertised("GL_NV_shader_atomic_int64")) return;  // Metal 3 GPUs
    const char* head = "#version 460 core\n#extension GL_ARB_gpu_shader_int64 : require\n"
                       "#extension GL_NV_shader_atomic_int64 : require\n"
                       "layout(std430, binding = 0) buffer B { uint64_t counter; uint64_t wrapped; };\n";
    const std::string vs = std::string(head) +
                           "layout(location = 0) in vec2 position;\n"
                           "void main() { atomicAdd(counter, 0x100000000ul); gl_Position = vec4(position, 0.0, 1.0); }\n";
    const std::string fs = std::string(head) +
                           "out vec4 o;\nvoid main() {\n"
                           "    uint64_t was = atomicAdd(counter, 1ul);\n"
                           "    if ((was & 0xfffffffful) == 0xfffffffful) atomicAdd(wrapped, 1ul);\n"
                           "    o = vec4(1.0);\n}\n";
    GLuint p = gpu::program(vs.c_str(), fs.c_str());
    std::vector<uint64_t> data(2, 0);
    GLuint b = storageBuffer(0, data);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    const uint64_t draws = 64;
    for (uint64_t d = 0; d < draws; ++d) glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint64_t> got = readBuffer<uint64_t>(b, 2);
    CHECK_EQ(got[0] & 0xffffffffull, draws * 64 * 64);
    CHECK((got[0] >> 32) >= draws * 4);
    CHECK_EQ(got[1], 0ull);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &b);
    glDeleteProgram(p);
    CHECK_GL();
}

// Deleting a texture makes its handles non-resident in the deleting context,
// and they name nothing afterwards (a new handle is another value, also where
// it reuses the heap entry). Image handles and bound-mode image uniforms of a
// bindless shader that need a shadow copy (one slice of a 3D texture) are
// read and written through it.
GPU_TEST_VERSION(gpu_bindless_lifetime_and_shadows, 46) {
    if (!advertised("GL_ARB_bindless_texture")) return;  // Metal 3 GPUs
    BindlessProcs gl;
    GLuint a = solidTexture(GL_TEXTURE_2D, 255, 0, 0, 255);
    const GLuint64 ha = gl.getTextureHandle(a);
    gl.makeResident(ha);
    CHECK(gl.isResident(ha) == GL_TRUE);
    CHECK_GL();
    glDeleteTextures(1, &a);
    CHECK(gl.isResident(ha) == GL_FALSE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    gl.makeResident(ha);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    gl.makeNonResident(ha);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    GLuint b = solidTexture(GL_TEXTURE_2D, 0, 255, 0, 255);
    const GLuint64 hb = gl.getTextureHandle(b);
    CHECK(hb != 0 && hb != ha);
    CHECK(gl.isResident(hb) == GL_FALSE);
    CHECK(gl.isResident(ha) == GL_FALSE);
    CHECK(glGetError() == GL_INVALID_OPERATION);
    CHECK_GL();
    glDeleteTextures(1, &b);

    // A 4x4x4 texture whose slice k is (k * 60, 0, 0, 255).
    GLuint volume = 0;
    glGenTextures(1, &volume);
    glBindTexture(GL_TEXTURE_3D, volume);
    glTexStorage3D(GL_TEXTURE_3D, 1, GL_RGBA8, 4, 4, 4);
    std::vector<uint8_t> texels(4 * 4 * 4 * 4);
    for (int z = 0; z < 4; ++z)
        for (int i = 0; i < 16; ++i) {
            uint8_t* t = &texels[(z * 16 + i) * 4];
            t[0] = static_cast<uint8_t>(z * 60), t[1] = 0, t[2] = 0, t[3] = 255;
        }
    glTexSubImage3D(GL_TEXTURE_3D, 0, 0, 0, 0, 4, 4, 4, GL_RGBA, GL_UNSIGNED_BYTE, texels.data());
    const GLuint64 slice2 = gl.getImageHandle(volume, 0, GL_FALSE, 2, GL_RGBA8);
    CHECK(slice2 != 0);
    gl.makeImageResident(slice2, GL_READ_WRITE);
    CHECK_GL();
    const GLuint p = computeProgram(R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(local_size_x = 1) in;
layout(bindless_image, rgba8) uniform image2D handled;
layout(rgba8, binding = 3) uniform image2D bound;
layout(std430, binding = 0) buffer Out { vec4 seen[2]; };
void main() {
    seen[0] = imageLoad(handled, ivec2(0, 0));
    seen[1] = imageLoad(bound, ivec2(0, 0));
    imageStore(handled, ivec2(1, 1), vec4(0.0, 1.0, 0.0, 1.0));
    imageStore(bound, ivec2(2, 2), vec4(0.0, 0.0, 1.0, 1.0));
})");
    glUseProgram(p);
    gl.uniformHandle(glGetUniformLocation(p, "handled"), slice2);
    glBindImageTexture(3, volume, 0, GL_FALSE, 1, GL_READ_WRITE, GL_RGBA8);
    std::vector<float> zero(8, 0.0f);
    GLuint out = storageBuffer(0, zero);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    CHECK_GL();
    const std::vector<float> seen = readBuffer<float>(out, 8);
    CHECK(nearColor(&seen[0], 120.0f / 255.0f, 0.0f, 0.0f, 1.0f));
    CHECK(nearColor(&seen[4], 60.0f / 255.0f, 0.0f, 0.0f, 1.0f));
    std::vector<uint8_t> after(texels.size());
    glBindTexture(GL_TEXTURE_3D, volume);
    glGetTexImage(GL_TEXTURE_3D, 0, GL_RGBA, GL_UNSIGNED_BYTE, after.data());
    auto texel = [&](int x, int y, int z) { return &after[((z * 4 + y) * 4 + x) * 4]; };
    const uint8_t green[4] = {0, 255, 0, 255}, blue[4] = {0, 0, 255, 255};
    CHECK(std::memcmp(texel(1, 1, 2), green, 4) == 0);
    CHECK(std::memcmp(texel(2, 2, 1), blue, 4) == 0);
    CHECK(texel(0, 0, 2)[0] == 120 && texel(1, 1, 1)[0] == 60 && texel(1, 1, 3)[0] == 180 && texel(2, 2, 0)[0] == 0);
    gl.makeImageNonResident(slice2);
    glDeleteBuffers(1, &out);
    glDeleteProgram(p);
    glDeleteTextures(1, &volume);
    CHECK_GL();
}

// The subgroup operations Metal has no function for: scans of min, max and
// the bitwise and logical operations, and clustered reductions of 1, 2, 8,
// 16 and 32 lanes, also over the active lanes of divergent code.
GPU_TEST_VERSION(gpu_khr_shader_subgroup_emulated, 46) {
    constexpr int kColumns = 17;
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_clustered : require
layout(local_size_x = 64) in;
layout(std430, binding = 0) buffer B { uint r[64][17]; };
void main() {
    uint i = gl_SubgroupInvocationID;
    uint l = gl_LocalInvocationIndex;
    uint v = (l * 2654435761u) ^ (l << 7);
    float f = float(v % 1000u) - 500.0;
    int s = int(v % 2000u) - 1000;
    bool b = (v & 4u) != 0u;
    r[l][0] = subgroupInclusiveMin(v);
    r[l][1] = subgroupExclusiveMax(v);
    r[l][2] = subgroupInclusiveAnd(v | 0xf0000000u);
    r[l][3] = subgroupExclusiveOr(v);
    r[l][4] = subgroupInclusiveXor(v);
    r[l][5] = floatBitsToUint(subgroupInclusiveMin(f));
    r[l][6] = floatBitsToUint(subgroupExclusiveMax(f));
    r[l][7] = uint(subgroupInclusiveMin(s));
    r[l][8] = uint(subgroupInclusiveAnd(b)) + 2u * uint(subgroupExclusiveOr(b)) + 4u * uint(subgroupInclusiveXor(b));
    r[l][9] = subgroupClusteredAdd(v & 0xffu, 8u);
    r[l][10] = subgroupClusteredMax(v, 2u);
    r[l][11] = uint(subgroupClusteredMin(s, 16u));
    r[l][12] = subgroupClusteredXor(v, 1u);
    r[l][13] = subgroupClusteredAdd(v & 0xffu, 32u);
    r[l][14] = i % 3u != 0u ? subgroupInclusiveMax(v) : 0xdeadbeefu;
    r[l][15] = i % 2u == 0u ? subgroupClusteredAdd(v & 0xffu, 8u) : 0xdeadbeefu;
    r[l][16] = subgroupExclusiveMin(uvec2(v, ~v)).y;
})");
    std::vector<uint32_t> data(64 * kColumns, 0);
    GLuint buffer = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint32_t> got = readBuffer<uint32_t>(buffer, data.size());
    auto value = [](uint32_t l) { return (l * 2654435761u) ^ (l << 7); };
    auto asFloat = [&](uint32_t l) { return static_cast<float>(value(l) % 1000u) - 500.0f; };
    auto asInt = [&](uint32_t l) { return static_cast<int32_t>(value(l) % 2000u) - 1000; };
    auto asBool = [&](uint32_t l) { return (value(l) & 4u) != 0; };
    auto bits = [](float x) { uint32_t u; std::memcpy(&u, &x, 4); return u; };
    int wrong = 0;
    for (uint32_t l = 0; l < 64; ++l) {
        const uint32_t i = l % 32, first = l - i;
        uint32_t want[kColumns] = {};
        uint32_t inMin = ~0u, exMax = 0, inAnd = ~0u, exOr = 0, inXor = 0;
        float inMinF = INFINITY, exMaxF = -INFINITY;
        int32_t inMinI = INT32_MAX;
        bool inAndB = true, exOrB = false, inXorB = false;
        uint32_t divMax = 0, exMinY = ~0u;
        for (uint32_t k = first; k <= l; ++k) {
            const bool before = k < l;
            inMin = std::min(inMin, value(k));
            inAnd &= value(k) | 0xf0000000u;
            inXor ^= value(k);
            inMinF = std::min(inMinF, asFloat(k));
            inMinI = std::min(inMinI, asInt(k));
            inAndB = inAndB && asBool(k);
            inXorB = inXorB != asBool(k);
            if (before) {
                exMax = std::max(exMax, value(k));
                exOr |= value(k);
                exMaxF = std::max(exMaxF, asFloat(k));
                exOrB = exOrB || asBool(k);
                exMinY = std::min(exMinY, ~value(k));
            }
            if ((k - first) % 3 != 0) divMax = std::max(divMax, value(k));
        }
        auto cluster = [&](uint32_t size, auto&& op, auto start, auto&& of, bool evenOnly) {
            auto acc = start;
            const uint32_t base = first + (i & ~(size - 1));
            for (uint32_t k = base; k < base + size; ++k)
                if (!evenOnly || (k - first) % 2 == 0) acc = op(acc, of(k));
            return acc;
        };
        const auto add = [](uint32_t a, uint32_t b) { return a + b; };
        const auto low = [&](uint32_t k) { return value(k) & 0xffu; };
        want[0] = inMin;
        want[1] = exMax;
        want[2] = inAnd;
        want[3] = exOr;
        want[4] = inXor;
        want[5] = bits(inMinF);
        want[6] = bits(exMaxF);
        want[7] = static_cast<uint32_t>(inMinI);
        want[8] = uint32_t{inAndB} + 2u * uint32_t{exOrB} + 4u * uint32_t{inXorB};
        want[9] = cluster(8, add, 0u, low, false);
        want[10] = cluster(2, [](uint32_t a, uint32_t b) { return std::max(a, b); }, 0u, value, false);
        want[11] = static_cast<uint32_t>(cluster(16, [](int32_t a, int32_t b) { return std::min(a, b); }, INT32_MAX, asInt, false));
        want[12] = value(l);
        want[13] = cluster(32, add, 0u, low, false);
        want[14] = i % 3 != 0 ? divMax : 0xdeadbeefu;
        want[15] = i % 2 == 0 ? cluster(8, add, 0u, low, true) : 0xdeadbeefu;
        want[16] = exMinY;
        for (int c = 0; c < kColumns; ++c)
            if (got[l * kColumns + c] != want[c] && wrong++ < 12)
                std::fprintf(stderr, "  lane %u column %d: %08x, want %08x\n", l, c, got[l * kColumns + c], want[c]);
    }
    CHECK_EQ(wrong, 0);
    glDeleteBuffers(1, &buffer);
    glDeleteProgram(p);
    CHECK_GL();
}

// GL_ARB_bindless_texture in one stage of a program: the sampler uniform
// both stages declare (bindless_sampler in one) takes a unit and a handle,
// and both stages read it.
GPU_TEST_VERSION(gpu_bindless_one_stage, 46) {
    if (!advertised("GL_ARB_bindless_texture")) return;  // Metal 3 GPUs
    BindlessProcs gl;
    const GLuint green = solidTexture(GL_TEXTURE_2D, 0, 255, 0, 255), red = solidTexture(GL_TEXTURE_2D, 255, 0, 0, 255);
    const GLuint64 handle = gl.getTextureHandle(green);
    gl.makeResident(handle);
    // A (mutable) texture with handles keeps its images' sizes and formats.
    GLuint mutableTexture = 0;
    glGenTextures(1, &mutableTexture);
    glBindTexture(GL_TEXTURE_2D, mutableTexture);
    const uint8_t texel[4] = {0, 0, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    const GLuint64 mutableHandle = gl.getTextureHandle(mutableTexture);
    CHECK(mutableHandle != 0);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 2, 2);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    CHECK_GL();
    glBindTexture(GL_TEXTURE_2D, 0);
    glDeleteTextures(1, &mutableTexture);
    const GLuint p = programOf({{GL_VERTEX_SHADER, R"(#version 460 core
#extension GL_ARB_bindless_texture : require
layout(location = 0) in vec2 position;
layout(bindless_sampler) uniform sampler2D t;
out vec4 c;
void main() {
    c = textureLod(t, vec2(0.5), 0.0) * 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
})"},
                                {GL_FRAGMENT_SHADER, R"(#version 460 core
uniform sampler2D t;
in vec4 c;
out vec4 color;
void main() { color = c + texture(t, vec2(0.5)) * 0.5; })"}});
    CHECK(p != 0);
    glUseProgram(p);
    const GLint t = glGetUniformLocation(p, "t");
    glUniform1i(t, 1);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, red);
    glActiveTexture(GL_TEXTURE0);
    CHECK_GL();
    GLuint vao = gpu::quad();
    auto drawn = [&] {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        return gpu::readRGBA8(32, 32, 1, 1);
    };
    std::vector<uint8_t> px = drawn();
    const uint8_t fromUnit[4] = {255, 0, 0, 255}, fromHandle[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), fromUnit));
    gl.uniformHandle(t, handle);
    px = drawn();
    CHECK(gpu::near(px.data(), fromHandle));
    CHECK_GL();
    gl.makeNonResident(handle);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    const GLuint textures[] = {green, red};
    glDeleteTextures(2, textures);
    CHECK_GL();
}

// An r32f image the fragment stage's float atomics use (an R32Uint view)
// read in the vertex stage too, which then reads it as r32ui.
GPU_TEST_VERSION(gpu_float_atomics_image_stages, 46) {
    if (!advertised("GL_NV_shader_atomic_float")) return;
    GLint vertexImages = 0;
    glGetIntegerv(GL_MAX_VERTEX_IMAGE_UNIFORMS, &vertexImages);
    if (vertexImages < 1) return;
    const GLuint p = programOf({{GL_VERTEX_SHADER, R"(#version 460 core
layout(location = 0) in vec2 position;
layout(r32f, binding = 0) uniform image2D img;
out float v;
void main() {
    v = imageLoad(img, ivec2(0, 0)).r;
    gl_Position = vec4(position, 0.0, 1.0);
})"},
                                {GL_FRAGMENT_SHADER, R"(#version 460 core
#extension GL_NV_shader_atomic_float : require
layout(r32f, binding = 0) uniform image2D img;
in float v;
out vec4 color;
void main() {
    imageAtomicAdd(img, ivec2(1, 0), 1.0);
    color = vec4(v / 4.0, 0.0, 0.0, 1.0);
})"}});
    CHECK(p != 0);
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32F, 2, 1);
    const float initial[2] = {3.0f, 0.0f};
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 2, 1, GL_RED, GL_FLOAT, initial);
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32F);
    glUseProgram(p);
    GLint viewport[4] = {};
    glGetIntegerv(GL_VIEWPORT, viewport);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
    const std::vector<uint8_t> px = gpu::readRGBA8(viewport[2] / 2, viewport[3] / 2, 1, 1);
    const uint8_t want[4] = {191, 0, 0, 255};
    CHECK(gpu::near(px.data(), want));
    float texels[2] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED, GL_FLOAT, texels);
    CHECK_EQ(texels[0], 3.0f);
    CHECK_EQ(texels[1], static_cast<float>(viewport[2] * viewport[3]));
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &tex);
    glDeleteProgram(p);
    CHECK_GL();
}

// Exclusive scans' first lanes: the identity of the operation for the type
// (64-bit integers included).
GPU_TEST_VERSION(gpu_khr_shader_subgroup_scan_identities, 46) {
    GLuint p = computeProgram(R"(#version 460 core
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_ARB_gpu_shader_int64 : require
#extension GL_EXT_shader_subgroup_extended_types_int64 : require
layout(local_size_x = 32) in;
layout(std430, binding = 0) buffer B { uint64_t r[32][4]; };
void main() {
    uint l = gl_LocalInvocationIndex;
    r[l][0] = subgroupExclusiveMin(uint64_t(l) + 5ul);
    r[l][1] = uint64_t(subgroupExclusiveMin(int64_t(l) - 7l));
    r[l][2] = uint64_t(subgroupExclusiveMax(int64_t(l) - 7l));
    r[l][3] = subgroupExclusiveAnd(uint64_t(l) | 0xff00000000000000ul);
})");
    if (!p) return;
    std::vector<uint64_t> data(32 * 4, 0);
    GLuint buffer = storageBuffer(0, data);
    glUseProgram(p);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const std::vector<uint64_t> got = readBuffer<uint64_t>(buffer, data.size());
    CHECK_EQ(got[0], ~uint64_t{0});
    CHECK_EQ(got[1], static_cast<uint64_t>(INT64_MAX));
    CHECK_EQ(got[2], static_cast<uint64_t>(INT64_MIN));
    CHECK_EQ(got[3], ~uint64_t{0});
    for (uint32_t l = 1; l < 32; ++l) {
        CHECK_EQ(got[l * 4 + 0], uint64_t{5});
        CHECK_EQ(got[l * 4 + 1], static_cast<uint64_t>(int64_t{-7}));
        CHECK_EQ(got[l * 4 + 2], static_cast<uint64_t>(static_cast<int64_t>(l) - 8));
        uint64_t all = ~uint64_t{0};
        for (uint32_t k = 0; k < l; ++k) all &= uint64_t{k} | 0xff00000000000000ull;
        CHECK_EQ(got[l * 4 + 3], all);
    }
    glDeleteBuffers(1, &buffer);
    glDeleteProgram(p);
    CHECK_GL();
}
