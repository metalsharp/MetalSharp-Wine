// Geometry shader emulation (core/shader/geometry.h).
#include "gpu.h"

namespace {

GLuint linkWithGeometry(const char* vs, const char* gs, const char* fs, const char* varying = nullptr) {
    GLuint p = glCreateProgram();
    auto attach = [&](GLenum type, const char* src) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        CHECK(ok);
        glAttachShader(p, s);
        glDeleteShader(s);
    };
    attach(GL_VERTEX_SHADER, vs);
    attach(GL_GEOMETRY_SHADER, gs);
    attach(GL_FRAGMENT_SHADER, fs);
    glBindAttribLocation(p, 0, "position");
    if (varying) glTransformFeedbackVaryings(p, 1, &varying, GL_INTERLEAVED_ATTRIBS);
    glLinkProgram(p);
    GLint linked = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &linked);
    if (!linked) {
        char log[4096] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "link failed:\n%s\n", log);
    }
    CHECK(linked);
    return p;
}

const char* kPassVs = R"(#version 330 core
in vec2 position;
out vec2 pos;
void main() { pos = position; gl_Position = vec4(position, 0.0, 1.0); })";

const char* kColorFs = R"(#version 330 core
in vec4 color; out vec4 o; void main() { o = color; })";

}  // namespace

GPU_TEST(gpu_geometry_triangles_primitive_id) {
    // Each input triangle is re-emitted with a colour picked by gl_PrimitiveIDIn.
    const char* gs = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec2 pos[];
uniform vec4 colors[2];
out vec4 color;
void main() {
    for (int i = 0; i < 3; ++i) {
        color = colors[gl_PrimitiveIDIn];
        gl_Position = vec4(pos[i], 0.0, 1.0);
        EmitVertex();
    }
    EndPrimitive();
})";
    GLuint p = linkWithGeometry(kPassVs, gs, kColorFs);
    GLint type = 0;
    glGetProgramiv(p, GL_GEOMETRY_INPUT_TYPE, &type);
    CHECK_EQ(type, GL_TRIANGLES);
    glGetProgramiv(p, GL_GEOMETRY_OUTPUT_TYPE, &type);
    CHECK_EQ(type, GL_TRIANGLE_STRIP);
    glUseProgram(p);
    const GLint colors = glGetUniformLocation(p, "colors[0]");
    glUniform4f(colors, 1, 0, 0, 1);
    glUniform4f(colors + 1, 0, 1, 0, 1);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK_GL();
    glDrawArrays(GL_POINTS, 0, 4);  // not the geometry shader's input type
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(4, 4, 1, 1).data(), red));
    CHECK(gpu::near(gpu::readRGBA8(60, 60, 1, 1).data(), green));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

GPU_TEST(gpu_geometry_point_expansion) {
    // Points become quads; the second EndPrimitive splits nothing.
    const char* gs = R"(#version 330 core
layout(points) in;
layout(triangle_strip, max_vertices = 4) out;
in vec2 pos[];
out vec4 color;
void main() {
    color = vec4(0.0, 0.0, 1.0, 1.0);
    for (int i = 0; i < 4; ++i) {
        vec2 corner = vec2(i % 2 == 0 ? -0.25 : 0.25, i < 2 ? -0.25 : 0.25);
        gl_Position = gl_in[0].gl_Position + vec4(corner, 0.0, 0.0);
        EmitVertex();
    }
    EndPrimitive();
    EndPrimitive();
})";
    GLuint p = linkWithGeometry(kPassVs, gs, kColorFs);
    glUseProgram(p);
    static const float point[] = {0.5f, 0.5f};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(point), point, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_POINTS, 0, 1);
    CHECK_GL();
    const uint8_t blue[4] = {0, 0, 255, 255}, black[4] = {0, 0, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(48, 48, 1, 1).data(), blue));   // quad centre (0.5, 0.5)
    CHECK(gpu::near(gpu::readRGBA8(16, 16, 1, 1).data(), black));
    CHECK(gpu::near(gpu::readRGBA8(48, 16, 1, 1).data(), black));
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

