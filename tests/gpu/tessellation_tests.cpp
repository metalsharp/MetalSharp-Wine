// Tessellation emulation (core/shader/tessellation.h, core/tess/tessellator.h),
// in GL 4.x contexts (gpu::Fixture).
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <set>
#include <string>
#include <utility>

#include "gpu.h"

namespace {

PFN_glPatchParameteri patchParameteri() {
    return reinterpret_cast<PFN_glPatchParameteri>(wmgl_get_proc_address("glPatchParameteri"));
}

PFN_glPatchParameterfv patchParameterfv() {
    return reinterpret_cast<PFN_glPatchParameterfv>(wmgl_get_proc_address("glPatchParameterfv"));
}

struct Stages {
    const char* vs = nullptr;
    const char* tcs = nullptr;
    const char* tes = nullptr;
    const char* gs = nullptr;
    const char* fs = nullptr;
};

GLuint link(const Stages& stages, std::initializer_list<const char*> varyings = {}) {
    GLuint p = glCreateProgram();
    auto attach = [&](GLenum type, const char* source) {
        if (!source) return;
        GLuint s = glCreateShader(type);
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
        glAttachShader(p, s);
        glDeleteShader(s);
    };
    attach(GL_VERTEX_SHADER, stages.vs);
    attach(GL_TESS_CONTROL_SHADER, stages.tcs);
    attach(GL_TESS_EVALUATION_SHADER, stages.tes);
    attach(GL_GEOMETRY_SHADER, stages.gs);
    attach(GL_FRAGMENT_SHADER, stages.fs);
    if (varyings.size()) {
        std::vector<const char*> names(varyings);
        glTransformFeedbackVaryings(p, static_cast<GLsizei>(names.size()), names.data(), GL_INTERLEAVED_ATTRIBS);
    }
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

const char* kVertexIdVs = R"(#version 400 core
out float vid;
void main() { vid = float(gl_VertexID); gl_Position = vec4(float(gl_VertexID), 0.0, 0.0, 1.0); })";

// Draws `vertexCount` vertices as patches of `patchVertices` with transform
// feedback (`mode`) and rasterization off; returns the captured floats.
std::vector<float> capture(GLuint program, GLenum mode, int patchVertices, int vertexCount, size_t floats,
                           GLuint* primitives = nullptr) {
    GLuint vao = 0, buffer = 0, query = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
    std::vector<float> zero(floats, -1.0f);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, static_cast<GLsizeiptr>(floats * 4), zero.data(), GL_STATIC_READ);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffer);
    glGenQueries(1, &query);
    glUseProgram(program);
    patchParameteri()(GL_PATCH_VERTICES, patchVertices);
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN, query);
    glBeginTransformFeedback(mode);
    glDrawArrays(GL_PATCHES, 0, vertexCount);
    glEndTransformFeedback();
    glEndQuery(GL_TRANSFORM_FEEDBACK_PRIMITIVES_WRITTEN);
    glDisable(GL_RASTERIZER_DISCARD);
    CHECK_GL();
    GLuint written = 0;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &written);
    if (primitives) *primitives = written;
    std::vector<float> out(floats);
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, static_cast<GLsizeiptr>(floats * 4), out.data());
    glDeleteQueries(1, &query);
    glDeleteBuffers(1, &buffer);
    glDeleteVertexArrays(1, &vao);
    return out;
}

// Rounds to 1/1000 so sets of coordinates compare exactly.
int milli(float x) { return static_cast<int>(std::lround(x * 1000.0f)); }

}  // namespace

#define TESS_TEST(name)                                     \
    static void name##_body();                              \
    TEST(name) {                                            \
        gpu::Fixture fixture_(64, 64, true, 40);            \
        CHECK(fixture_.ok);                                 \
        if (fixture_.ok) name##_body();                     \
    }                                                       \
    static void name##_body()

TESS_TEST(gpu_tess_triangles_default_levels_point_mode) {
    // No control shader: the default levels (2) apply. A triangle with every
    // level 2 has 7 distinct vertices: corners, edge midpoints and the centre.
    const char* tes = R"(#version 400 core
layout(triangles, equal_spacing, point_mode) in;
out vec3 coord;
void main() { coord = gl_TessCoord; gl_Position = vec4(0.0); })";
    GLuint p = link({kVertexIdVs, nullptr, tes, nullptr, nullptr}, {"coord"});
    const float two[4] = {2, 2, 2, 2};
    patchParameterfv()(GL_PATCH_DEFAULT_OUTER_LEVEL, two);
    patchParameterfv()(GL_PATCH_DEFAULT_INNER_LEVEL, two);
    GLuint primitives = 0;
    const std::vector<float> data = capture(p, GL_POINTS, 3, 3, 3 * 16, &primitives);
    CHECK_EQ(primitives, 7u);
    std::set<std::vector<int>> got, want = {{1000, 0, 0}, {0, 1000, 0}, {0, 0, 1000}, {500, 500, 0},
                                            {500, 0, 500}, {0, 500, 500}, {333, 333, 333}};
    for (GLuint i = 0; i < std::min(primitives, 16u); ++i)
        got.insert({milli(data[i * 3]), milli(data[i * 3 + 1]), milli(data[i * 3 + 2])});
    CHECK(got == want);
    const float one[4] = {1, 1, 1, 1};
    patchParameterfv()(GL_PATCH_DEFAULT_OUTER_LEVEL, one);
    patchParameterfv()(GL_PATCH_DEFAULT_INNER_LEVEL, one);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_quads_grid) {
    // Levels 2 everywhere: a 3x3 grid of domain points.
    const char* tcs = R"(#version 400 core
layout(vertices = 1) out;
void main() {
    gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 2.0; gl_TessLevelOuter[2] = 2.0; gl_TessLevelOuter[3] = 2.0;
    gl_TessLevelInner[0] = 2.0; gl_TessLevelInner[1] = 2.0;
})";
    const char* tes = R"(#version 400 core
layout(quads, point_mode) in;
out vec2 coord;
void main() { coord = gl_TessCoord.xy; gl_Position = vec4(0.0); })";
    GLuint p = link({kVertexIdVs, tcs, tes, nullptr, nullptr}, {"coord"});
    GLuint primitives = 0;
    const std::vector<float> data = capture(p, GL_POINTS, 1, 1, 2 * 16, &primitives);
    CHECK_EQ(primitives, 9u);
    std::set<std::pair<int, int>> got, want;
    for (int u = 0; u <= 1000; u += 500)
        for (int v = 0; v <= 1000; v += 500) want.insert({u, v});
    for (GLuint i = 0; i < std::min(primitives, 16u); ++i) got.insert({milli(data[i * 2]), milli(data[i * 2 + 1])});
    CHECK(got == want);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_isolines) {
    // outer[0] = 2 lines (v = 0, 1/2; v = 1 is not generated) of outer[1] = 3 segments.
    const char* tcs = R"(#version 400 core
layout(vertices = 1) out;
void main() { gl_TessLevelOuter[0] = 2.0; gl_TessLevelOuter[1] = 3.0; })";
    const char* tes = R"(#version 400 core
layout(isolines, equal_spacing) in;
out vec2 coord;
void main() { coord = gl_TessCoord.xy; gl_Position = vec4(0.0); })";
    GLuint p = link({kVertexIdVs, tcs, tes, nullptr, nullptr}, {"coord"});
    GLuint primitives = 0;
    const std::vector<float> data = capture(p, GL_LINES, 1, 1, 4 * 16, &primitives);
    CHECK_EQ(primitives, 6u);
    // Segment ends at u = 0, 1/3, 2/3, 1.
    const int ends[4] = {0, 333, 667, 1000};
    std::set<std::vector<int>> got, want;
    for (int line = 0; line < 2; ++line)
        for (int s = 0; s < 3; ++s) want.insert({ends[s], line * 500, ends[s + 1], line * 500});
    for (GLuint i = 0; i < std::min(primitives, 16u); ++i) {
        std::vector<int> segment = {milli(data[i * 4]), milli(data[i * 4 + 1]), milli(data[i * 4 + 2]), milli(data[i * 4 + 3])};
        if (segment[0] > segment[2]) segment = {segment[2], segment[3], segment[0], segment[1]};
        got.insert(segment);
    }
    CHECK(got == want);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_fractional_odd_spacing) {
    // An isoline at level 2.5, fractional odd: three segments, the two
    // outer ones equal and shorter than the middle one, placed symmetrically.
    const char* tcs = R"(#version 400 core
layout(vertices = 1) out;
void main() { gl_TessLevelOuter[0] = 1.0; gl_TessLevelOuter[1] = 2.5; })";
    const char* tes = R"(#version 400 core
