// Batched glMultiDrawArrays / glMultiDrawElements* and GPU triangle index rotation
// for GL_LAST_VERTEX_CONVENTION with flat inputs (static and persistently mapped EBOs).
#include <cstdint>
#include <vector>

#include "gpu.h"

namespace {

GLuint flatColorProgram() {
    GLuint p = gpu::program(
        "#version 330 core\n"
        "layout(location = 0) in vec2 pos;\n"
        "layout(location = 1) in vec4 color;\n"
        "flat out vec4 vColor;\n"
        "void main() { vColor = color; gl_Position = vec4(pos, 0.0, 1.0); }\n",
        "#version 330 core\n"
        "flat in vec4 vColor;\n"
        "out vec4 frag;\n"
        "void main() { frag = vColor; }\n");
    return p;
}

struct ColoredVertex {
    float x, y;
    float r, g, b, a;
};

// Two CCW triangles: left half of viewport (baseVertex 0) and right half (baseVertex 3).
// Vertex 0 = Red, Vertex 1 = Green, Vertex 2 = Blue in both groups.
const ColoredVertex kTwoTriangles[6] = {
    // Left half CCW: v0=(-1,-1) Red, v1=(0,-1) Green, v2=(-0.5, 1) Blue
    {-1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
    { 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
    {-0.5f,  1.0f, 0.0f, 0.0f, 1.0f, 1.0f},
    // Right half CCW: v0=(0,-1) Red, v1=(1,-1) Green, v2=(0.5, 1) Blue
    { 0.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
    { 1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
    { 0.5f,  1.0f, 0.0f, 0.0f, 1.0f, 1.0f},
};

}  // namespace

GPU_TEST(gpu_multidraw_elements_flat_provoking) {
    GLuint p = flatColorProgram();
    glUseProgram(p);
    glEnable(GL_CULL_FACE);

    GLuint vao = 0, vbo = 0, ebo32 = 0, ebo16 = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ebo32);
    glGenBuffers(1, &ebo16);

    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kTwoTriangles), kTwoTriangles, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(2 * sizeof(float)));
    glEnableVertexAttribArray(1);

    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};
    const GLsizei counts[2] = {3, 3};
    const GLint bases[2] = {0, 3};

    // 1. Static U32 EBO: LAST_VERTEX_CONVENTION -> Blue, FIRST_VERTEX_CONVENTION -> Red, zero CPU index rewrites.
    const uint32_t idx32[6] = {0, 1, 2, 0, 1, 2};
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo32);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx32), idx32, GL_STATIC_DRAW);
    const void* off32[2] = {reinterpret_cast<void*>(0), reinterpret_cast<void*>(3 * sizeof(uint32_t))};

    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, off32, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), blue));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), blue));

    glProvokingVertex(GL_FIRST_VERTEX_CONVENTION);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, off32, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), red));

    // 2. glBufferSubData invalidation: rotate [0,1,2] -> [2,0,1] (CCW, last vertex = 1 = Green).
    glProvokingVertex(GL_LAST_VERTEX_CONVENTION);
    const uint32_t idx32Green[6] = {2, 0, 1, 1, 2, 0};  // left: last=1 (Green), right: last=0 (Red)
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(idx32Green), idx32Green);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, off32, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), green));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), red));

    // 3. Non-zero triangle phase offset (starts at index 1 instead of multiple of 3): stays on GPU-rotated path.
    const uint32_t idx32Unaligned[5] = {0, 2, 0, 1, 0};  // slice at index 1 is [2, 0, 1] -> Green
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx32Unaligned), idx32Unaligned, GL_STATIC_DRAW);
    const GLsizei singleCount[1] = {3};
    const void* unalignedOff[1] = {reinterpret_cast<void*>(1 * sizeof(uint32_t))};
    const GLint singleBase[1] = {0};
    glClear(GL_COLOR_BUFFER_BIT);
    glMultiDrawElementsBaseVertex(GL_TRIANGLES, singleCount, GL_UNSIGNED_INT, unalignedOff, 1, singleBase);
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), green));

    // 4. Static U16 EBO with odd total triangle count (3 triangles = 9 uint16s).
    const uint16_t idx16[9] = {0, 1, 2, 2, 0, 1, 1, 2, 0};
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo16);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx16), idx16, GL_STATIC_DRAW);
    const void* off16[2] = {reinterpret_cast<void*>(0), reinterpret_cast<void*>(3 * sizeof(uint16_t))};
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_SHORT, off16, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), blue));   // [0,1,2] -> 2 = Blue
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), green));  // [2,0,1] -> 1 = Green

    // 5. U16 EBO containing 0xFFFF somewhere (unused by draw): falls back safely without errors.
    const uint16_t idx16WithMax[6] = {1, 2, 0, 0xffff, 0, 0};
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx16WithMax), idx16WithMax, GL_STATIC_DRAW);
    const void* offZero[1] = {reinterpret_cast<void*>(0)};
    glClear(GL_COLOR_BUFFER_BIT);
    glMultiDrawElementsBaseVertex(GL_TRIANGLES, singleCount, GL_UNSIGNED_SHORT, offZero, 1, singleBase);
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));

    glDisable(GL_CULL_FACE);
    glDeleteBuffers(1, &ebo16);
    glDeleteBuffers(1, &ebo32);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