GPU_TEST(gpu_geometry_transform_feedback) {
    // Each point emits two points; transform feedback captures the geometry
    // shader's outputs and PRIMITIVES_GENERATED counts them.
    const char* vs = R"(#version 330 core
in vec2 position;
out float id;
void main() { id = float(gl_VertexID); gl_Position = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 330 core
layout(points) in;
layout(points, max_vertices = 2) out;
in float id[];
out float value;
out vec4 color;
void main() {
    for (int i = 0; i < 2; ++i) {
        value = id[0] * 10.0 + float(i);
        color = vec4(1.0);
        gl_Position = gl_in[0].gl_Position;
        EmitVertex();
    }
})";
    GLuint p = linkWithGeometry(vs, gs, kColorFs, "value");
    glUseProgram(p);
    GLuint vao = gpu::quad();
    GLuint buffer = 0;
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 8 * 4, nullptr, GL_STATIC_READ);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffer);
    GLuint queries[2] = {};
    glGenQueries(2, queries);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginQuery(GL_PRIMITIVES_GENERATED, queries[0]);
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, queries[1]);
    glBeginTransformFeedback(GL_TRIANGLES);
    glDrawArrays(GL_POINTS, 0, 3);  // geometry output is points, not triangles
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glEndTransformFeedback();
    glBeginTransformFeedback(GL_POINTS);
    glDrawArrays(GL_POINTS, 0, 3);
    glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    glEndQuery(GL_PRIMITIVES_GENERATED);
    glDisable(GL_RASTERIZER_DISCARD);
    CHECK_GL();
    GLuint generated = 0, written = 0;
    glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &generated);
    glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &written);
    CHECK_EQ(generated, 6u);
    CHECK_EQ(written, 6u);
    float data[8] = {};
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(data), data);
    const float want[6] = {0, 1, 10, 11, 20, 21};
    bool ok = true;
    for (int i = 0; i < 6; ++i)
        if (data[i] != want[i]) ok = false;
    if (!ok) std::fprintf(stderr, "  captured %g %g %g %g %g %g\n", data[0], data[1], data[2], data[3], data[4], data[5]);
    CHECK(ok);
    glDeleteQueries(2, queries);
    glDeleteBuffers(1, &buffer);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

GPU_TEST(gpu_geometry_generated_names_and_array_members) {
    // Variables named like the emulation's own temporaries (b, o), and an
    // input block with an array member.
    const char* vs = R"(#version 330 core
in vec2 position;
out vec4 b;
out VS { vec4 tint; float w[2]; } vs;
void main() {
    b = vec4(0.0, 1.0, 0.0, 1.0);
    vs.tint = vec4(1.0, 0.0, 0.0, 0.0);
    vs.w[0] = 0.25;
    vs.w[1] = 0.5;
    gl_Position = vec4(position, 0.0, 1.0);
})";
    const char* gs = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec4 b[];
in VS { vec4 tint; float w[2]; } vs[];
out vec4 o;
void main() {
    for (int i = 0; i < 3; ++i) {
        o = b[i] + vs[i].tint * vs[i].w[1];
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";
    const char* fs = R"(#version 330 core
in vec4 o; out vec4 color; void main() { color = o; })";
    GLuint p = linkWithGeometry(vs, gs, fs);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK_GL();
    const uint8_t want[4] = {128, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), want, 2));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