layout(isolines, fractional_odd_spacing, point_mode) in;
out float u;
void main() { u = gl_TessCoord.x; gl_Position = vec4(0.0); })";
    GLuint p = link({kVertexIdVs, tcs, tes, nullptr, nullptr}, {"u"});
    GLuint primitives = 0;
    std::vector<float> data = capture(p, GL_POINTS, 1, 1, 16, &primitives);
    CHECK_EQ(primitives, 4u);
    std::sort(data.begin(), data.begin() + std::min<GLuint>(primitives, 16));
    if (primitives == 4) {
        CHECK(std::fabs(data[0]) < 1e-6f && std::fabs(data[3] - 1.0f) < 1e-6f);
        CHECK(std::fabs(data[1] - (1.0f - data[2])) < 1e-5f);              // symmetric
        CHECK(data[1] > 0.0f && data[1] < data[2] - data[1]);             // outer segments shorter
    }
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_control_barrier_and_patch_outputs) {
    // Each invocation writes its output, then (after barrier()) invocation 0
    // sums every invocation's output into a per-patch output.
    const char* tcs = R"(#version 400 core
layout(vertices = 4) out;
in float vid[];
out float value[];
patch out float sum;
patch out float verticesIn;
void main() {
    value[gl_InvocationID] = vid[gl_InvocationID] * 10.0 + float(gl_PrimitiveID) * 100.0;
    barrier();
    if (gl_InvocationID == 0) {
        sum = value[0] + value[1] + value[2] + value[3];
        verticesIn = float(gl_PatchVerticesIn);
        gl_TessLevelOuter[0] = 1.0; gl_TessLevelOuter[1] = 1.0;
    }
})";
    const char* tes = R"(#version 400 core
layout(isolines, point_mode) in;
in float value[];
patch in float sum;
patch in float verticesIn;
out vec3 result;
void main() { result = vec3(sum, value[2], verticesIn); gl_Position = vec4(0.0); })";
    GLuint p = link({kVertexIdVs, tcs, tes, nullptr, nullptr}, {"result"});
    GLuint primitives = 0;
    // Two patches of 4 input vertices; isolines at level 1 give 2 points each.
    const std::vector<float> data = capture(p, GL_POINTS, 4, 8, 3 * 8, &primitives);
    CHECK_EQ(primitives, 4u);
    for (GLuint i = 0; i < std::min(primitives, 4u); ++i) {
        const int patch = static_cast<int>(i / 2);
        const float first = static_cast<float>(patch * 4);
        CHECK_EQ(data[i * 3], (first * 4 + 6) * 10.0f + 400.0f * patch);
        CHECK_EQ(data[i * 3 + 1], (first + 2) * 10.0f + 100.0f * patch);
        CHECK_EQ(data[i * 3 + 2], 4.0f);
    }
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_geometry_after_evaluation) {
    // Tessellated points feed a geometry shader that emits two points each.
    const char* tes = R"(#version 400 core
layout(triangles, point_mode) in;
out vec3 coord;
void main() { coord = gl_TessCoord; gl_Position = vec4(gl_TessCoord, 1.0); })";
    const char* gs = R"(#version 400 core
layout(points) in;
layout(points, max_vertices = 2) out;
in vec3 coord[];
out vec4 emitted;
void main() {
    for (int i = 0; i < 2; ++i) {
        emitted = vec4(coord[0], float(i));
        gl_Position = gl_in[0].gl_Position;
        EmitVertex();
    }
})";
    GLuint p = link({kVertexIdVs, nullptr, tes, gs, nullptr}, {"emitted"});
    const float two[4] = {2, 2, 2, 2};
    patchParameterfv()(GL_PATCH_DEFAULT_OUTER_LEVEL, two);
    patchParameterfv()(GL_PATCH_DEFAULT_INNER_LEVEL, two);
    GLuint primitives = 0;
    const std::vector<float> data = capture(p, GL_POINTS, 3, 3, 4 * 16, &primitives);
    CHECK_EQ(primitives, 14u);
    for (GLuint i = 0; i < std::min(primitives, 14u); ++i) {
        CHECK(std::fabs(data[i * 4] + data[i * 4 + 1] + data[i * 4 + 2] - 1.0f) < 1e-5f);
        CHECK_EQ(data[i * 4 + 3], static_cast<float>(i % 2));
    }
    const float one[4] = {1, 1, 1, 1};
    patchParameterfv()(GL_PATCH_DEFAULT_OUTER_LEVEL, one);
    patchParameterfv()(GL_PATCH_DEFAULT_INNER_LEVEL, one);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_render_quad_with_culling) {
    // A quad patch tessellated and rendered over the viewport; with back faces
    // culled, a counter-clockwise domain must stay visible.
    const char* vs = R"(#version 400 core
in vec2 position;
out vec2 pos;
void main() { pos = position; gl_Position = vec4(position, 0.0, 1.0); })";
    const char* tcs = R"(#version 400 core
layout(vertices = 4) out;
in vec2 pos[];
out vec2 cp[];
void main() {
    cp[gl_InvocationID] = pos[gl_InvocationID];
    gl_TessLevelOuter[0] = 4.0; gl_TessLevelOuter[1] = 4.0; gl_TessLevelOuter[2] = 4.0; gl_TessLevelOuter[3] = 4.0;
    gl_TessLevelInner[0] = 4.0; gl_TessLevelInner[1] = 4.0;
})";
    const char* tes = R"(#version 400 core
layout(quads, ccw) in;
in vec2 cp[];
out vec4 color;
void main() {
    // Control points: (-1,-1), (1,-1), (-1,1), (1,1) (the quad() strip order).
    vec2 bottom = mix(cp[0], cp[1], gl_TessCoord.x), top = mix(cp[2], cp[3], gl_TessCoord.x);
    gl_Position = vec4(mix(bottom, top, gl_TessCoord.y), 0.0, 1.0);
    color = vec4(0.0, 1.0, 0.0, 1.0);
})";
    const char* fs = R"(#version 400 core