GPU_TEST_VERSION(gpu_multidraw_elements_persistent_ebo_flat, 44) {
    GLuint p = flatColorProgram();
    glUseProgram(p);
    glEnable(GL_CULL_FACE);

    GLuint vao = 0, vbo = 0, ebo = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ebo);

    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kTwoTriangles), kTwoTriangles, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(2 * sizeof(float)));
    glEnableVertexAttribArray(1);

    // Allocate 2 chunks worth of U32 triangles (2 * 4096 * 3 indices) persistently mapped.
    constexpr size_t kChunkIndices = 4096 * 3;
    constexpr size_t kTotalIndices = kChunkIndices * 2;
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferStorage(GL_ELEMENT_ARRAY_BUFFER, kTotalIndices * sizeof(uint32_t), nullptr, flags);
    auto* mapped = static_cast<uint32_t*>(glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, kTotalIndices * sizeof(uint32_t), flags));
    CHECK(mapped != nullptr);
    if (!mapped) return;
    std::memset(mapped, 0, kTotalIndices * sizeof(uint32_t));

    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};

    // Frame 1: write [0, 1, 2] at chunk 0 -> Blue (last vertex = 2).
    mapped[0] = 0; mapped[1] = 1; mapped[2] = 2;
    mapped[3] = 0; mapped[4] = 1; mapped[5] = 2;
    const GLsizei counts[2] = {3, 3};
    const void* offsets[2] = {reinterpret_cast<void*>(0), reinterpret_cast<void*>(3 * sizeof(uint32_t))};
    const GLint bases[2] = {0, 3};

    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, offsets, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), blue));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), blue));

    // Frame 2: direct pointer rewrite after readback sync (no glBufferSubData / glFlushMappedBufferRange).
    // [1, 2, 0] -> CCW, last vertex = 0 = Red.
    mapped[0] = 1; mapped[1] = 2; mapped[2] = 0;
    mapped[3] = 1; mapped[4] = 2; mapped[5] = 0;
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, offsets, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), red));

    // Frame 3: unsynchronized ring-buffer write to disjoint chunk 1 between two draws in the same frame.
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        const GLsizei oneCount[1] = {3};
        const void* off0[1] = {reinterpret_cast<void*>(0)};
        const GLint base0[1] = {0};
        // First draw uses chunk 0 (left half -> Red).
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, oneCount, GL_UNSIGNED_INT, off0, 1, base0);
        // Without any glFinish/fence, write disjoint chunk 1 ([2, 0, 1] -> Green) and draw right half.
        mapped[kChunkIndices + 0] = 2;
        mapped[kChunkIndices + 1] = 0;
        mapped[kChunkIndices + 2] = 1;
        const void* off1[1] = {reinterpret_cast<void*>(kChunkIndices * sizeof(uint32_t))};
        const GLint base1[1] = {3};
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, oneCount, GL_UNSIGNED_INT, off1, 1, base1);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), green));

    // Frame 4: sub-chunk unsynchronized ring-buffer write inside the SAME chunk 0 (indices [0..2] then [6..8]).
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        const GLsizei oneCount[1] = {3};
        const void* off0[1] = {reinterpret_cast<void*>(0)};
        const GLint base0[1] = {0};
        // Draw 1 reads indices [0..2] ([1,2,0] -> Red) in chunk 0.
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, oneCount, GL_UNSIGNED_INT, off0, 1, base0);
        // Without any sync, write unread indices [6..8] ([0,1,2] -> Blue) in the SAME chunk 0 and draw right half.
        mapped[6] = 0;
        mapped[7] = 1;
        mapped[8] = 2;
        const void* off6[1] = {reinterpret_cast<void*>(6 * sizeof(uint32_t))};
        const GLint base1[1] = {3};
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, oneCount, GL_UNSIGNED_INT, off6, 1, base1);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), blue));

    glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
    glDisable(GL_CULL_FACE);
    glDeleteBuffers(1, &ebo);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