GPU_TEST(gpu_geometry_struct_inputs_and_outputs) {
    // Struct-typed inputs, outputs and block members (nested, with arrays)
    // are stored field by field.
    const char* vs = R"(#version 330 core
struct V { vec2 p; float k[2]; };
in vec2 position;
out V v;
void main() { v.p = position; v.k[0] = 0.25; v.k[1] = 0.75; gl_Position = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 330 core
struct V { vec2 p; float k[2]; };
struct Inner { float g; };
struct C { float r; Inner inner[2]; };
layout(points) in;
layout(triangle_strip, max_vertices = 4) out;
in V v[];
out C c;
out Blk { Inner b; } blk;
void main() {
    for (int i = 0; i < 4; ++i) {
        c.r = v[0].k[1];
        c.inner[0].g = 0.0;
        c.inner[1].g = v[0].k[0];
        blk.b.g = v[0].p.x;
        vec2 corner = vec2(i % 2 == 0 ? -0.25 : 0.25, i < 2 ? -0.25 : 0.25);
        gl_Position = gl_in[0].gl_Position + vec4(corner, 0.0, 0.0);
        EmitVertex();
    }
    EndPrimitive();
})";
    const char* fs = R"(#version 330 core
struct Inner { float g; };
struct C { float r; Inner inner[2]; };
in C c;
in Blk { Inner b; } blk;
out vec4 o;
void main() { o = vec4(c.r, c.inner[1].g + c.inner[0].g, blk.b.g, 1.0); })";
    GLuint p = linkWithGeometry(vs, gs, fs);
    glUseProgram(p);
    static const float point[] = {0.5f, 0.5f};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(point), point, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_POINTS, 0, 1);
    CHECK_GL();
    const uint8_t want[4] = {191, 64, 128, 255};
    const std::vector<uint8_t> got = gpu::readRGBA8(48, 48, 1, 1);
    CHECK(gpu::near(got.data(), want, 2));
    if (!gpu::near(got.data(), want, 2)) std::fprintf(stderr, "  got %d %d %d\n", got[0], got[1], got[2]);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Line input (SpaceEngine's orbits, issue #35): each segment of GL_LINES,
// GL_LINE_STRIP and GL_LINE_LOOP, and of an indexed strip split by primitive
// restart, reaches the geometry shader, which widens it into a quad.
GPU_TEST(gpu_geometry_line_input) {
    const char* gs = R"(#version 330 core
layout(lines) in;
layout(triangle_strip, max_vertices = 4) out;
noperspective out vec2 uv;
out vec4 color;
void main() {
    vec2 a = gl_in[0].gl_Position.xy, b = gl_in[1].gl_Position.xy;
    vec2 n = normalize(vec2(a.y - b.y, b.x - a.x)) * 0.1;
    color = vec4(0.0, 1.0, 0.0, 1.0);
    uv = vec2(0.0); gl_Position = vec4(a - n, 0.0, 1.0); EmitVertex();
    uv = vec2(0.0); gl_Position = vec4(a + n, 0.0, 1.0); EmitVertex();
    uv = vec2(1.0); gl_Position = vec4(b - n, 0.0, 1.0); EmitVertex();
    uv = vec2(1.0); gl_Position = vec4(b + n, 0.0, 1.0); EmitVertex();
    EndPrimitive();
})";
    const char* fs = R"(#version 330 core
noperspective in vec2 uv; in vec4 color; out vec4 o;
void main() { o = color * (uv.x >= 0.0 ? 1.0 : 0.0); })";
    GLuint p = linkWithGeometry(kPassVs, gs, fs);
    glUseProgram(p);
    // A square: bottom, right, top and left edges between its corners.
    static const float corners[] = {-0.5f, -0.5f, 0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f};
    static const GLushort restarted[] = {0, 1, 0xffff, 2, 3};
    GLuint vao = 0, buffers[2] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(2, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(restarted), restarted, GL_STATIC_DRAW);
    struct Case {
        const char* name;
        GLenum mode;
        bool indexed;
        bool bottom, right, top, left;
    } cases[] = {
        {"GL_LINES", GL_LINES, false, true, false, true, false},
        {"GL_LINE_STRIP", GL_LINE_STRIP, false, true, true, true, false},
        {"GL_LINE_LOOP", GL_LINE_LOOP, false, true, true, true, true},
        {"GL_LINE_STRIP with primitive restart", GL_LINE_STRIP, true, true, false, true, false},
    };
    const uint8_t green[4] = {0, 255, 0, 255}, black[4] = {0, 0, 0, 255};
    for (const Case& c : cases) {
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        if (c.indexed) {
            glEnable(GL_PRIMITIVE_RESTART);
            glPrimitiveRestartIndex(0xffff);
            glDrawElements(c.mode, 5, GL_UNSIGNED_SHORT, nullptr);
            glDisable(GL_PRIMITIVE_RESTART);
        } else {
            glDrawArrays(c.mode, 0, 4);
        }
        CHECK_GL();
        const struct { int x, y; bool want; const char* edge; } probes[] = {
            {32, 16, c.bottom, "bottom"}, {48, 32, c.right, "right"}, {32, 48, c.top, "top"}, {16, 32, c.left, "left"}};
        for (const auto& probe : probes) {
            const auto px = gpu::readRGBA8(probe.x, probe.y, 1, 1);
            if (!gpu::near(px.data(), probe.want ? green : black, 2)) {
                std::printf("  %s: %s edge %s, got %d %d %d\n", c.name, probe.edge, probe.want ? "missing" : "drawn", px[0],
                            px[1], px[2]);
                CHECK(false);
            }
        }
    }
    glDeleteBuffers(2, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Stages matched by location, not name (GL 4.6 section 4.4.1): the vertex
// stage's "vsPos" feeds the geometry stage's "gsIn" at location 0, and
// "gsColor" the fragment stage's "fsColor". The emulation captured the
// vertex outputs by the geometry inputs' names, and SpaceEngine's orbits
// (outPos -> inPos, outColor -> inColor) drew nothing (issue #35).
GPU_TEST(gpu_geometry_inputs_by_location) {
    const char* vs = R"(#version 410 core
layout(location = 0) in vec2 position;
layout(location = 0) out vec4 vsPos;
void main() { vsPos = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 410 core
layout(lines) in;
layout(triangle_strip, max_vertices = 4) out;
layout(location = 0) in vec4 gsIn[2];
layout(location = 0) out vec4 gsColor;
void main() {
    vec2 a = gsIn[0].xy, b = gsIn[1].xy;
    vec2 n = normalize(vec2(a.y - b.y, b.x - a.x)) * 0.1;
    gsColor = vec4(0.0, 1.0, 0.0, 1.0);
    gl_Position = vec4(a - n, 0.0, 1.0); EmitVertex();
    gl_Position = vec4(a + n, 0.0, 1.0); EmitVertex();
    gl_Position = vec4(b - n, 0.0, 1.0); EmitVertex();
    gl_Position = vec4(b + n, 0.0, 1.0); EmitVertex();
    EndPrimitive();
})";
    const char* fs = R"(#version 410 core
layout(location = 0) in vec4 fsColor; out vec4 o; void main() { o = fsColor; })";
    // The same shaders with matching names draw the same.
    for (int sameNames = 0; sameNames < 2; ++sameNames) {
        std::string v = vs, g = gs, f = fs;
        if (sameNames) {
            auto all = [](std::string& t, const std::string& a, const std::string& b) {
                for (size_t at = t.find(a); at != std::string::npos; at = t.find(a, at + b.size())) t.replace(at, a.size(), b);
            };
            all(v, "vsPos", "pos");
            all(g, "gsIn", "pos");
            all(g, "gsColor", "color");
            all(f, "fsColor", "color");
        }
        GLuint p = linkWithGeometry(v.c_str(), g.c_str(), f.c_str());
        glUseProgram(p);
        static const float segment[] = {-0.5f, 0.0f, 0.5f, 0.0f};
        GLuint vao = 0, vbo = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof(segment), segment, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glEnableVertexAttribArray(0);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_LINES, 0, 2);
        CHECK_GL();
        const uint8_t green[4] = {0, 255, 0, 255};
        if (!gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), green)) {
            std::printf("  %s names: the segment is missing\n", sameNames ? "same" : "different");
            CHECK(false);
        }
        glDeleteBuffers(1, &vbo);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(p);
    }
}