in vec4 color; out vec4 o; void main() { o = color; })";
    GLuint p = link({vs, tcs, tes, nullptr, fs});
    GLuint vao = gpu::quad();
    glUseProgram(p);
    patchParameteri()(GL_PATCH_VERTICES, 4);
    glClearColor(1, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_CULL_FACE);
    glDrawArrays(GL_PATCHES, 0, 4);
    glDisable(GL_CULL_FACE);
    CHECK_GL();
    const std::vector<uint8_t> pixels = gpu::readRGBA8(0, 0, 64, 64);
    const uint8_t green[4] = {0, 255, 0, 255};
    for (int y : {1, 32, 62})
        for (int x : {1, 32, 62}) CHECK(gpu::near(&pixels[(static_cast<size_t>(y) * 64 + x) * 4], green));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_metal_tessellator_matches_cpu) {
    // Rasterized triangle and quad patches use Metal's tessellator; with a
    // PRIMITIVES_GENERATED query active they take the CPU tessellator (the
    // stats counters say which ran). Both draw the same pixels for each
    // domain, spacing and vertex order, with either face culled. Two patches
    // and two instances check patch numbering; the levels (and the per-patch
    // output) come from the control shader, or without one from
    // glPatchParameterfv. Levels that discard the patch (a relevant outer
    // level of 0, below 0 or NaN) draw nothing on either; levels above 64
    // clamp, and an inner level of 0 is 1. The program naming transform
    // feedback varyings carries capture code (inactive here): it keeps the
    // CPU tessellator and still draws.
    const char* vs = R"(#version 400 core
in vec2 position;
out vec2 pos;
void main() { pos = position * 0.5 + vec2(gl_InstanceID == 0 ? -0.5 : 0.5, 0.0); gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* fs = R"(#version 400 core
in vec4 color; out vec4 o; void main() { o = color; })";
    const float nan = std::nanf("");
    struct Case {
        const char* layout;
        int vertices;
        float outer[4], inner[2];
        bool varyings = false, control = true, discarded = false;
    };
    const Case cases[] = {
        {"triangles, fractional_odd_spacing, ccw", 3, {3.5f, 2.25f, 5.0f, 0.0f}, {4.75f, 0.0f}},
        {"triangles, equal_spacing, cw", 3, {2.3f, 4.0f, 1.0f, 0.0f}, {3.2f, 0.0f}},
        {"quads, fractional_even_spacing, cw", 4, {2.5f, 4.0f, 3.25f, 6.0f}, {5.5f, 2.75f}},
        {"quads, equal_spacing, ccw", 4, {2.3f, 3.0f, 1.0f, 4.6f}, {3.3f, 2.2f}},
        {"quads, fractional_odd_spacing, ccw", 4, {3.0f, 2.5f, 4.0f, 1.5f}, {2.25f, 3.5f}, true},
        // Without a control shader: the default levels.
        {"triangles, fractional_even_spacing, ccw", 3, {3.0f, 5.5f, 2.0f, 1.0f}, {4.5f, 1.0f}, false, false},
        {"quads, equal_spacing, cw", 4, {2.0f, 3.0f, 4.0f, 5.0f}, {3.0f, 2.0f}, false, false},
        // Inner level 0, levels above GL_MAX_TESS_GEN_LEVEL, and an unused
        // fourth outer level of a triangle that would otherwise discard it.
        {"triangles, equal_spacing, ccw", 3, {2.0f, 3.0f, 4.0f, -1.0f}, {0.0f, 0.0f}},
        {"quads, fractional_odd_spacing, cw", 4, {80.0f, 2.0f, 70.0f, 3.0f}, {100.0f, 0.0f}},
        // Discarded patches.
        {"triangles, equal_spacing, ccw", 3, {2.0f, 0.0f, 3.0f, 1.0f}, {2.0f, 0.0f}, false, true, true},
        {"quads, fractional_even_spacing, ccw", 4, {2.0f, 3.0f, 4.0f, -1.0f}, {2.0f, 2.0f}, false, true, true},
        {"triangles, fractional_odd_spacing, cw", 3, {nan, 2.0f, 3.0f, 1.0f}, {2.0f, 0.0f}, false, true, true},
        {"quads, equal_spacing, ccw", 4, {2.0f, 3.0f, 4.0f, nan}, {2.0f, 2.0f}, false, false, true},
    };
    for (const Case& c : cases) {
        const std::string n = std::to_string(c.vertices);
        const std::string tcs = R"(#version 400 core
layout(vertices = )" + n + R"() out;
uniform float outer[4];
uniform float inner[2];
in vec2 pos[];
out vec2 cp[];
patch out float shade;
void main() {
    cp[gl_InvocationID] = pos[gl_InvocationID];
    shade = 0.25 + 0.5 * float(gl_PrimitiveID);
    for (int i = 0; i < 4; ++i) gl_TessLevelOuter[i] = outer[i];
    gl_TessLevelInner[0] = inner[0]; gl_TessLevelInner[1] = inner[1];
})";
        const bool quads = c.vertices == 4;
        const std::string in = c.control ? "cp" : "pos";
        const std::string tes = std::string("#version 400 core\nlayout(") + c.layout + ") in;\nin vec2 " + in + "[];\n" +
                                (c.control ? "patch in float shade;\n" : "const float shade = 0.5;\n") +
                                "out vec4 color;\nvoid main() {\n" +
                                (quads ? "    vec2 p = mix(mix(" + in + "[0], " + in + "[1], gl_TessCoord.x), mix(" + in + "[2], " + in +
                                             "[3], gl_TessCoord.x), gl_TessCoord.y);\n"
                                       : "    vec2 p = " + in + "[0] * gl_TessCoord.x + " + in + "[1] * gl_TessCoord.y + " + in +
                                             "[2] * gl_TessCoord.z;\n") +
                                R"(    gl_Position = vec4(p, 0.0, 1.0);
    color = vec4(gl_TessCoord.xy, shade, 1.0);
})";
        const char* control = c.control ? tcs.c_str() : nullptr;
        GLuint p = c.varyings ? link({vs, control, tes.c_str(), nullptr, fs}, {"color"})
                              : link({vs, control, tes.c_str(), nullptr, fs});
        glUseProgram(p);
        if (c.control) {
            for (int i = 0; i < 4; ++i)
                glUniform1f(glGetUniformLocation(p, ("outer[" + std::to_string(i) + "]").c_str()), c.outer[i]);
            for (int i = 0; i < 2; ++i)
                glUniform1f(glGetUniformLocation(p, ("inner[" + std::to_string(i) + "]").c_str()), c.inner[i]);
        } else {
            patchParameterfv()(GL_PATCH_DEFAULT_OUTER_LEVEL, c.outer);
            patchParameterfv()(GL_PATCH_DEFAULT_INNER_LEVEL, c.inner);
        }
        // Two patches side by side in [-1, 1] (each instance halves and shifts them).
        const float tri[] = {-0.9f, -0.9f, 0.0f, -0.9f, -0.45f, 0.9f, 0.1f, -0.9f, 0.9f, 0.9f, 0.1f, 0.9f};
        const float quad[] = {-0.9f, -0.9f, -0.1f, -0.9f, -0.9f, 0.9f, -0.1f, 0.9f,
                              0.1f, -0.9f, 0.9f, -0.9f, 0.1f, 0.9f, 0.9f, 0.9f};
        GLuint vao = 0, vbo = 0, query = 0;
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glGenBuffers(1, &vbo);
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        if (quads) glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
        else glBufferData(GL_ARRAY_BUFFER, sizeof(tri), tri, GL_STATIC_DRAW);
        const GLint position = glGetAttribLocation(p, "position");
        glVertexAttribPointer(static_cast<GLuint>(position), 2, GL_FLOAT, GL_FALSE, 0, nullptr);
        glEnableVertexAttribArray(static_cast<GLuint>(position));
        glGenQueries(1, &query);
        patchParameteri()(GL_PATCH_VERTICES, c.vertices);
        glEnable(GL_CULL_FACE);
        const auto cullFace = reinterpret_cast<void (*)(GLenum)>(wmgl_get_proc_address("glCullFace"));
        int drawnEither = 0;
        for (GLenum face : {GL_BACK, GL_FRONT}) {
            cullFace(face);
            std::vector<uint8_t> images[2];
            for (int cpu = 0; cpu < 2; ++cpu) {
                glClearColor(0, 0, 0, 0);
                glClear(GL_COLOR_BUFFER_BIT);
                gpu::Counters counters;
                if (cpu) glBeginQuery(GL_PRIMITIVES_GENERATED, query);
                glDrawArraysInstanced(GL_PATCHES, 0, 2 * c.vertices, 2);
                if (cpu) glEndQuery(GL_PRIMITIVES_GENERATED);
                // A program naming transform feedback varyings keeps the CPU
                // tessellator (its capture code wraps the evaluation stage),
                // as does every program with WINEMETALGL_METAL_TESSELLATION=0.
                const char* setting = std::getenv("WINEMETALGL_METAL_TESSELLATION");
                const bool onMetal = !cpu && !c.varyings && !(setting && setting[0] == '0');
                const unsigned long long metal = counters["tessMetal"], onCpu = counters["tessCpu"];
                if (metal != (onMetal ? 1u : 0u) || onCpu != (onMetal ? 0u : 1u))
                    std::fprintf(stderr, "  %s%s: tessellated by %s\n", c.layout, c.control ? "" : " (default levels)",
                                 metal ? "Metal" : "the CPU");
                CHECK_EQ(metal, onMetal ? 1ull : 0ull);
                CHECK_EQ(onCpu, onMetal ? 0ull : 1ull);
                images[cpu] = gpu::readRGBA8(0, 0, 64, 64);
            }
            CHECK_GL();
            int drawn = 0, different = 0;
            for (size_t i = 0; i < images[0].size(); i += 4) {
                drawn += images[1][i + 3] != 0;
                different += !gpu::near(&images[0][i], &images[1][i], 3);
            }
            if (different) std::fprintf(stderr, "  %s%s, %s culled: %d of 4096 pixels differ\n", c.layout,
                                        c.control ? "" : " (default levels)", face == GL_BACK ? "back" : "front", different);
            CHECK_EQ(different, 0);
            CHECK(drawn == 0 || drawn > 200);
            drawnEither += drawn;
        }
        CHECK(c.discarded ? drawnEither == 0 : drawnEither > 200);
        cullFace(GL_BACK);
        glDisable(GL_CULL_FACE);
        glDeleteQueries(1, &query);
        glDeleteBuffers(1, &vbo);
        glDeleteVertexArrays(1, &vao);
        glDeleteProgram(p);
    }
    const float ones[4] = {1, 1, 1, 1};
    patchParameterfv()(GL_PATCH_DEFAULT_OUTER_LEVEL, ones);
    patchParameterfv()(GL_PATCH_DEFAULT_INNER_LEVEL, ones);
}