GPU_TEST_VERSION(gpu_multidraw_arrays_batched, 46) {
    // 1. Batched glMultiDrawArrays without gl_DrawID (non-flat, direct path).
    GLuint p = gpu::program(
        "#version 330 core\n"
        "layout(location = 0) in vec2 pos;\n"
        "layout(location = 1) in vec4 color;\n"
        "out vec4 vColor;\n"
        "void main() { vColor = color; gl_Position = vec4(pos, 0.0, 1.0); }\n",
        "#version 330 core\n"
        "in vec4 vColor;\n"
        "out vec4 frag;\n"
        "void main() { frag = vColor; }\n");

    const ColoredVertex verts[6] = {
        {-1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        { 0.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        {-0.5f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        { 0.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
        { 1.0f, -1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
        { 0.5f,  1.0f, 0.0f, 1.0f, 0.0f, 1.0f},
    };
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(2 * sizeof(float)));
    glEnableVertexAttribArray(1);

    const GLint firsts[2] = {0, 3};
    const GLsizei counts[2] = {3, 3};
    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};

    glUseProgram(p);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawArrays(GL_TRIANGLES, firsts, counts, 2);
        CHECK_EQ(counters["draws"], 2ull);
        CHECK_EQ(counters["passes"], 1ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), green));

    // 2. Shader reading gl_DrawID must fall back so each sub-draw sees its own gl_DrawID.
    GLuint pDrawId = gpu::program(
        "#version 460 core\n"
        "layout(location = 0) in vec2 pos;\n"
        "flat out int did;\n"
        "void main() { did = gl_DrawID; gl_Position = vec4(pos, 0.0, 1.0); }\n",
        "#version 460 core\n"
        "flat in int did;\n"
        "out vec4 frag;\n"
        "void main() { frag = did == 0 ? vec4(1, 0, 0, 1) : vec4(0, 1, 0, 1); }\n");
    glUseProgram(pDrawId);
    glClear(GL_COLOR_BUFFER_BIT);
    glMultiDrawArrays(GL_TRIANGLES, firsts, counts, 2);
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), green));

    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(pDrawId);
    glDeleteProgram(p);
    CHECK_GL();
}

