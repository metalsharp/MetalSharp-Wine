// GL_ARB_buffer_storage.
#include "gpu.h"

GPU_TEST(gpu_buffer_storage_persistent) {
    GLuint p = gpu::program("#version 330 core\nin vec2 position; in vec4 color; flat out vec4 c;\n"
                            "void main() { c = color; gl_Position = vec4(position, 0.0, 1.0); }",
                            "#version 330 core\nflat in vec4 c; out vec4 o; void main() { o = c; }");
    glBindAttribLocation(p, 1, "color");
    glLinkProgram(p);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glBufferStorage(GL_ARRAY_BUFFER, 4 * 4 * sizeof(float), nullptr, flags);
    CHECK_GL();
    auto* colors = static_cast<float*>(glMapBufferRange(GL_ARRAY_BUFFER, 0, 16 * sizeof(float), flags));
    CHECK(colors != nullptr);
    if (!colors) return;
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(1);
    for (int i = 0; i < 4; ++i) { colors[i * 4] = 1; colors[i * 4 + 1] = 0; colors[i * 4 + 2] = 0; colors[i * 4 + 3] = 1; }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);  // allowed while persistently mapped
    CHECK_GL();
    const uint8_t red[4] = {255, 0, 0, 255}, blue[4] = {0, 0, 255, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), red));
    for (int i = 0; i < 4; ++i) { colors[i * 4] = 0; colors[i * 4 + 2] = 1; }  // ReadPixels waited: safe to write
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), blue));
    // Immutable storage: no BufferData, no BufferSubData without DYNAMIC_STORAGE_BIT.
    glBufferData(GL_ARRAY_BUFFER, 16, nullptr, GL_STATIC_DRAW);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    const float one = 1.0f;
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(one), &one);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    CHECK(glUnmapBuffer(GL_ARRAY_BUFFER) == GL_TRUE);
    // Persistent maps need storage created with MAP_PERSISTENT_BIT.
    GLuint plain = 0;
    glGenBuffers(1, &plain);
    glBindBuffer(GL_ARRAY_BUFFER, plain);
    glBufferStorage(GL_ARRAY_BUFFER, 64, nullptr, GL_MAP_WRITE_BIT);
    CHECK(glMapBufferRange(GL_ARRAY_BUFFER, 0, 64, GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT) == nullptr);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glDeleteBuffers(1, &plain);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Vertices and indices copied from a mapped staging buffer into new buffers