GPU_TEST_VERSION(gpu_tess_multi_draw_batches_patch_commands, 46) {
    // A multi-draw of patches read on the CPU draws runs of commands that
    // each draw one instance of the same number of patches as one batch, and
    // the image is the one of drawing every command on its own: levels and
    // colours depend on gl_PrimitiveID, which starts again at 0 in each
    // command. Empty commands, a two-instance command and a change of size
    // end a batch. A vertex stage reading gl_DrawID keeps the commands apart.
    const char* tcs = R"(#version 460 core
layout(vertices = 4) out;
in vec2 pos[];
out vec2 cp[];
patch out float shade;
void main() {
    cp[gl_InvocationID] = pos[gl_InvocationID];
    shade = 0.2 + 0.3 * float(gl_PrimitiveID);
    float level = 1.0 + float(gl_PrimitiveID);
    for (int i = 0; i < 4; ++i) gl_TessLevelOuter[i] = level;
    gl_TessLevelInner[0] = level; gl_TessLevelInner[1] = level;
})";
    const char* tes = R"(#version 460 core
layout(quads, equal_spacing, ccw) in;
in vec2 cp[];
patch in float shade;
out vec4 color;
void main() {
    vec2 p = mix(mix(cp[0], cp[1], gl_TessCoord.x), mix(cp[3], cp[2], gl_TessCoord.x), gl_TessCoord.y);
    gl_Position = vec4(p, 0.0, 1.0);
    color = vec4(shade, gl_TessCoord.x, float(gl_PrimitiveID) * 0.5, 1.0);
})";
    const char* fs = "#version 460 core\nin vec4 color; out vec4 o; void main() { o = color; }\n";
    const char* plainVs = R"(#version 460 core
layout(location = 0) in vec2 position;
out vec2 pos;
void main() { pos = position + vec2(0.0, 0.25 * float(gl_InstanceID)); })";
    const char* drawIdVs = R"(#version 460 core
layout(location = 0) in vec2 position;
out vec2 pos;
void main() { pos = position + vec2(0.0, 0.25 * float(gl_InstanceID) + 0.05 * float(gl_DrawID)); })";
    // Six chunks of two quad patches (8 vertices each) on a 3 x 2 grid.
    std::vector<float> v;
    for (int c = 0; c < 6; ++c)
        for (int q = 0; q < 2; ++q) {
            const float x = -0.95f + 0.65f * static_cast<float>(c % 3) + 0.3f * static_cast<float>(q);
            const float y = -0.9f + 0.9f * static_cast<float>(c / 3), s = 0.28f;
            const float quad[8] = {x, y, x + s, y, x + s, y + s, x, y + s};
            v.insert(v.end(), quad, quad + 8);
        }
    std::vector<GLuint> indices(48);
    for (GLuint i = 0; i < 48; ++i) indices[i] = i;
    // count, instances, first index, base vertex, base instance
    const GLuint commands[8][5] = {
        {8, 1, 0, 0, 0},    // drawn on its own (it reports the state's errors)
        {0, 1, 8, 0, 0},    // empty
        {8, 1, 8, 0, 0},    // batch of two
        {8, 1, 16, 0, 0},
        {8, 2, 24, 0, 0},   // two instances: on its own
        {4, 1, 32, 0, 0},   // one patch: a new batch
        {8, 1, 40, 0, 0},   // two patches again: a new batch
        {8, 0, 0, 0, 0},    // no instances
    };
    GLuint vao = 0, buffers[3] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(3, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(v.size() * sizeof(float)), v.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * 4), indices.data(), GL_STATIC_DRAW);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffers[2]);
    glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(commands), commands, GL_STATIC_DRAW);
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    for (const char* vs : {plainVs, drawIdVs}) {
        GLuint p = link({vs, tcs, tes, nullptr, fs});
        glUseProgram(p);
        std::vector<uint8_t> images[2];
        unsigned long long tessellated[2] = {};
        for (int separate = 0; separate < 2; ++separate) {
            glClearColor(0, 0, 0, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            gpu::Counters counters;
            if (separate) {
                // Each command on its own, keeping its gl_DrawID: a multi-draw
                // of it after empty commands.
                for (int i = 0; i < 8; ++i) {
                    GLuint one[8][5] = {};
                    for (int k = 0; k <= i; ++k) one[k][1] = 1;
                    std::memcpy(one[i], commands[i], sizeof(one[i]));
                    GLuint scratch = 0;
                    glGenBuffers(1, &scratch);
                    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, scratch);
                    glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(one), one, GL_STATIC_DRAW);
                    glMultiDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_INT, nullptr, i + 1, 0);
                    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffers[2]);
                    glDeleteBuffers(1, &scratch);
                }
            } else {
                glMultiDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_INT, nullptr, 8, 0);
            }
            tessellated[separate] = counters["tessMetal"] + counters["tessCpu"];
            images[separate] = gpu::readRGBA8(0, 0, 64, 64);
        }
        CHECK_GL();
        int drawn = 0, different = 0;
        for (size_t i = 0; i < images[0].size(); i += 4) {
            drawn += images[1][i + 3] != 0;
            different += !gpu::near(&images[0][i], &images[1][i], 1);
        }
        if (different) std::fprintf(stderr, "  %s: %d of 4096 pixels differ\n", vs == plainVs ? "batched" : "gl_DrawID", different);
        CHECK_EQ(different, 0);
        CHECK(drawn > 400);
        CHECK_EQ(tessellated[1], 6ull);  // the six commands that draw, one by one
        // Batched: the first command, the batch of two, the two-instance
        // command and the two one-command batches; with gl_DrawID, six draws.
        CHECK_EQ(tessellated[0], vs == plainVs ? 5ull : 6ull);
        glDeleteProgram(p);
    }
    glDeleteBuffers(3, buffers);
    glDeleteVertexArrays(1, &vao);
}

GPU_TEST_VERSION(gpu_tess_multi_draw_batches_base_instances, 46) {
    // Commands that differ only in their base instance batch too (Foundation
    // gives each terrain tile one, issue #12): each command's vertices are
    // captured with its own instance attributes (divisor 1), and the image
    // is the one of drawing every command on its own.
    const char* vs = R"(#version 460 core
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 instance;  // xy offset, z shade
out vec2 pos;
out float shadeIn;
void main() { pos = position + instance.xy; shadeIn = instance.z; })";
    const char* tcs = R"(#version 460 core
layout(vertices = 4) out;
in vec2 pos[];
in float shadeIn[];
out vec2 cp[];
patch out float shade;
void main() {
    cp[gl_InvocationID] = pos[gl_InvocationID];
    shade = shadeIn[0];
    for (int i = 0; i < 4; ++i) gl_TessLevelOuter[i] = 3.0;
    gl_TessLevelInner[0] = 3.0; gl_TessLevelInner[1] = 3.0;
})";
    const char* tes = R"(#version 460 core