// Narrow integer vertex attributes whose signedness differs from the shader's
// ivec*/uvec* input (e.g. GL_UNSIGNED_SHORT read as ivec*, as Embeddium/Oculus
// chunk shaders do) must fetch natively via stage_in sign-flip variants without
// CPU vertex conversion, keeping glMultiDrawElementsBaseVertex on its fast path.
GPU_TEST(gpu_narrow_int_vertex_sign_flip_multidraw) {
    GLuint p = gpu::program(
        "#version 330 core\n"
        "layout(location = 0) in vec2 pos;\n"
        "layout(location = 1) in ivec4 u16AsSigned;\n"
        "layout(location = 2) in uvec4 s16AsUnsigned;\n"
        "layout(location = 3) in ivec4 u8AsSigned;\n"
        "layout(location = 4) in uvec4 s8AsUnsigned;\n"
        "flat out vec4 vColor;\n"
        "void main() {\n"
        "    bool u16Ok = (u16AsSigned == ivec4(65535, 40000, 0, 1));\n"
        "    bool s16Ok = (s16AsUnsigned == uvec4(0xffffffffu, 0xfffffffeu, 0u, 1u));\n"
        "    bool u8Ok  = (u8AsSigned == ivec4(255, 200, 128, 1));\n"
        "    bool s8Ok  = (s8AsUnsigned == uvec4(0xffffffffu, 0xffffff80u, 127u, 0u));\n"
        "    bool allOk = u16Ok && s16Ok && u8Ok && s8Ok;\n"
        "    vColor = allOk ? (pos.x < 0.0 ? vec4(0, 1, 0, 1) : vec4(0, 0, 1, 1)) : vec4(1, 0, 0, 1);\n"
        "    gl_Position = vec4(pos, 0.0, 1.0);\n"
        "}\n",
        "#version 330 core\n"
        "flat in vec4 vColor;\n"
        "out vec4 frag;\n"
        "void main() { frag = vColor; }\n");

    struct NarrowIntVertex {
        float x, y;
        uint16_t u16[2];
        int16_t s16[2];
        uint8_t u8[4];
        int8_t s8[4];
    };
    static_assert(sizeof(NarrowIntVertex) == 24);
    const NarrowIntVertex verts[6] = {
        {-1.0f, -1.0f, {65535, 40000}, {-1, -2}, {255, 200, 128, 1}, {-1, -128, 127, 0}},
        { 0.0f, -1.0f, {65535, 40000}, {-1, -2}, {255, 200, 128, 1}, {-1, -128, 127, 0}},
        {-0.5f,  1.0f, {65535, 40000}, {-1, -2}, {255, 200, 128, 1}, {-1, -128, 127, 0}},
        { 0.0f, -1.0f, {65535, 40000}, {-1, -2}, {255, 200, 128, 1}, {-1, -128, 127, 0}},
        { 1.0f, -1.0f, {65535, 40000}, {-1, -2}, {255, 200, 128, 1}, {-1, -128, 127, 0}},
        { 0.5f,  1.0f, {65535, 40000}, {-1, -2}, {255, 200, 128, 1}, {-1, -128, 127, 0}},
    };
    const uint32_t indices[6] = {0, 1, 2, 0, 1, 2};

    GLuint vao = 0, vbo = 0, ebo = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ebo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(verts), verts, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);

    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(NarrowIntVertex), reinterpret_cast<void*>(offsetof(NarrowIntVertex, x)));
    glEnableVertexAttribArray(0);
    glVertexAttribIPointer(1, 2, GL_UNSIGNED_SHORT, sizeof(NarrowIntVertex), reinterpret_cast<void*>(offsetof(NarrowIntVertex, u16)));
    glEnableVertexAttribArray(1);
    glVertexAttribIPointer(2, 2, GL_SHORT, sizeof(NarrowIntVertex), reinterpret_cast<void*>(offsetof(NarrowIntVertex, s16)));
    glEnableVertexAttribArray(2);
    glVertexAttribIPointer(3, 4, GL_UNSIGNED_BYTE, sizeof(NarrowIntVertex), reinterpret_cast<void*>(offsetof(NarrowIntVertex, u8)));
    glEnableVertexAttribArray(3);
    glVertexAttribIPointer(4, 4, GL_BYTE, sizeof(NarrowIntVertex), reinterpret_cast<void*>(offsetof(NarrowIntVertex, s8)));
    glEnableVertexAttribArray(4);

    const GLsizei counts[2] = {3, 3};
    const void* offsets[2] = {reinterpret_cast<void*>(0), reinterpret_cast<void*>(3 * sizeof(uint32_t))};
    const GLint bases[2] = {0, 3};
    const uint8_t green[4] = {0, 255, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};

    glUseProgram(p);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, offsets, 2, bases);
        CHECK_EQ(counters["convertedVertices"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
        CHECK_EQ(counters["passes"], 1ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), green));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), blue));

    glDeleteBuffers(1, &ebo);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Sub-allocated index arenas (e.g. power-of-2 aligned slices) place triangle