// each frame, then drawn (Minecraft's uploads): the CPU reads of the copies
// (index range, an unsigned 16-bit attribute read as ivec2, converted on the
// CPU) see each copy's data, the second one into buffers already drawn too.
GPU_TEST(gpu_buffer_copy_from_staging_then_draw) {
    GLuint p = gpu::program("#version 330 core\nin vec2 position; in ivec2 shift; flat out ivec2 s;\n"
                            "void main() { s = shift; gl_Position = vec4(position, 0.0, 1.0); }",
                            "#version 330 core\nflat in ivec2 s; out vec4 o;\n"
                            "void main() { o = vec4(s.x == 40000 ? 1.0 : 0.0, s.y == 40000 ? 1.0 : 0.0, 0.0, 1.0); }");
    glBindAttribLocation(p, 1, "shift");
    glLinkProgram(p);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    GLuint buffers[3] = {};
    glGenBuffers(3, buffers);
    const GLuint staging = buffers[0], vertices = buffers[1], indices = buffers[2];
    const GLbitfield flags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
    glBindBuffer(GL_COPY_READ_BUFFER, staging);
    glBufferStorage(GL_COPY_READ_BUFFER, 24, nullptr, flags);
    auto* mapped = static_cast<uint16_t*>(glMapBufferRange(GL_COPY_READ_BUFFER, 0, 24, flags));
    CHECK(mapped != nullptr);
    if (!mapped) return;
    glBindBuffer(GL_ARRAY_BUFFER, vertices);
    glBufferStorage(GL_ARRAY_BUFFER, 16, nullptr, GL_DYNAMIC_STORAGE_BIT);
    glVertexAttribIPointer(1, 2, GL_UNSIGNED_SHORT, 0, nullptr);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferStorage(GL_ELEMENT_ARRAY_BUFFER, 8, nullptr, GL_DYNAMIC_STORAGE_BIT);
    const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    for (int frame = 0; frame < 2; ++frame) {
        // Read back since the last copy: the staging buffer is free to write.
        for (int v = 0; v < 4; ++v) {
            mapped[v * 2] = frame == 0 ? 40000 : 0;
            mapped[v * 2 + 1] = frame == 0 ? 0 : 40000;
            mapped[8 + v] = static_cast<uint16_t>(v);
        }
        glBindBuffer(GL_COPY_WRITE_BUFFER, vertices);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, 16);
        glBindBuffer(GL_COPY_WRITE_BUFFER, indices);
        glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 16, 0, 8);
        glClearColor(0, 0, 1, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawElements(GL_TRIANGLE_STRIP, 4, GL_UNSIGNED_SHORT, nullptr);
        CHECK_GL();
        CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), frame == 0 ? red : green));
    }
    glBindBuffer(GL_COPY_READ_BUFFER, staging);
    glUnmapBuffer(GL_COPY_READ_BUFFER);
    glDeleteBuffers(3, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Many glBufferSubData copy-on-write renames and glBufferData resizes on a
// streaming vertex buffer within one frame (past the old 4-entry pool): every
// draw must see its own uploaded data and partial updates must preserve the
// untouched bytes.
GPU_TEST(gpu_buffer_subdata_streaming_pool) {
    GLuint p = gpu::program(
        "#version 330 core\nlayout(location = 0) in vec2 pos; layout(location = 1) in vec4 color;\n"
        "out vec4 vColor; void main() { vColor = color; gl_Position = vec4(pos, 0.0, 1.0); }\n",
        "#version 330 core\nin vec4 vColor; out vec4 o; void main() { o = vColor; }\n");
    glUseProgram(p);

    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &vbo);
    glBindVertexArray(vao);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    // 4 vertices x (vec2 pos + vec4 color) = 96 bytes, padded inside a 16 KiB buffer.
    constexpr size_t kVertBytes = 6 * sizeof(float);
    constexpr size_t kBufBytes = 16 * 1024;
    std::vector<uint8_t> init(kBufBytes, 0);
    const float quad[4][6] = {
        {-1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        { 1.0f, -1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        {-1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
        { 1.0f,  1.0f, 1.0f, 0.0f, 0.0f, 1.0f},
    };
    std::memcpy(init.data(), quad, sizeof(quad));
    glBufferData(GL_ARRAY_BUFFER, kBufBytes, init.data(), GL_STREAM_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(kVertBytes), reinterpret_cast<void*>(0));
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, static_cast<GLsizei>(kVertBytes),
                          reinterpret_cast<void*>(2 * sizeof(float)));
    glEnableVertexAttribArray(1);

    // 32 busy renames per frame across 3 frames: partial updates rewrite only
    // vertex colors while positions stay preserved from the previous storage.
    float verts[4][6];
    std::memcpy(verts, quad, sizeof(quad));
    for (int frame = 0; frame < 3; ++frame) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        for (int i = 0; i < 32; ++i) {
            const float r = (i == 31 && frame == 0) ? 1.0f : 0.0f;
            const float g = (i == 31 && frame == 1) ? 1.0f : 0.0f;
            const float b = (i == 31 && frame == 2) ? 1.0f : 0.0f;
            for (int v = 0; v < 4; ++v) {
                verts[v][2] = r;
                verts[v][3] = g;
                verts[v][4] = b;
                verts[v][5] = 1.0f;
            }
            // Alternate whole-buffer and partial updates (preserving positions via offset).
            if (i % 2 == 0) {
                glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
            } else {
                for (int v = 0; v < 4; ++v)
                    glBufferSubData(GL_ARRAY_BUFFER, static_cast<GLintptr>(v * kVertBytes + 2 * sizeof(float)),
                                    4 * sizeof(float), &verts[v][2]);
            }
            glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        }
        const uint8_t want[4] = {
            static_cast<uint8_t>(frame == 0 ? 255 : 0),
            static_cast<uint8_t>(frame == 1 ? 255 : 0),
            static_cast<uint8_t>(frame == 2 ? 255 : 0),
            255,
        };
        CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), want));
    }

    // Resize via glBufferData (16 KiB -> 32 KiB -> 16 KiB) exercising pool reuse.
    glBufferData(GL_ARRAY_BUFFER, 32 * 1024, nullptr, GL_STREAM_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(verts), verts);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    const uint8_t blue[4] = {0, 0, 255, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), blue));

    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// glCopyBufferSubData between idle/untouched buffers while a render pass is
// open copies on the CPU (or hoists to the prelude upload buffer) without
// splitting the open render pass.
GPU_TEST(gpu_copy_buffer_subdata_keeps_open_pass) {
    static const char* vs = R"(#version 330 core
layout(location = 0) in vec2 pos;
layout(location = 1) in vec4 col;
out vec4 vCol;
void main() {
    gl_Position = vec4(pos, 0.0, 1.0);
    vCol = col;
})";
    static const char* fs = R"(#version 330 core