layout(quads, equal_spacing, ccw) in;
in vec2 cp[];
patch in float shade;
out vec4 color;
void main() {
    vec2 p = mix(mix(cp[0], cp[1], gl_TessCoord.x), mix(cp[3], cp[2], gl_TessCoord.x), gl_TessCoord.y);
    gl_Position = vec4(p, 0.0, 1.0);
    color = vec4(shade, gl_TessCoord.y, 0.5, 1.0);
})";
    const char* fs = "#version 460 core\nin vec4 color; out vec4 o; void main() { o = color; }\n";
    // One quad patch at the origin; eight instances place and shade it.
    const float quad[8] = {0, 0, 0.3f, 0, 0.3f, 0.3f, 0, 0.3f};
    float instances[8][4];
    for (int i = 0; i < 8; ++i) {
        instances[i][0] = -0.95f + 0.45f * static_cast<float>(i % 4);
        instances[i][1] = -0.8f + 0.9f * static_cast<float>(i / 4);
        instances[i][2] = 0.1f + 0.1f * static_cast<float>(i);
        instances[i][3] = 1.0f;
    }
    const GLuint indices[4] = {0, 1, 2, 3};
    // count, instances, first index, base vertex, base instance
    const GLuint commands[7][5] = {
        {4, 1, 0, 0, 7},  // on its own (it reports the state's errors)
        {4, 1, 0, 0, 0},  // a batch of five, each its own base instance
        {4, 0, 0, 0, 1},  // empty
        {4, 1, 0, 0, 2},
        {4, 1, 0, 0, 3},
        {4, 1, 0, 0, 5},
        {4, 1, 0, 0, 6},
    };
    GLuint vao = 0, buffers[4] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(4, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(instances), instances, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[2]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffers[3]);
    glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(commands), commands, GL_STATIC_DRAW);
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    GLuint p = link({vs, tcs, tes, nullptr, fs});
    glUseProgram(p);
    std::vector<uint8_t> images[2];
    unsigned long long tessellated[2] = {};
    for (int separate = 0; separate < 2; ++separate) {
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        gpu::Counters counters;
        if (separate) {
            for (size_t i = 0; i < 7; ++i)
                if (commands[i][1])
                    glDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_INT, reinterpret_cast<const void*>(i * sizeof(commands[0])));
        } else {
            glMultiDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_INT, nullptr, 7, 0);
        }
        tessellated[separate] = counters["tessMetal"] + counters["tessCpu"];
        images[separate] = gpu::readRGBA8(0, 0, 64, 64);
    }
    CHECK_GL();
    int drawn = 0, different = 0;
    for (size_t i = 0; i < images[0].size(); i += 4) {
        drawn += images[1][i + 3] != 0;
        different += !gpu::near(&images[0][i], &images[1][i], 1);
    }
    if (different) std::fprintf(stderr, "  %d of 4096 pixels differ\n", different);
    CHECK_EQ(different, 0);
    CHECK(drawn > 300);
    CHECK_EQ(tessellated[1], 6ull);
    CHECK_EQ(tessellated[0], 2ull);  // the first command, then one batch
    glDeleteProgram(p);
    glDeleteBuffers(4, buffers);
    glDeleteVertexArrays(1, &vao);
}

TESS_TEST(gpu_tess_primitives_generated) {
    // Every outer and inner level 1: one triangle per patch.
    const char* tes = R"(#version 400 core
layout(triangles) in;
void main() { gl_Position = vec4(gl_TessCoord, 1.0); })";
    const char* fs = R"(#version 400 core
out vec4 o; void main() { o = vec4(1.0); })";
    GLuint p = link({kVertexIdVs, nullptr, tes, nullptr, fs});
    GLuint vao = 0, query = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenQueries(1, &query);
    glUseProgram(p);
    patchParameteri()(GL_PATCH_VERTICES, 3);
    glBeginQuery(GL_PRIMITIVES_GENERATED, query);
    glDrawArrays(GL_PATCHES, 0, 11);  // three patches; the last two vertices are dropped
    glEndQuery(GL_PRIMITIVES_GENERATED);
    GLuint generated = 0;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &generated);
    CHECK_EQ(generated, 3u);
    CHECK_GL();
    glDeleteQueries(1, &query);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_validation_and_queries) {
    const char* tcs = R"(#version 400 core
layout(vertices = 3) out;
void main() { gl_TessLevelOuter[0] = 1.0; })";
    const char* tes = R"(#version 400 core
layout(quads, fractional_even_spacing, cw, point_mode) in;
void main() { gl_Position = vec4(0.0); })";
    const char* fs = R"(#version 400 core
out vec4 o; void main() { o = vec4(1.0); })";
    GLuint p = link({kVertexIdVs, tcs, tes, nullptr, fs});
    GLint value = 0;
    glGetProgramiv(p, GL_TESS_CONTROL_OUTPUT_VERTICES, &value);
    CHECK_EQ(value, 3);
    glGetProgramiv(p, GL_TESS_GEN_MODE, &value);
    CHECK_EQ(value, GL_QUADS);
    glGetProgramiv(p, GL_TESS_GEN_SPACING, &value);
    CHECK_EQ(value, GL_FRACTIONAL_EVEN);
    glGetProgramiv(p, GL_TESS_GEN_VERTEX_ORDER, &value);
    CHECK_EQ(value, GL_CW);
    glGetProgramiv(p, GL_TESS_GEN_POINT_MODE, &value);
    CHECK_EQ(value, GL_TRUE);
    CHECK_GL();
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glUseProgram(p);
    glDrawArrays(GL_TRIANGLES, 0, 3);  // a tessellation program draws patches only
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    GLuint plain = gpu::program(kVertexIdVs, fs);
    glUseProgram(plain);
    glDrawArrays(GL_PATCHES, 0, 3);  // patches need a tessellation evaluation shader
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    patchParameteri()(GL_PATCH_VERTICES, 0);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    patchParameteri()(GL_PATCH_VERTICES, 33);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    // A control shader without an evaluation shader does not link.
    GLuint lone = glCreateProgram();
    for (auto [type, source] : {std::pair<GLenum, const char*>{GL_VERTEX_SHADER, kVertexIdVs}, {GL_TESS_CONTROL_SHADER, tcs}}) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &source, nullptr);
        glCompileShader(s);
        glAttachShader(lone, s);
        glDeleteShader(s);
    }
    glLinkProgram(lone);
    glGetProgramiv(lone, GL_LINK_STATUS, &value);
    CHECK_EQ(value, GL_FALSE);
    glDeleteProgram(lone);
    glDeleteProgram(plain);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_instanced_elements) {
    // Instanced, indexed patches with a base vertex: each instance runs the
    // whole pipeline again; gl_PrimitiveID restarts at 0 for every instance.
    const char* vs = R"(#version 400 core
out float vid;
void main() { vid = float(gl_VertexID) + 100.0 * float(gl_InstanceID); gl_Position = vec4(0.0); })";
    const char* tcs = R"(#version 400 core
layout(vertices = 2) out;
in float vid[];
out float v[];
patch out float primitive;
void main() {
    v[gl_InvocationID] = vid[gl_InvocationID];
    primitive = float(gl_PrimitiveID);
    gl_TessLevelOuter[0] = 1.0; gl_TessLevelOuter[1] = 1.0;
})";
    const char* tes = R"(#version 400 core
layout(isolines, point_mode) in;
in float v[];
patch in float primitive;
out vec3 result;
void main() { result = vec3(v[0], v[1], primitive); gl_Position = vec4(0.0); })";
    GLuint p = link({vs, tcs, tes, nullptr, nullptr}, {"result"});
    GLuint vao = 0, indices = 0, buffer = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    const GLushort elements[4] = {3, 1, 0, 2};
    glGenBuffers(1, &indices);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indices);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(elements), elements, GL_STATIC_DRAW);
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER, buffer);
    glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER, 3 * 16 * 4, nullptr, GL_STATIC_READ);
    glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, 0, buffer);
    glUseProgram(p);
    patchParameteri()(GL_PATCH_VERTICES, 2);
    auto drawElementsInstancedBaseVertex = reinterpret_cast<PFN_glDrawElementsInstancedBaseVertex>(
        wmgl_get_proc_address("glDrawElementsInstancedBaseVertex"));
    glEnable(GL_RASTERIZER_DISCARD);
    glBeginTransformFeedback(GL_POINTS);
    drawElementsInstancedBaseVertex(GL_PATCHES, 4, GL_UNSIGNED_SHORT, nullptr, 2, 10);
    glEndTransformFeedback();
    glDisable(GL_RASTERIZER_DISCARD);
    CHECK_GL();
    float data[3 * 16] = {};
    glGetBufferSubData(GL_TRANSFORM_FEEDBACK_BUFFER, 0, sizeof(data), data);
    // Two patches per instance, two points per patch, in patch order.
    const float want[4][3] = {{13, 11, 0}, {10, 12, 1}, {113, 111, 0}, {110, 112, 1}};
    for (int patch = 0; patch < 4; ++patch)
        for (int point = 0; point < 2; ++point)
            for (int c = 0; c < 3; ++c) CHECK_EQ(data[(patch * 2 + point) * 3 + c], want[patch][c]);
    glDeleteBuffers(1, &buffer);
    glDeleteBuffers(1, &indices);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