// An indexed, instanced draw through a geometry shader: the vertex stage
// runs once per vertex of the index range (skipped vertices included), its
// attributes fetched as a draw fetches them, and its outputs are copied into
// gl_in order. gl_VertexID is the GL vertex number (index plus base vertex),
// and an attribute converted on the CPU (unsigned short read as ivec2) is
// read for the right vertices.
GPU_TEST(gpu_geometry_indexed_instanced_direct_capture) {
    const char* vs = R"(#version 330 core
in vec2 position;
in ivec2 tag;
out vec4 vcolor;
void main() {
    bool listed = gl_VertexID == 6 || gl_VertexID == 8 || gl_VertexID == 9 || gl_VertexID == 11;
    vcolor = vec4(tag.x == 40000 ? 1.0 : 0.0, listed ? 1.0 : 0.0, 0.0, 1.0);
    gl_Position = vec4(position.x + float(gl_InstanceID), position.y, 0.0, 1.0);
})";
    const char* gs = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec4 vcolor[];
out vec4 color;
void main() {
    for (int i = 0; i < 3; ++i) {
        color = vcolor[i];
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";
    GLuint p = linkWithGeometry(vs, gs, kColorFs);
    glUseProgram(p);
    struct Vertex {
        float x, y;
        uint16_t tag[2];
    };
    // Vertices 6, 8, 9 and 11 are the left half's corners; 7 and 10, inside
    // the range, are never listed.
    Vertex v[12] = {};
    const Vertex corners[4] = {{-1, -1, {40000, 0}}, {0, -1, {40000, 0}}, {-1, 1, {40000, 0}}, {0, 1, {40000, 0}}};
    v[6] = corners[0];
    v[8] = corners[1];
    v[9] = corners[2];
    v[11] = corners[3];
    v[7] = v[10] = {5, 5, {1, 1}};
    const uint16_t indices[6] = {2, 4, 5, 5, 4, 7};  // base vertex 4
    GLuint vao = 0, buffers[2] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(2, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
    glEnableVertexAttribArray(0);
    const GLint tag = glGetAttribLocation(p, "tag");
    CHECK(tag > 0);
    glVertexAttribIPointer(static_cast<GLuint>(tag), 2, GL_UNSIGNED_SHORT, sizeof(Vertex), reinterpret_cast<void*>(8));
    glEnableVertexAttribArray(static_cast<GLuint>(tag));
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElementsInstancedBaseVertex(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr, 2, 4);
    CHECK_GL();
    const uint8_t yellow[4] = {255, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(16, 32, 1, 1).data(), yellow));  // instance 0
    CHECK(gpu::near(gpu::readRGBA8(48, 32, 1, 1).data(), yellow));  // instance 1
    glDeleteBuffers(2, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Under a geometry shader the vertex stage still runs for listed vertices
// only: a vertex shader that counts its invocations per gl_VertexID through
// image atomics sees each listed vertex and never the vertices of the index
// range the list skips (Rethinking Voxels writes voxels from its shadow
// pass's vertex and geometry stages).
GPU_TEST(gpu_geometry_vertex_stage_skips_unlisted_vertices) {
    const char* vs = R"(#version 430 core
in vec2 position;
layout(r32ui) uniform uimage2D counts;
void main() {
    imageAtomicAdd(counts, ivec2(gl_VertexID, 0), 1u);
    gl_Position = vec4(position, 0.0, 1.0);
})";
    const char* gs = R"(#version 430 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
out vec4 color;
void main() {
    for (int i = 0; i < 3; ++i) {
        color = vec4(0.0, 1.0, 0.0, 1.0);
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";
    GLuint p = linkWithGeometry(vs, gs, kColorFs);
    glUseProgram(p);
    GLuint counts = 0;
    glGenTextures(1, &counts);
    glBindTexture(GL_TEXTURE_2D, counts);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 8, 1);
    const uint32_t zeros[8] = {};
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 8, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, zeros);
    glBindImageTexture(0, counts, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
    glUniform1i(glGetUniformLocation(p, "counts"), 0);
    // Vertices 1, 3, 4 and 6 are listed; 2 and 5, inside the range, are not.
    const float positions[16] = {9, 9, -1, -1, 9, 9, 1, -1, -1, 1, 9, 9, 1, 1, 9, 9};
    const uint16_t indices[6] = {1, 3, 4, 4, 3, 6};
    GLuint vao = 0, buffers[2] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(2, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(positions), positions, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawElements(GL_TRIANGLES, 6, GL_UNSIGNED_SHORT, nullptr);
    glMemoryBarrier(GL_TEXTURE_UPDATE_BARRIER_BIT);
    CHECK_GL();
    uint32_t got[8] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, got);
    for (int v : {1, 3, 4, 6}) CHECK(got[v] >= 1);
    for (int v : {0, 2, 5, 7}) CHECK_EQ(got[v], 0u);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), green));
    glDeleteTextures(1, &counts);
    glDeleteBuffers(2, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// A strip a geometry shader emits takes its flat values from GL's last
// vertex of each triangle (the default convention), as Metal's first vertex
// after the emulation rotates each triangle.
GPU_TEST(gpu_geometry_strip_flat_last_vertex) {
    const char* gs = R"(#version 330 core
layout(points) in;
layout(triangle_strip, max_vertices = 4) out;
flat out vec4 color;
void main() {
    const vec2 corners[4] = vec2[4](vec2(-1, -1), vec2(1, -1), vec2(-1, 1), vec2(1, 1));
    const vec4 colors[4] = vec4[4](vec4(0, 0, 1, 1), vec4(0, 0, 1, 1), vec4(1, 0, 0, 1), vec4(0, 1, 0, 1));
    for (int i = 0; i < 4; ++i) {
        color = colors[i];
        gl_Position = vec4(corners[i], 0.0, 1.0);
        EmitVertex();
    }
    EndPrimitive();
})";
    const char* fs = R"(#version 330 core
flat in vec4 color; out vec4 o; void main() { o = color; })";
    GLuint p = linkWithGeometry(kPassVs, gs, fs);
    glUseProgram(p);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_POINTS, 0, 1);
    CHECK_GL();
    const uint8_t red[4] = {255, 0, 0, 255}, green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(8, 8, 1, 1).data(), red));     // triangle 0, 1, 2: vertex 2
    CHECK(gpu::near(gpu::readRGBA8(56, 56, 1, 1).data(), green));  // triangle 1, 2, 3: vertex 3
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// ---- The geometry shader as a mesh function (core/shader/geometry_mesh.h):
// the vertex stage runs inside it, its attributes fetched by generated code.