in vec4 vCol;
out vec4 o;
void main() { o = vCol; })";

    GLuint p = gpu::program(vs, fs);
    const float redQuad[4][6] = {
        {-1, -1, 1, 0, 0, 1}, {1, -1, 1, 0, 0, 1},
        {-1,  1, 1, 0, 0, 1}, {1,  1, 1, 0, 0, 1},
    };
    const float greenQuad[4][6] = {
        {-1, -1, 0, 1, 0, 1}, {1, -1, 0, 1, 0, 1},
        {-1,  1, 0, 1, 0, 1}, {1,  1, 0, 1, 0, 1},
    };

    GLuint vao = 0, src = 0, vboA = 0, vboB = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &src);
    glGenBuffers(1, &vboA);
    glGenBuffers(1, &vboB);
    glBindBuffer(GL_COPY_READ_BUFFER, src);
    glBufferData(GL_COPY_READ_BUFFER, sizeof(greenQuad), greenQuad, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vboA);
    glBufferData(GL_ARRAY_BUFFER, sizeof(redQuad), redQuad, GL_STATIC_DRAW);
    glBindBuffer(GL_ARRAY_BUFFER, vboB);
    glBufferData(GL_ARRAY_BUFFER, sizeof(greenQuad), nullptr, GL_DYNAMIC_DRAW);
    glBindVertexArray(vao);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glUseProgram(p);
    glViewport(0, 0, 64, 64);
    glFinish();

    gpu::Counters counters;
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindBuffer(GL_ARRAY_BUFFER, vboA);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    // Mid-pass CopyBufferSubData into idle vboB must not split the open pass.
    glBindBuffer(GL_COPY_READ_BUFFER, src);
    glBindBuffer(GL_COPY_WRITE_BUFFER, vboB);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, sizeof(greenQuad));

    glBindBuffer(GL_ARRAY_BUFFER, vboB);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

    CHECK_EQ(counters["passes"], 1ull);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), green));

    glDeleteBuffers(1, &vboB);
    glDeleteBuffers(1, &vboA);
    glDeleteBuffers(1, &src);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Partial glBufferSubData into a busy 512 KiB VBO mid-render-pass (copy-on-write
// rename) and into a busy 2 MiB VBO untouched in the current command buffer
// (prelude upload hoist) must keep the open render pass intact and preserve
// draw ordering.
GPU_TEST(gpu_buffer_subdata_keeps_open_pass) {
    static const char* vs = R"(#version 330 core
layout(location = 0) in vec2 pos;
layout(location = 1) in vec4 col;
out vec4 vCol;
void main() {
    gl_Position = vec4(pos, 0.0, 1.0);
    vCol = col;
})";
    static const char* fs = R"(#version 330 core
in vec4 vCol;
out vec4 o;
void main() { o = vCol; })";

    GLuint p = gpu::program(vs, fs);
    const float leftRed[4][6] = {
        {-1, -1, 1, 0, 0, 1}, {0, -1, 1, 0, 0, 1},
        {-1,  1, 1, 0, 0, 1}, {0,  1, 1, 0, 0, 1},
    };
    const float rightGreen[4][6] = {
        {0, -1, 0, 1, 0, 1}, {1, -1, 0, 1, 0, 1},
        {0,  1, 0, 1, 0, 1}, {1,  1, 0, 1, 0, 1},
    };
    const float rightBlue[4][6] = {
        {0, -1, 0, 0, 1, 1}, {1, -1, 0, 0, 1, 1},
        {0,  1, 0, 0, 1, 1}, {1,  1, 0, 0, 1, 1},
    };
    const uint8_t red[4] = {255, 0, 0, 255};
    const uint8_t green[4] = {0, 255, 0, 255};
    const uint8_t blue[4] = {0, 0, 255, 255};

    GLuint vao = 0, medVbo = 0, bigVbo = 0;
    glGenVertexArrays(1, &vao);
    glGenBuffers(1, &medVbo);
    glGenBuffers(1, &bigVbo);
    glBindVertexArray(vao);
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glUseProgram(p);
    glViewport(0, 0, 64, 64);

    // 1. 512 KiB VBO: drawn, then overwritten at offset 0 in the same pass.
    glBindBuffer(GL_ARRAY_BUFFER, medVbo);
    glBufferData(GL_ARRAY_BUFFER, 512 << 10, nullptr, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(leftRed), leftRed);
    glFinish();

    {
        gpu::Counters counters;
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindBuffer(GL_ARRAY_BUFFER, medVbo);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(rightGreen), rightGreen);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        CHECK_EQ(counters["passes"], 1ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 32, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 32, 1, 1).data(), green));

    // 2. 2 MiB VBO: made busy in a prior command buffer, then updated mid-pass
    //    before being drawn in the current command buffer (prelude upload hoist).
    glBindBuffer(GL_ARRAY_BUFFER, bigVbo);
    glBufferData(GL_ARRAY_BUFFER, 2 << 20, nullptr, GL_DYNAMIC_DRAW);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(rightGreen), rightGreen);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFlush();

    {
        gpu::Counters counters;
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindBuffer(GL_ARRAY_BUFFER, medVbo);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(leftRed), leftRed);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        glBindBuffer(GL_ARRAY_BUFFER, bigVbo);
        glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(rightBlue), rightBlue);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 6 * sizeof(float), nullptr);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 6 * sizeof(float), reinterpret_cast<void*>(2 * sizeof(float)));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);

        CHECK_EQ(counters["passes"], 1ull);
    }
    CHECK(gpu::near(gpu::readRGBA8(16, 32, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(48, 32, 1, 1).data(), blue));

    glDeleteBuffers(1, &bigVbo);
    glDeleteBuffers(1, &medVbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}