GPU_TEST_VERSION(gpu_tess_multi_draw_gpu_written_commands, 46) {
    // Commands a compute shader writes (Foundation's culled terrain, issue
    // #12) draw without the CPU reading them (DrawState::drawPatchesIndirectGpu,
    // after a first draw that sizes its buffers): the image is the one of
    // drawing each command on its own. Empty commands, one with no
    // instances, two patches, two instances (instance attributes), a base
    // vertex, a count that is not a whole number of patches and an
    // out-of-range command; 32- and 16-bit indices.
    const char* vs = R"(#version 460 core
layout(location = 0) in vec2 position;
layout(location = 1) in vec4 instance;  // xy offset, z shade
out vec2 pos;
out float shadeIn;
void main() { pos = position + instance.xy; shadeIn = instance.z; })";
    const char* tcs = R"(#version 460 core
layout(vertices = 4) out;
in vec2 pos[];
in float shadeIn[];
out vec2 cp[];
patch out float shade;
void main() {
    cp[gl_InvocationID] = pos[gl_InvocationID];
    shade = shadeIn[0];
    for (int i = 0; i < 4; ++i) gl_TessLevelOuter[i] = 2.0 + shadeIn[0] * 4.0;
    gl_TessLevelInner[0] = 3.0; gl_TessLevelInner[1] = 3.0;
})";
    const char* tes = R"(#version 460 core
layout(quads, fractional_odd_spacing, ccw) in;
in vec2 cp[];
patch in float shade;
out vec4 color;
void main() {
    vec2 p = mix(mix(cp[0], cp[1], gl_TessCoord.x), mix(cp[3], cp[2], gl_TessCoord.x), gl_TessCoord.y);
    gl_Position = vec4(p, 0.0, 1.0);
    color = vec4(shade, gl_TessCoord.x, gl_TessCoord.y, 1.0);
})";
    const char* fs = "#version 460 core\nin vec4 color; out vec4 o; void main() { o = color; }\n";
    const char* cs = R"(#version 460 core
layout(local_size_x = 64) in;
layout(std430, binding = 0) readonly buffer Source { uint source[]; };
layout(std430, binding = 1) writeonly buffer Commands { uint commands[]; };
uniform uint words;
void main() { if (gl_GlobalInvocationID.x < words) commands[gl_GlobalInvocationID.x] = source[gl_GlobalInvocationID.x]; })";
    // Five small quads (4 vertices each); eight instances place and shade them.
    std::vector<float> v;
    for (int q = 0; q < 5; ++q) {
        const float d = 0.02f * static_cast<float>(q), s = 0.4f;
        const float quad[8] = {d, 0, s + d, 0, s + d, s, d, s};
        v.insert(v.end(), quad, quad + 8);
    }
    float instances[8][4];
    for (int i = 0; i < 8; ++i) {
        instances[i][0] = -0.95f + 0.45f * static_cast<float>(i % 4);
        instances[i][1] = -0.9f + 0.85f * static_cast<float>(i / 4);
        instances[i][2] = 0.1f + 0.1f * static_cast<float>(i);
        instances[i][3] = 1.0f;
    }
    // count, instances, first index, base vertex, base instance
    const GLuint commands[9][5] = {
        {4, 1, 0, 0, 0},     // quad 0
        {0, 1, 0, 0, 1},     // empty
        {8, 1, 4, 0, 1},     // quads 1 and 2: two patches
        {4, 2, 12, 0, 2},    // quad 3, two instances (2 and 3)
        {4, 1, 0, 16, 4},    // quad 4 through a base vertex
        {6, 1, 16, 0, 5},    // quad 4 again: the last two indices make no patch
        {4, 1, 1000, 0, 6},  // out of range: nothing
        {4, 0, 0, 0, 7},     // no instances
        {4, 1, 8, 0, 7},     // quad 2
    };
    GLuint vao = 0, buffers[5] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(5, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(v.size() * sizeof(float)), v.data(), GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(instances), instances, GL_STATIC_DRAW);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glVertexAttribDivisor(1, 1);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[3]);  // the commands, as the GPU will copy them
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(commands), commands, GL_STATIC_DRAW);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffers[4]);
    glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(commands), nullptr, GL_DYNAMIC_DRAW);
    glPatchParameteri(GL_PATCH_VERTICES, 4);
    GLuint copy = glCreateProgram();
    {
        GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
        glShaderSource(shader, 1, &cs, nullptr);
        glCompileShader(shader);
        glAttachShader(copy, shader);
        glLinkProgram(copy);
        glDeleteShader(shader);
    }
    GLuint p = link({vs, tcs, tes, nullptr, fs});
    for (GLenum type : {GL_UNSIGNED_INT, GL_UNSIGNED_SHORT}) {
        std::vector<GLuint> indices(20);
        for (GLuint i = 0; i < 20; ++i) indices[i] = i;
        std::vector<GLushort> shorts(indices.begin(), indices.end());
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[2]);
        if (type == GL_UNSIGNED_INT)
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(indices.size() * 4), indices.data(), GL_STATIC_DRAW);
        else
            glBufferData(GL_ELEMENT_ARRAY_BUFFER, static_cast<GLsizeiptr>(shorts.size() * 2), shorts.data(), GL_STATIC_DRAW);
        // Reference: each command on its own, read on the CPU.
        GLuint reference = 0;
        glGenBuffers(1, &reference);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, reference);
        glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(commands), commands, GL_STATIC_DRAW);
        glUseProgram(p);
        glClearColor(0, 0, 0, 0);
        glClear(GL_COLOR_BUFFER_BIT);
        for (size_t i = 0; i < 9; ++i)
            glDrawElementsIndirect(GL_PATCHES, type, reinterpret_cast<const void*>(i * sizeof(commands[0])));
        const std::vector<uint8_t> expected = gpu::readRGBA8(0, 0, 64, 64);
        glDeleteBuffers(1, &reference);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, buffers[4]);
        // Three frames of: copy the commands on the GPU, then draw them; the
        // first draw of the multi-draw sizes its buffers on the CPU path.
        std::vector<uint8_t> image;
        unsigned long long gpuDraws = 0;
        for (int frame = 0; frame < 3; ++frame) {
            glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(copy);
            glUniform1ui(glGetUniformLocation(copy, "words"), 45u);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[3]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[4]);
            glDispatchCompute(1, 1, 1);
            glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
            glUseProgram(p);
            gpu::Counters counters;
            glMultiDrawElementsIndirect(GL_PATCHES, type, nullptr, 9, 0);
            gpuDraws = counters["tessMdiGpu"];
            image = gpu::readRGBA8(0, 0, 64, 64);
        }
        CHECK_GL();
        CHECK_EQ(gpuDraws, 1ull);
        int drawn = 0, different = 0;
        for (size_t i = 0; i < expected.size(); i += 4) {
            drawn += expected[i + 3] != 0;
            different += !gpu::near(&expected[i], &image[i], 1);
        }
        if (different) std::fprintf(stderr, "  %s indices: %d of 4096 pixels differ\n", type == GL_UNSIGNED_INT ? "32-bit" : "16-bit", different);
        CHECK_EQ(different, 0);
        if (drawn <= 600) std::fprintf(stderr, "  %d pixels drawn\n", drawn);
        CHECK(drawn > 600);
    }
    {
        // Commands that all draw nothing (everything culled): after the
        // first draw sizes the buffers, the GPU draws them with no wait.
        const std::vector<GLuint> none(45, 0);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[3]);
        glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, static_cast<GLsizeiptr>(none.size() * 4), none.data());
        unsigned long long gpuDraws = 0, waits = 0;
        for (int frame = 0; frame < 3; ++frame) {
            glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(copy);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffers[3]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, buffers[4]);
            glDispatchCompute(1, 1, 1);
            glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
            glUseProgram(p);
            gpu::Counters counters;
            glMultiDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_SHORT, nullptr, 8, 0);  // a call site of its own
            gpuDraws = counters["tessMdiGpu"];
            waits = counters["waits"];
        }
        CHECK_GL();
        CHECK_EQ(gpuDraws, 1ull);
        CHECK_EQ(waits, 0ull);
        std::vector<uint8_t> image = gpu::readRGBA8(0, 0, 64, 64);
        int drawn = 0;
        for (size_t i = 0; i < image.size(); i += 4) drawn += image[i + 3] != 0;
        CHECK_EQ(drawn, 0);
    }
    {
        // Commands all culled when the site is sized, then all drawn at once
        // (a view turned onto Foundation's terrain): every patch is drawn.
        // 80 commands of one patch are 320 vertices, past the 256 such a
        // site got; the last 16 draw where the first 64 do not.
        constexpr int kCommands = 80;
        std::vector<GLuint> visible(kCommands * 5, 0), culled(kCommands * 5, 0);
        for (int c = 0; c < kCommands; ++c) {
            const GLuint q = c < 64 ? 0 : static_cast<GLuint>(c - 64) % 5, i = c < 64 ? 0 : static_cast<GLuint>(c - 64) % 8;
            const GLuint command[5] = {4, 1, q * 4, 0, i};
            std::copy(command, command + 5, visible.begin() + c * 5);
        }
        const GLsizeiptr bytes = static_cast<GLsizeiptr>(visible.size() * 4);
        GLuint more[3] = {};  // the commands the GPU copies, the copy, the reference's
        glGenBuffers(3, more);
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, more[0]);
        glBufferData(GL_SHADER_STORAGE_BUFFER, bytes, culled.data(), GL_DYNAMIC_DRAW);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, more[1]);
        glBufferData(GL_DRAW_INDIRECT_BUFFER, bytes, nullptr, GL_DYNAMIC_DRAW);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, more[2]);
        glBufferData(GL_DRAW_INDIRECT_BUFFER, bytes, visible.data(), GL_STATIC_DRAW);
        glUseProgram(p);
        glClear(GL_COLOR_BUFFER_BIT);
        for (int c = 0; c < kCommands; ++c)
            glDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_SHORT, reinterpret_cast<const void*>(static_cast<uintptr_t>(c) * 20));
        const std::vector<uint8_t> expected = gpu::readRGBA8(0, 0, 64, 64);
        glBindBuffer(GL_DRAW_INDIRECT_BUFFER, more[1]);
        std::vector<uint8_t> image;
        unsigned long long gpuDraws = 0;
        for (int frame = 0; frame < 3; ++frame) {
            if (frame == 2) {
                glBindBuffer(GL_SHADER_STORAGE_BUFFER, more[0]);
                glBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, bytes, visible.data());
            }
            glClear(GL_COLOR_BUFFER_BIT);
            glUseProgram(copy);
            glUniform1ui(glGetUniformLocation(copy, "words"), static_cast<GLuint>(visible.size()));
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, more[0]);
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, more[1]);
            glDispatchCompute((static_cast<GLuint>(visible.size()) + 63) / 64, 1, 1);
            glMemoryBarrier(GL_COMMAND_BARRIER_BIT);
            glUseProgram(p);
            gpu::Counters counters;
            glMultiDrawElementsIndirect(GL_PATCHES, GL_UNSIGNED_SHORT, nullptr, kCommands, 0);
            gpuDraws = counters["tessMdiGpu"];
            image = gpu::readRGBA8(0, 0, 64, 64);
        }
        CHECK_GL();
        CHECK_EQ(gpuDraws, 1ull);
        int different = 0;
        for (size_t i = 0; i < expected.size(); i += 4) different += !gpu::near(&image[i], &expected[i], 1);
        if (different) std::fprintf(stderr, "  turned onto culled commands: %d of 4096 pixels differ\n", different);
        CHECK_EQ(different, 0);
        glDeleteBuffers(3, more);
    }
    glDeleteProgram(p);
    glDeleteProgram(copy);
    glDeleteBuffers(5, buffers);
    glDeleteVertexArrays(1, &vao);
}