namespace {

const char* kPassThroughGs = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec4 vcolor[];
out vec4 color;
void main() {
    for (int i = 0; i < 3; ++i) {
        color = vcolor[i];
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";

}  // namespace

// Every way an attribute reaches the vertex stage: normalized and plain
// integers of each width, half floats, packed 10-bit components, integer
// inputs, a stride that is not a multiple of four, an instanced attribute
// read at the base instance, and the current value of an array that is off.
GPU_TEST_VERSION(gpu_geometry_mesh_vertex_formats, 42) {
    const char* vs = R"(#version 420 core
layout(location = 0) in vec2 position;      // GL_SHORT, normalized
layout(location = 1) in vec4 bytes;         // GL_UNSIGNED_BYTE, normalized
layout(location = 2) in vec3 plain;         // GL_BYTE, not normalized
layout(location = 3) in ivec2 whole;        // GL_SHORT, integer
layout(location = 4) in uvec3 wide;         // GL_UNSIGNED_INT, integer
layout(location = 5) in vec2 halves;        // GL_HALF_FLOAT
layout(location = 6) in vec4 tenbit;        // GL_INT_2_10_10_10_REV, normalized
layout(location = 7) in vec3 odd;           // GL_UNSIGNED_SHORT, normalized, in a buffer of stride 7
layout(location = 8) in float instanced;    // divisor 1, base instance 3
layout(location = 9) in vec4 current;       // no array
layout(location = 10) in vec4 swapped;      // GL_BGRA
out vec4 vcolor;
bool near(float a, float b) { return abs(a - b) < 0.004; }
void main() {
    int bad = 0;
    if (!near(bytes.x, 51.0 / 255.0) || !near(bytes.y, 1.0) || !near(bytes.z, 0.0) || !near(bytes.w, 128.0 / 255.0)) bad |= 1;
    if (plain != vec3(-3.0, 7.0, 127.0)) bad |= 2;
    if (whole != ivec2(-1234, 31000)) bad |= 4;
    if (wide != uvec3(4000000000u, 7u, 65536u)) bad |= 8;
    if (!near(halves.x, 0.5) || !near(halves.y, -2.0)) bad |= 16;
    if (!near(tenbit.x, 1.0) || !near(tenbit.y, -1.0) || !near(tenbit.z, 0.0) || !near(tenbit.w, 1.0)) bad |= 32;
    if (!near(odd.x, 1.0) || !near(odd.y, 0.0) || !near(odd.z, 32768.0 / 65535.0)) bad |= 64;
    if (instanced != 9.0) bad |= 128;
    int worse = 0;
    if (current != vec4(0.25, 0.5, 0.75, 1.0)) worse |= 1;
    if (!near(swapped.x, 1.0) || !near(swapped.y, 128.0 / 255.0) || !near(swapped.z, 0.0) || !near(swapped.w, 51.0 / 255.0)) worse |= 2;
    vcolor = vec4(float(bad) / 255.0, bad == 0 && worse == 0 ? 1.0 : 0.0, float(worse) / 255.0, 1.0);
    gl_Position = vec4(position, 0.0, 1.0);
})";
    GLuint p = linkWithGeometry(vs, kPassThroughGs, kColorFs);
    glUseProgram(p);
#pragma pack(push, 1)
    struct Vertex {
        int16_t position[2];
        uint8_t bytes[4];
        int8_t plain[3];
        uint8_t pad;
        int16_t whole[2];
        uint32_t wide[3];
        uint16_t halves[2];
        uint32_t packed;
        uint8_t swapped[4];
    };
    struct Odd {
        uint8_t skip;
        uint16_t odd[3];
    };
#pragma pack(pop)
    CHECK(sizeof(Vertex) == 40 && sizeof(Odd) == 7);
    const int16_t corners[4][2] = {{-32767, -32767}, {32767, -32767}, {-32767, 32767}, {32767, 32767}};
    Vertex v[4];
    Odd odd[4];
    for (int i = 0; i < 4; ++i) {
        // 0.5 and -2.0 as half floats; x 511, y -512 (clamped to -1), z 0, w 1.
        v[i] = {{corners[i][0], corners[i][1]}, {51, 255, 0, 128}, {-3, 7, 127}, 0, {-1234, 31000}, {4000000000u, 7u, 65536u},
                {0x3800, 0xC000}, 511u | (512u << 10) | (0u << 20) | (1u << 30), {0, 128, 255, 51}};
        odd[i] = {0, {65535, 0, 32768}};
    }
    const float perInstance[4] = {1, 2, 3, 9};
    GLuint vao = 0, buffers[3] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(3, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    const GLsizei stride = sizeof(Vertex);
    auto at = [](size_t offset) { return reinterpret_cast<const void*>(offset); };
    glVertexAttribPointer(0, 2, GL_SHORT, GL_TRUE, stride, at(offsetof(Vertex, position)));
    glVertexAttribPointer(1, 4, GL_UNSIGNED_BYTE, GL_TRUE, stride, at(offsetof(Vertex, bytes)));
    glVertexAttribPointer(2, 3, GL_BYTE, GL_FALSE, stride, at(offsetof(Vertex, plain)));
    glVertexAttribIPointer(3, 2, GL_SHORT, stride, at(offsetof(Vertex, whole)));
    glVertexAttribIPointer(4, 3, GL_UNSIGNED_INT, stride, at(offsetof(Vertex, wide)));
    glVertexAttribPointer(5, 2, GL_HALF_FLOAT, GL_FALSE, stride, at(offsetof(Vertex, halves)));
    glVertexAttribPointer(6, 4, GL_INT_2_10_10_10_REV, GL_TRUE, stride, at(offsetof(Vertex, packed)));
    glVertexAttribPointer(10, GL_BGRA, GL_UNSIGNED_BYTE, GL_TRUE, stride, at(offsetof(Vertex, swapped)));
    glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(odd), odd, GL_STATIC_DRAW);
    glVertexAttribPointer(7, 3, GL_UNSIGNED_SHORT, GL_TRUE, sizeof(Odd), at(offsetof(Odd, odd)));
    glBindBuffer(GL_ARRAY_BUFFER, buffers[2]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(perInstance), perInstance, GL_STATIC_DRAW);
    glVertexAttribPointer(8, 1, GL_FLOAT, GL_FALSE, 4, nullptr);
    glVertexAttribDivisor(8, 1);
    for (GLuint a : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 10u}) glEnableVertexAttribArray(a);
    const float currentValue[4] = {0.25f, 0.5f, 0.75f, 1.0f};
    glVertexAttrib4fv(9, currentValue);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArraysInstancedBaseInstance(GL_TRIANGLE_STRIP, 0, 4, 1, 3);
    CHECK_GL();
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    std::printf("  failed formats %d, %d (want 0, 0)\n", px[0], px[2]);
    const uint8_t green[4] = {0, 255, 0, 255};
    CHECK(gpu::near(px.data(), green));
    CHECK(gpu::near(gpu::readRGBA8(4, 60, 1, 1).data(), green));
    glDeleteBuffers(3, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// The draws of a multi-draw command under a geometry shader are drawn as
// one, each with its own base vertex; a shader that reads gl_PrimitiveIDIn
// still sees it start from zero in each.
GPU_TEST(gpu_geometry_mesh_multi_draw) {
    const char* vs = R"(#version 330 core
in vec2 position;
in vec4 tint;
out vec4 vcolor;
void main() { vcolor = tint; gl_Position = vec4(position, 0.0, 1.0); })";
    const char* numbered = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
in vec4 vcolor[];
out vec4 color;
void main() {
    for (int i = 0; i < 3; ++i) {
        color = vec4(vcolor[i].rg, gl_PrimitiveIDIn == 1 ? 1.0 : 0.0, 1.0);
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";
    struct Vertex {
        float x, y;
        uint8_t tint[4];
    };
    // Three quads of four vertices each: left third red, middle green, right yellow.
    Vertex v[12];
    const uint8_t tints[3][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {255, 255, 0, 255}};
    for (int q = 0; q < 3; ++q) {
        const float x0 = -1.0f + 2.0f * static_cast<float>(q) / 3.0f, x1 = -1.0f + 2.0f * static_cast<float>(q + 1) / 3.0f;
        const float xy[4][2] = {{x0, -1}, {x1, -1}, {x0, 1}, {x1, 1}};
        for (int i = 0; i < 4; ++i) v[q * 4 + i] = {xy[i][0], xy[i][1], {tints[q][0], tints[q][1], tints[q][2], 255}};
    }
    const uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    for (int pass = 0; pass < 2; ++pass) {
        GLuint p = linkWithGeometry(vs, pass ? numbered : kPassThroughGs, kColorFs);
        glUseProgram(p);
        GLuint vao = 0, buffers[2] = {};
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(2, buffers);
        glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
        glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), nullptr);
        glEnableVertexAttribArray(0);
        const GLint tint = glGetAttribLocation(p, "tint");
        CHECK(tint > 0);
        glVertexAttribPointer(static_cast<GLuint>(tint), 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vertex), reinterpret_cast<void*>(8));
        glEnableVertexAttribArray(static_cast<GLuint>(tint));
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        const GLsizei counts[3] = {6, 6, 6};
        const void* const offsets[3] = {nullptr, nullptr, nullptr};
        const GLint bases[3] = {0, 4, 8};
        glMultiDrawElementsBaseVertex(GL_TRIANGLES, counts, GL_UNSIGNED_SHORT, offsets, 3, bases);
        CHECK_GL();
        for (int q = 0; q < 3; ++q) {
            // The first triangle of each quad is its lower left, the second its upper right.
            const int x = 4 + q * 21;
            const uint8_t first[4] = {tints[q][0], tints[q][1], 0, 255};
            const uint8_t second[4] = {tints[q][0], tints[q][1], static_cast<uint8_t>(pass ? 255 : 0), 255};
            CHECK(gpu::near(gpu::readRGBA8(x, 4, 1, 1).data(), first));
            CHECK(gpu::near(gpu::readRGBA8(x + 12, 60, 1, 1).data(), second));
        }
        glDeleteBuffers(2, buffers);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(p);
    }
    CHECK_GL();
}