// draws at offsets whose index modulo 3 is 1 or 2 as well as 0. All three
// phases should stay on the GPU-rotated batched path with exact provoking colors.
GPU_TEST_VERSION(gpu_multidraw_elements_flat_mixed_phases, 44) {
    GLuint p = flatColorProgram();
    glUseProgram(p);
    glEnable(GL_CULL_FACE);
    glProvokingVertex(GL_LAST_VERTEX_CONVENTION);

    GLuint vao = 0, vbo = 0, ebo32 = 0, ebo16 = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glGenBuffers(1, &ebo32);
    glGenBuffers(1, &ebo16);

    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(kTwoTriangles), kTwoTriangles, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, sizeof(ColoredVertex), reinterpret_cast<void*>(2 * sizeof(float)));
    glEnableVertexAttribArray(1);

    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};
    const GLsizei counts[2] = {3, 3};
    const GLint bases[2] = {0, 3};

    // U32: index 1 (phase 1) = [2,0,1] -> Green; index 5 (phase 2) = [1,2,0] -> Red.
    const uint32_t idx32[9] = {0, 2, 0, 1, 0, 1, 2, 0, 0};
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo32);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx32), idx32, GL_STATIC_DRAW);
    const void* off32[2] = {reinterpret_cast<void*>(1 * sizeof(uint32_t)), reinterpret_cast<void*>(5 * sizeof(uint32_t))};
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, off32, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), green));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), red));

    // Update both phases via glBufferSubData: phase 1 -> [0,1,2] Blue, phase 2 -> [2,0,1] Green.
    const uint32_t idx32Updated[9] = {0, 0, 1, 2, 0, 2, 0, 1, 0};
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, sizeof(idx32Updated), idx32Updated);
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, off32, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), blue));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), green));

    // U16: index 1 (phase 1, 2-byte offset) = [1,2,0] -> Red; index 5 (phase 2, 10-byte offset) = [0,1,2] -> Blue.
    const uint16_t idx16[9] = {0, 1, 2, 0, 0, 0, 1, 2, 0};
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo16);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(idx16), idx16, GL_STATIC_DRAW);
    const void* off16[2] = {reinterpret_cast<void*>(1 * sizeof(uint16_t)), reinterpret_cast<void*>(5 * sizeof(uint16_t))};
    glClear(GL_COLOR_BUFFER_BIT);
    {
        gpu::Counters counters;
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_SHORT, off16, 2, bases);
        CHECK_EQ(counters["cpuIndexDraws"], 0ull);
        CHECK_EQ(counters["draws"], 2ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), blue));

    // Persistently mapped EBO with mixed phases (1 and 2) to exercise phase-offset chunk hashing.
    GLuint pEbo = 0;
    glGenBuffers(1, &pEbo);
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, pEbo);
    glBufferStorage(GL_ELEMENT_ARRAY_BUFFER, 9 * sizeof(uint32_t), nullptr, flags);
    auto* mapped = static_cast<uint32_t*>(glMapBufferRange(GL_ELEMENT_ARRAY_BUFFER, 0, 9 * sizeof(uint32_t), flags));
    CHECK(mapped != nullptr);
    if (mapped) {
        const uint32_t init[9] = {0, 2, 0, 1, 0, 0, 1, 2, 0};  // phase 1 -> Green, phase 2 -> Blue
        std::memcpy(mapped, init, sizeof(init));
        glClear(GL_COLOR_BUFFER_BIT);
        {
            gpu::Counters counters;
            glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_INT, off32, 2, bases);
            CHECK_EQ(counters["cpuIndexDraws"], 0ull);
            CHECK_EQ(counters["draws"], 2ull);
        }
        CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), green));
        CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), blue));
        glUnmapBuffer(GL_ELEMENT_ARRAY_BUFFER);
    }
    glDeleteBuffers(1, &pEbo);

    glDisable(GL_CULL_FACE);
    glDeleteBuffers(1, &ebo16);
    glDeleteBuffers(1, &ebo32);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}