GPU_TEST_VERSION(gpu_tess_image_atomics_every_stage, 42) {
    // Each stage of a tessellation + geometry pipeline adds its own amount
    // to one texel of a 20-byte buffer image: 1 vertex, 1 control
    // invocation, 3 domain points, 3 geometry invocations and 3 fragments.
    const char* vs = R"(#version 420 core
layout(location = 0) in vec4 position;
layout(r32i) coherent uniform iimageBuffer counts;
void main() { gl_Position = position; imageAtomicAdd(counts, 0, 1); })";
    const char* tcs = R"(#version 420 core
layout(vertices = 1) out;
layout(r32i) coherent uniform iimageBuffer counts;
void main() {
    gl_out[gl_InvocationID].gl_Position = gl_in[0].gl_Position;
    gl_TessLevelInner[0] = 1.0; gl_TessLevelInner[1] = 1.0;
    gl_TessLevelOuter[0] = 1.0; gl_TessLevelOuter[1] = 1.0; gl_TessLevelOuter[2] = 1.0; gl_TessLevelOuter[3] = 1.0;
    imageAtomicAdd(counts, 1, 1);
})";
    const char* tes = R"(#version 420 core
layout(triangles, point_mode) in;
layout(r32i) coherent uniform iimageBuffer counts;
void main() { imageAtomicAdd(counts, 2, 1); gl_Position = gl_in[0].gl_Position; })";
    const char* gs = R"(#version 420 core
layout(points) in;
layout(points, max_vertices = 1) out;
layout(r32i) coherent uniform iimageBuffer counts;
void main() { imageAtomicAdd(counts, 3, 1); gl_Position = gl_in[0].gl_Position; EmitVertex(); })";
    const char* fs = R"(#version 420 core
layout(location = 0) out vec4 o;
layout(r32i) coherent uniform iimageBuffer counts;
void main() { imageAtomicAdd(counts, 4, 1); o = vec4(0.0, 1.0, 0.0, 1.0); })";
    Stages stages;
    stages.vs = vs;
    stages.tcs = tcs;
    stages.tes = tes;
    stages.gs = gs;
    stages.fs = fs;
    GLuint p = link(stages);
    glUseProgram(p);
    glUniform1i(glGetUniformLocation(p, "counts"), 0);
    GLuint buffer = 0, tex = 0;
    const GLint zero[5] = {};
    glGenBuffers(1, &buffer);
    glBindBuffer(GL_TEXTURE_BUFFER, buffer);
    glBufferData(GL_TEXTURE_BUFFER, sizeof(zero), zero, GL_STATIC_DRAW);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_BUFFER, tex);
    glTexBuffer(GL_TEXTURE_BUFFER, GL_R32I, buffer);
    glBindTexture(GL_TEXTURE_BUFFER, 0);
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32I);
    const float position[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    GLuint vao = 0, vbo = 0, ebo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(position), position, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 4, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    const GLushort index = 0;
    glGenBuffers(1, &ebo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(index), &index, GL_STATIC_DRAW);
    patchParameteri()(GL_PATCH_VERTICES, 1);
    glDrawElementsInstancedBaseVertex(GL_PATCHES, 1, GL_UNSIGNED_SHORT, nullptr, 1, 0);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    CHECK_GL();
    GLint counts[5] = {};
    glBindBuffer(GL_TEXTURE_BUFFER, buffer);
    glGetBufferSubData(GL_TEXTURE_BUFFER, 0, sizeof(counts), counts);
    CHECK_EQ(counts[0], 1);
    CHECK_EQ(counts[1], 1);
    CHECK_EQ(counts[2], 3);
    CHECK_EQ(counts[3], 3);
    CHECK_EQ(counts[4], 3);  // three points at the window's center
    glDeleteBuffers(1, &ebo);
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &buffer);
    glDeleteProgram(p);
}

TESS_TEST(gpu_tess_struct_block_members_and_arrays) {
    // Struct-typed block members (arrays of structs too) and per-patch structs are
    // stored field by field.
    const char* vs = R"(#version 400 core
struct S { float a; vec2 b; };
out Blk { S s; } blk;
out Arr { S e[2]; } arr;
void main() {
    float v = float(gl_VertexID);
    blk.s.a = v; blk.s.b = vec2(10.0 * v, 0.0);
    arr.e[0].a = 100.0 * v; arr.e[1].b = vec2(0.0, 1000.0 * v);
    gl_Position = vec4(0.0);
})";
    const char* tcs = R"(#version 400 core
struct S { float a; vec2 b; };
struct P { S inner; float k; };
layout(vertices = 3) out;
in Blk { S s; } blk[];
in Arr { S e[2]; } arr[];
out Out { S s; } o[];
patch out P ps;
void main() {
    o[gl_InvocationID].s.a = blk[gl_InvocationID].s.a + arr[gl_InvocationID].e[0].a;
    o[gl_InvocationID].s.b = blk[gl_InvocationID].s.b + arr[gl_InvocationID].e[1].b;
    if (gl_InvocationID == 0) { ps.inner.a = 0.5; ps.k = 0.25; }
    gl_TessLevelInner[0] = 1.0;
    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 1.0;
})";
    const char* tes = R"(#version 400 core