// The vertex stage's uniform block and texture next to the geometry
// shader's own, which have the same numbers in their stages.
GPU_TEST(gpu_geometry_mesh_vertex_stage_resources) {
    const char* vs = R"(#version 330 core
in vec2 position;
uniform VertexBlock { vec4 vertexScale; };
uniform sampler2D vertexTexture;
uniform float vertexUniform;
out vec4 vcolor;
void main() {
    vcolor = vec4(texelFetch(vertexTexture, ivec2(0), 0).r * vertexScale.x, 0.0, vertexUniform, 1.0);
    gl_Position = vec4(position, 0.0, 1.0);
})";
    const char* gs = R"(#version 330 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
uniform GeometryBlock { vec4 geometryScale; };
uniform sampler2D geometryTexture;
in vec4 vcolor[];
out vec4 color;
void main() {
    float g = texelFetch(geometryTexture, ivec2(0), 0).g * geometryScale.y;
    for (int i = 0; i < 3; ++i) {
        color = vec4(vcolor[i].r, g, vcolor[i].b, 1.0);
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";
    GLuint p = linkWithGeometry(vs, gs, kColorFs);
    glUseProgram(p);
    GLuint textures[2] = {}, blocks[2] = {};
    glGenTextures(2, textures);
    const uint8_t texels[2][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}};
    for (int i = 0; i < 2; ++i) {
        glActiveTexture(GL_TEXTURE0 + static_cast<GLenum>(i) + 3);
        glBindTexture(GL_TEXTURE_2D, textures[i]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels[i]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    glUniform1i(glGetUniformLocation(p, "vertexTexture"), 3);
    glUniform1i(glGetUniformLocation(p, "geometryTexture"), 4);
    glUniform1f(glGetUniformLocation(p, "vertexUniform"), 0.25f);
    const float scales[2][4] = {{0.5f, 9, 9, 9}, {9, 0.75f, 9, 9}};
    glGenBuffers(2, blocks);
    const char* names[2] = {"VertexBlock", "GeometryBlock"};
    for (int i = 0; i < 2; ++i) {
        glBindBuffer(GL_UNIFORM_BUFFER, blocks[i]);
        glBufferData(GL_UNIFORM_BUFFER, sizeof(scales[i]), scales[i], GL_STATIC_DRAW);
        glUniformBlockBinding(p, glGetUniformBlockIndex(p, names[i]), static_cast<GLuint>(i) + 5);
        glBindBufferBase(GL_UNIFORM_BUFFER, static_cast<GLuint>(i) + 5, blocks[i]);
    }
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK_GL();
    const uint8_t want[4] = {128, 191, 64, 255};
    const std::vector<uint8_t> px = gpu::readRGBA8(32, 32, 1, 1);
    std::printf("  %d %d %d (want 128 191 64)\n", px[0], px[1], px[2]);
    CHECK(gpu::near(px.data(), want, 2));
    glActiveTexture(GL_TEXTURE0);
    glDeleteTextures(2, textures);
    glDeleteBuffers(2, blocks);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// A vertex stage that reads a storage block, under a geometry shader that
// reads another (each stage's blocks are an argument buffer of its own).
GPU_TEST_VERSION(gpu_geometry_mesh_vertex_stage_storage, 43) {
    const char* vs = R"(#version 430 core
in vec2 position;
layout(std430, binding = 1) readonly buffer VertexData { vec4 vertexValues[]; };
out vec4 vcolor;
void main() { vcolor = vertexValues[2]; gl_Position = vec4(position, 0.0, 1.0); })";
    const char* gs = R"(#version 430 core
layout(triangles) in;
layout(triangle_strip, max_vertices = 3) out;
layout(std430, binding = 2) readonly buffer GeometryData { vec4 geometryValues[]; };
in vec4 vcolor[];
out vec4 color;
void main() {
    for (int i = 0; i < 3; ++i) {
        color = vcolor[i] + geometryValues[1];
        gl_Position = gl_in[i].gl_Position;
        EmitVertex();
    }
    EndPrimitive();
})";
    GLuint p = linkWithGeometry(vs, gs, kColorFs);
    glUseProgram(p);
    const float vertexValues[3][4] = {{9, 9, 9, 9}, {9, 9, 9, 9}, {0.5f, 0, 0, 0.5f}};
    const float geometryValues[2][4] = {{9, 9, 9, 9}, {0, 0.25f, 0, 0.5f}};
    GLuint buffers[2] = {};
    glGenBuffers(2, buffers);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[0]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(vertexValues), vertexValues, GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[0]);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[1]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(geometryValues), geometryValues, GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, buffers[1]);
    GLuint vao = gpu::quad();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    CHECK_GL();
    const uint8_t want[4] = {128, 64, 0, 255};
    CHECK(gpu::near(gpu::readRGBA8(32, 32, 1, 1).data(), want, 2));
    glDeleteBuffers(2, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}

// Input primitives that emit different numbers of primitives share a mesh
// without gaps: 80 points (more than one mesh's worth), of which every third
// emits nothing, the others one or two cells of a grid as a strip each; and
// the same as lines and as points.
GPU_TEST(gpu_geometry_mesh_uneven_output) {
    const char* vs = R"(#version 330 core
in vec2 position;
flat out int cell;
void main() { cell = gl_VertexID; gl_Position = vec4(position, 0.0, 1.0); })";
    const char* shapes[3] = {"triangle_strip, max_vertices = 8", "line_strip, max_vertices = 8", "points, max_vertices = 8"};
    for (int shape = 0; shape < 3; ++shape) {
        const std::string gs = std::string(R"(#version 330 core
layout(points) in;
layout()") + shapes[shape] + R"() out;
flat in int cell[];
flat out vec4 color;
// Cell k of a 16 x 16 grid (4 pixels each in a 64 pixel window), from the
// centre of its first pixel to the centre of its last.
void quad(int k, vec4 c) {
    vec2 o = vec2(float(k % 16), float(k / 16)) / 8.0 - 1.0;
    for (int i = 0; i < 4; ++i) {
        color = c;
        gl_Position = vec4(o + (vec2(float(i & 1), float(i >> 1)) * 0.75 + 0.125) / 8.0, 0.0, 1.0);
        EmitVertex();
    }
    EndPrimitive();
}
void main() {
    int k = cell[0];
    if (k % 3 == 0) return;
    quad(2 * k, vec4(1.0, 0.0, 0.0, 1.0));
    if (k % 3 == 2) quad(2 * k + 1, vec4(0.0, 1.0, 0.0, 1.0));
})";
        const char* fs = R"(#version 330 core
flat in vec4 color; out vec4 o; void main() { o = color; })";
        GLuint p = linkWithGeometry(vs, gs.c_str(), fs);
        glUseProgram(p);
        float points[80][2] = {};
        GLuint vao = 0, buffer = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &buffer);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, sizeof(points), points, GL_STATIC_DRAW);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glEnableVertexAttribArray(0);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glDrawArrays(GL_POINTS, 0, 80);
        CHECK_GL();
        const std::vector<uint8_t> all = gpu::readRGBA8(0, 0, 64, 64);
        int wrong = 0;
        for (int k = 0; k < 80; ++k) {
            for (int half = 0; half < 2; ++half) {
                const int c = 2 * k + half, x = (c % 16) * 4, y = (c / 16) * 4;
                // Filled cells are sampled inside, lines on the strip's first
                // segment, points at its first vertex.
                const int sx = shape == 2 ? x : x + 2, sy = shape == 0 ? y + 2 : y;
                const uint8_t* px = &all[static_cast<size_t>(sy * 64 + sx) * 4];
                const bool red = half == 0 && k % 3 != 0, green = half == 1 && k % 3 == 2;
                const uint8_t want[4] = {static_cast<uint8_t>(red ? 255 : 0), static_cast<uint8_t>(green ? 255 : 0), 0, 255};
                if (!gpu::near(px, want)) ++wrong;
            }
        }
        std::printf("  %s: %d cells wrong (want 0)\n", shapes[shape], wrong);
        CHECK(wrong == 0);
        glDeleteBuffers(1, &buffer);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(p);
    }
    CHECK_GL();
}