struct S { float a; vec2 b; };
struct P { S inner; float k; };
layout(triangles, equal_spacing, point_mode) in;
in Out { S s; } o[];
patch in P ps;
out float result;
void main() {
    int i = gl_TessCoord.x > 0.5 ? 0 : gl_TessCoord.y > 0.5 ? 1 : 2;
    result = o[i].s.a + o[i].s.b.x + o[i].s.b.y + ps.inner.a + ps.k;
    gl_Position = vec4(0.0);
})";
    GLuint p = link({vs, tcs, tes, nullptr, nullptr}, {"result"});
    GLuint primitives = 0;
    const std::vector<float> data = capture(p, GL_POINTS, 3, 3, 8, &primitives);
    CHECK_EQ(primitives, 3u);
    // Vertex v: a = v + 100v, b = (10v, 1000v) -> 1111v, plus 0.75 per patch.
    std::multiset<int> got, want = {milli(0.75f), milli(1111.75f), milli(2222.75f)};
    for (GLuint i = 0; i < std::min(primitives, 3u); ++i) got.insert(milli(data[i]));
    CHECK(got == want);
    if (got != want)
        for (GLuint i = 0; i < std::min(primitives, 3u); ++i) std::fprintf(stderr, "  result %g\n", data[i]);
    glDeleteProgram(p);
    CHECK_GL();
}

TESS_TEST(gpu_tess_patch_block_arrays) {
    // An array of per-patch blocks: each element's members are stored apart.
    const char* tcs = R"(#version 400 core
layout(vertices = 1) out;
patch out B { float v; vec2 w; } b[2];
void main() {
    b[0].v = 1.0; b[0].w = vec2(10.0, 0.0);
    b[1].v = 100.0; b[1].w = vec2(0.0, 1000.0);
    gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = 1.0;
})";
    const char* tes = R"(#version 400 core
layout(isolines, point_mode) in;
patch in B { float v; vec2 w; } b[2];
out float result;
void main() { result = b[0].v + b[0].w.x + b[1].v + b[1].w.y; gl_Position = vec4(0.0); })";
    GLuint p = link({kVertexIdVs, tcs, tes, nullptr, nullptr}, {"result"});
    GLuint primitives = 0;
    const std::vector<float> data = capture(p, GL_POINTS, 1, 1, 4, &primitives);
    CHECK(primitives >= 1u);
    CHECK_EQ(milli(data[0]), milli(1111.0f));
    if (milli(data[0]) != milli(1111.0f)) std::fprintf(stderr, "  result %g\n", data[0]);
    glDeleteProgram(p);
    CHECK_GL();
}

// The draws of a multi-draw command of patches are drawn as one, and the
// vertex stage runs in the control kernel (shader/geometry_mesh.h), which
// fetches the attributes itself: from a buffer whose stride and offsets are
// not multiples of four, an unsigned byte into a signed input, and with the
// vertex stage's storage and uniform blocks next to the control stage's.
GPU_TEST_VERSION(gpu_tess_multi_draw_vertex_stage_in_kernel, 43) {
    const char* vs = R"(#version 430 core
layout(location = 0) in uvec2 position;
layout(location = 1) in int which;
layout(std430, binding = 3) readonly buffer Colors { vec4 colors[]; };
uniform Scale { vec4 scale; };
out vec4 vcolor;
void main() {
    vcolor = colors[which] * scale;
    gl_Position = vec4(vec2(position) / 32767.5 - 1.0, 0.0, 1.0);
})";
    const char* tcs = R"(#version 430 core
layout(vertices = 3) out;
uniform Levels { vec4 levels; };
in vec4 vcolor[];
out vec4 ccolor[];
void main() {
    ccolor[gl_InvocationID] = vcolor[gl_InvocationID];
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    gl_TessLevelOuter[0] = levels.x; gl_TessLevelOuter[1] = levels.x; gl_TessLevelOuter[2] = levels.x;
    gl_TessLevelInner[0] = levels.y;
})";
    const char* tes = R"(#version 430 core
layout(triangles, fractional_odd_spacing, ccw) in;
in vec4 ccolor[];
out vec4 color;
void main() {
    gl_Position = gl_TessCoord.x * gl_in[0].gl_Position + gl_TessCoord.y * gl_in[1].gl_Position + gl_TessCoord.z * gl_in[2].gl_Position;
    color = gl_TessCoord.x * ccolor[0] + gl_TessCoord.y * ccolor[1] + gl_TessCoord.z * ccolor[2];
})";
    const char* fs = R"(#version 430 core
in vec4 color; out vec4 o; void main() { o = color; })";
    GLuint p = link({vs, tcs, tes, nullptr, fs});
    glUseProgram(p);
#pragma pack(push, 1)
    struct Vertex {
        uint16_t position[2];
        uint8_t which;
    };
#pragma pack(pop)
    CHECK(sizeof(Vertex) == 5);
    // Three quads of four vertices each: the window's thirds, colours 1, 2 and 3.
    Vertex v[12];
    for (int q = 0; q < 3; ++q) {
        const uint16_t x0 = static_cast<uint16_t>(q * 65535 / 3), x1 = static_cast<uint16_t>((q + 1) * 65535 / 3);
        const uint16_t xy[4][2] = {{x0, 0}, {x1, 0}, {x0, 65535}, {x1, 65535}};
        for (int i = 0; i < 4; ++i) v[q * 4 + i] = {{xy[i][0], xy[i][1]}, static_cast<uint8_t>(q + 1)};
    }
    const uint16_t indices[6] = {0, 1, 2, 2, 1, 3};
    const float colors[4][4] = {{9, 9, 9, 9}, {2, 0, 0, 2}, {0, 2, 0, 2}, {2, 2, 0, 2}};
    const float scale[4] = {0.5f, 0.5f, 0.5f, 0.5f}, levels[4] = {3, 3, 0, 0};
    GLuint vao = 0, buffers[5] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(5, buffers);
    glBindBuffer(GL_ARRAY_BUFFER, buffers[0]);
    glBufferData(GL_ARRAY_BUFFER, sizeof(v), v, GL_STATIC_DRAW);
    glVertexAttribIPointer(0, 2, GL_UNSIGNED_SHORT, sizeof(Vertex), nullptr);
    glVertexAttribIPointer(1, 1, GL_UNSIGNED_BYTE, sizeof(Vertex), reinterpret_cast<void*>(4));
    glEnableVertexAttribArray(0);
    glEnableVertexAttribArray(1);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, buffers[1]);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(indices), indices, GL_STATIC_DRAW);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, buffers[2]);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(colors), colors, GL_STATIC_DRAW);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, buffers[2]);
    const float* blocks[2] = {scale, levels};
    const char* names[2] = {"Scale", "Levels"};
    for (int i = 0; i < 2; ++i) {
        glBindBuffer(GL_UNIFORM_BUFFER, buffers[3 + i]);
        glBufferData(GL_UNIFORM_BUFFER, 16, blocks[i], GL_STATIC_DRAW);
        glUniformBlockBinding(p, glGetUniformBlockIndex(p, names[i]), static_cast<GLuint>(i) + 4);
        glBindBufferBase(GL_UNIFORM_BUFFER, static_cast<GLuint>(i) + 4, buffers[3 + i]);
    }
    patchParameteri()(GL_PATCH_VERTICES, 3);
    glClearColor(0, 0, 1, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    const GLsizei counts[3] = {6, 6, 6};
    const void* const offsets[3] = {nullptr, nullptr, nullptr};
    const GLint bases[3] = {0, 4, 8};
    glMultiDrawElementsBaseVertex(GL_PATCHES, counts, GL_UNSIGNED_SHORT, offsets, 3, bases);
    CHECK_GL();
    const uint8_t want[3][4] = {{255, 0, 0, 255}, {0, 255, 0, 255}, {255, 255, 0, 255}};
    for (int q = 0; q < 3; ++q)
        for (int y : {4, 32, 60}) CHECK(gpu::near(gpu::readRGBA8(4 + q * 21 + 6, y, 1, 1).data(), want[q], 2));
    glDeleteBuffers(5, buffers);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
    CHECK_GL();
}
