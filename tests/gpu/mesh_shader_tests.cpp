// GL_EXT_mesh_shader (issue #138): task and mesh stages run as Metal object
// and mesh functions; their draws, queries, limits and errors.
#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>

#include "gpu.h"

namespace {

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

struct MeshCommands {
    PFN_glDrawMeshTasksEXT draw = proc<PFN_glDrawMeshTasksEXT>("glDrawMeshTasksEXT");
    PFN_glDrawMeshTasksIndirectEXT indirect = proc<PFN_glDrawMeshTasksIndirectEXT>("glDrawMeshTasksIndirectEXT");
    PFN_glMultiDrawMeshTasksIndirectEXT multi = proc<PFN_glMultiDrawMeshTasksIndirectEXT>("glMultiDrawMeshTasksIndirectEXT");
    PFN_glMultiDrawMeshTasksIndirectCountEXT count =
        proc<PFN_glMultiDrawMeshTasksIndirectCountEXT>("glMultiDrawMeshTasksIndirectCountEXT");
};

GLuint shader(GLenum type, const char* source, bool expectOk = true) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &source, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok && expectOk) {
        char log[4096] = {};
        glGetShaderInfoLog(s, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  compile failed:\n%s\n", log);
    }
    if (expectOk) CHECK(ok);
    return s;
}

// Links the given stages (null: absent); the link status in `linked`.
GLuint link(std::initializer_list<std::pair<GLenum, const char*>> stages, bool expectOk = true, GLint* linked = nullptr,
            bool separable = false) {
    GLuint p = glCreateProgram();
    if (separable) glProgramParameteri(p, GL_PROGRAM_SEPARABLE, GL_TRUE);
    for (const auto& [type, source] : stages) {
        GLuint s = shader(type, source);
        glAttachShader(p, s);
        glDeleteShader(s);
    }
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok && expectOk) {
        char log[8192] = {};
        glGetProgramInfoLog(p, sizeof(log), nullptr, log);
        std::fprintf(stderr, "  link failed:\n%s\n", log);
    }
    if (expectOk) CHECK(ok);
    if (linked) *linked = ok;
    return p;
}

bool pixelIs(int x, int y, uint8_t r, uint8_t g, uint8_t b, int tolerance = 2) {
    const std::vector<uint8_t> px = gpu::readRGBA8(x, y, 1, 1);
    const uint8_t want[4] = {r, g, b, 255};
    if (gpu::near(px.data(), want, tolerance)) return true;
    std::fprintf(stderr, "  at (%d, %d)\n", x, y);
    return false;
}

// A quad over the whole target as two triangles, per-vertex blue, and each
// primitive's index as a per-primitive output; gl_Position.z from a uniform.
const char* kQuadMesh = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(location = 0) out vec4 color[];
layout(location = 1) perprimitiveEXT flat out uint prim[];
uniform float depthZ;
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint i = gl_LocalInvocationIndex;
    vec2 p = vec2((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0);
    gl_MeshVerticesEXT[i].gl_Position = vec4(p, depthZ, 1.0);
    color[i] = vec4(0.0, 0.0, 1.0, 1.0);
    if (i < 2u) {
        gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
        prim[i] = i;
    }
})";

const char* kQuadFragment = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(location = 0) in vec4 color;
layout(location = 1) perprimitiveEXT flat in uint prim;
out vec4 o;
void main() { o = vec4(prim == 0u ? 1.0 : 0.0, prim == 1u ? 1.0 : 0.0, color.b, 1.0); })";

}  // namespace

// A mesh stage without a task stage: vertices, triangle indices, per-vertex
// and per-primitive outputs, GL's window orientation, depth and clip control.
GPU_TEST_VERSION(gpu_mesh_shader_draw, 46) {
    if (!advertised("GL_EXT_mesh_shader")) {
        std::fprintf(stderr, "  (no mesh shaders on this GPU)\n");
        return;
    }
    MeshCommands mesh;
    auto glCullFace = proc<PFN_glCullFace>("glCullFace");
    GLuint p = link({{GL_MESH_SHADER_EXT, kQuadMesh}, {GL_FRAGMENT_SHADER, kQuadFragment}});
    glUseProgram(p);
    const GLint depthZ = glGetUniformLocation(p, "depthZ");
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClearDepth(0.3);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    // z = -0.3 is depth 0.35 after GL's [-1, 1] to [0, 1] mapping: behind the clear.
    glUniform1f(depthZ, -0.3f);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 8, 0, 0, 0));
    // z = -0.5 is depth 0.25 (Metal would clip it unmapped).
    glUniform1f(depthZ, -0.5f);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    // Primitive 0 is the lower left half (GL's window origin), primitive 1 the upper right.
    CHECK(pixelIs(8, 8, 255, 0, 255));
    CHECK(pixelIs(56, 56, 0, 255, 255));
    // Both triangles wind counter-clockwise: back-face culling keeps them.
    glEnable(GL_CULL_FACE);
    glCullFace(GL_BACK);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 8, 255, 0, 255));
    glCullFace(GL_FRONT);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 8, 0, 0, 0));
    glDisable(GL_CULL_FACE);
    // GL_ARB_clip_control: the upper left origin flips the image; depth in [0, 1] as written.
    glClipControl(GL_UPPER_LEFT, GL_ZERO_TO_ONE);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUniform1f(depthZ, 0.25f);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 56, 255, 0, 255));
    CHECK(pixelIs(56, 8, 0, 255, 255));
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glUniform1f(depthZ, 0.35f);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 56, 0, 0, 0));
    glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
    glDisable(GL_DEPTH_TEST);
    // No work groups: nothing drawn, no error.
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(0, 1, 1);
    CHECK(pixelIs(8, 8, 0, 0, 0));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

namespace {

// Task work groups launch mesh work groups through the payload: task group
// t emits `groups` mesh groups, mesh group m of it draws strip
// payload.base + m of 8 vertical strips. Every task invocation counts itself
// in a storage buffer; the mesh stage reads a uniform block and a texture.
const char* kStripTask = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 2) in;
struct Strips { uint base; uint perGroup; };
taskPayloadSharedEXT Strips strips;
uniform uint groups;
layout(std430, binding = 0) buffer Counter { uint invocations; };
void main() {
    atomicAdd(invocations, 1u);
    if (gl_LocalInvocationIndex == 0u) {
        strips.base = gl_WorkGroupID.x * groups;
        strips.perGroup = groups;
    }
    barrier();
    EmitMeshTasksEXT(groups, 1u, 1u);
})";

const char* kStripMesh = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 1) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
struct Strips { uint base; uint perGroup; };
taskPayloadSharedEXT Strips strips;
layout(std140, binding = 1) uniform Tint { vec4 tint; };
uniform sampler2D blue;
layout(location = 0) out vec4 color[];
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint strip = strips.base + gl_WorkGroupID.x;
    float x0 = -1.0 + 0.25 * float(strip), x1 = x0 + 0.25;
    vec4 c = vec4(float(strip + 1u) / 8.0, tint.g, texelFetch(blue, ivec2(0), 0).b, 1.0);
    for (uint v = 0u; v < 4u; ++v) {
        gl_MeshVerticesEXT[v].gl_Position = vec4((v & 1u) != 0u ? x1 : x0, (v & 2u) != 0u ? 1.0 : -1.0, 0.0, 1.0);
        color[v] = c;
    }
    gl_PrimitiveTriangleIndicesEXT[0] = uvec3(0u, 1u, 2u);
    gl_PrimitiveTriangleIndicesEXT[1] = uvec3(1u, 3u, 2u);
})";

const char* kColorFragment = R"(#version 460
layout(location = 0) in vec4 color;
out vec4 o;
void main() { o = color; })";

}  // namespace

GPU_TEST_VERSION(gpu_mesh_task_shader, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    GLuint p = link({{GL_TASK_SHADER_EXT, kStripTask}, {GL_MESH_SHADER_EXT, kStripMesh}, {GL_FRAGMENT_SHADER, kColorFragment}});
    glUseProgram(p);
    glUniform1ui(glGetUniformLocation(p, "groups"), 4u);
    glUniform1i(glGetUniformLocation(p, "blue"), 0);
    GLuint counter = 0, tint = 0, tex = 0, vao = 0;
    glGenBuffers(1, &counter);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, counter);
    const uint32_t zero = 0;
    glBufferData(GL_SHADER_STORAGE_BUFFER, 4, &zero, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &tint);
    const float green[4] = {0.0f, 0.5f, 0.0f, 0.0f};
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, tint);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(green), green, GL_STATIC_DRAW);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    const uint8_t texel[4] = {0, 0, 255, 255};
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, 1, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, texel);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    // Two task groups of two invocations, four mesh groups each: 8 strips of 8 pixels.
    mesh.draw(2, 1, 1);
    CHECK_GL();
    for (int k = 0; k < 8; ++k) CHECK(pixelIs(8 * k + 4, 32, static_cast<uint8_t>((k + 1) * 255 / 8), 128, 255, 3));
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    uint32_t invocations = 0;
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, counter);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, 4, &invocations);
    CHECK_EQ(invocations, 4u);
    // One task group emitting two: the first two strips only.
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform1ui(glGetUniformLocation(p, "groups"), 2u);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(4, 32, 32, 128, 255, 3));
    CHECK(pixelIs(12, 32, 64, 128, 255, 3));
    CHECK(pixelIs(20, 32, 0, 0, 0));
    // A task group that emits no mesh groups draws nothing.
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform1ui(glGetUniformLocation(p, "groups"), 0u);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(4, 32, 0, 0, 0));
    CHECK_GL();
    // Program queries.
    GLint size[3] = {};
    glGetProgramiv(p, GL_TASK_WORK_GROUP_SIZE_EXT, size);
    CHECK(size[0] == 2 && size[1] == 1 && size[2] == 1);
    glGetProgramiv(p, GL_MESH_WORK_GROUP_SIZE_EXT, size);
    CHECK(size[0] == 1 && size[1] == 1 && size[2] == 1);
    GLint value = 0;
    glGetProgramiv(p, GL_MESH_VERTICES_OUT_EXT, &value);
    CHECK_EQ(value, 4);
    glGetProgramiv(p, GL_MESH_PRIMITIVES_OUT_EXT, &value);
    CHECK_EQ(value, 2);
    glGetProgramiv(p, GL_MESH_OUTPUT_TYPE_EXT, &value);
    CHECK_EQ(value, GL_TRIANGLES);
    // The uniform block is the mesh stage's only.
    const GLuint block = glGetUniformBlockIndex(p, "Tint");
    glGetActiveUniformBlockiv(p, block, GL_UNIFORM_BLOCK_REFERENCED_BY_MESH_SHADER_EXT, &value);
    CHECK_EQ(value, 1);
    glGetActiveUniformBlockiv(p, block, GL_UNIFORM_BLOCK_REFERENCED_BY_TASK_SHADER_EXT, &value);
    CHECK_EQ(value, 0);
    const GLuint groups = glGetProgramResourceIndex(p, GL_UNIFORM, "groups");
    const GLenum props[3] = {GL_REFERENCED_BY_TASK_SHADER_EXT, GL_REFERENCED_BY_MESH_SHADER_EXT, GL_REFERENCED_BY_FRAGMENT_SHADER};
    GLint refs[3] = {};
    glGetProgramResourceiv(p, GL_UNIFORM, groups, 3, props, 3, nullptr, refs);
    CHECK(refs[0] == 1 && refs[1] == 0 && refs[2] == 0);
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &tint);
    glDeleteBuffers(1, &counter);
    glDeleteProgram(p);
}

namespace {

// Mesh group x of draw d fills cell (x, d) of an 8 x 4 grid.
const char* kGridMesh = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 1) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(location = 0) out vec4 color[];
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint x = gl_WorkGroupID.x, y = uint(gl_DrawID);
    vec2 lo = vec2(-1.0 + 0.25 * float(x), -1.0 + 0.5 * float(y)), hi = lo + vec2(0.25, 0.5);
    for (uint v = 0u; v < 4u; ++v) {
        gl_MeshVerticesEXT[v].gl_Position = vec4((v & 1u) != 0u ? hi.x : lo.x, (v & 2u) != 0u ? hi.y : lo.y, 0.0, 1.0);
        color[v] = vec4(float(x + 1u) / 8.0, float(y + 1u) / 4.0, 1.0, 1.0);
    }
    gl_PrimitiveTriangleIndicesEXT[0] = uvec3(0u, 1u, 2u);
    gl_PrimitiveTriangleIndicesEXT[1] = uvec3(1u, 3u, 2u);
})";

// Which cells of the grid are drawn, and with the colour of their draw.
bool gridIs(const bool drawn[4][8]) {
    bool ok = true;
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 8; ++x) {
            const uint8_t r = drawn[y][x] ? static_cast<uint8_t>((x + 1) * 255 / 8) : 0;
            const uint8_t g = drawn[y][x] ? static_cast<uint8_t>((y + 1) * 255 / 4) : 0;
            const uint8_t b = drawn[y][x] ? 255 : 0;
            ok &= pixelIs(8 * x + 4, 16 * y + 8, r, g, b, 3);
        }
    return ok;
}

}  // namespace

// The indirect commands: one, several with a stride (each its gl_DrawID),
// and a count from PARAMETER_BUFFER.
GPU_TEST_VERSION(gpu_mesh_shader_indirect, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    GLuint p = link({{GL_MESH_SHADER_EXT, kGridMesh}, {GL_FRAGMENT_SHADER, kColorFragment}});
    glUseProgram(p);
    GLuint vao = 0, commands = 0, parameters = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    // Four commands 16 bytes apart, from byte 16.
    const uint32_t words[20] = {0, 0, 0, 0, 8, 1, 1, 0, 4, 1, 1, 0, 0, 1, 1, 0, 2, 1, 1, 0};
    glGenBuffers(1, &commands);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, commands);
    glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(words), words, GL_STATIC_DRAW);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.indirect(16);
    CHECK_GL();
    {
        bool drawn[4][8] = {};
        for (int x = 0; x < 8; ++x) drawn[0][x] = true;
        CHECK(gridIs(drawn));
    }
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.multi(16, 4, 16);
    CHECK_GL();
    {
        bool drawn[4][8] = {};
        for (int x = 0; x < 8; ++x) drawn[0][x] = true;
        for (int x = 0; x < 4; ++x) drawn[1][x] = true;
        for (int x = 0; x < 2; ++x) drawn[3][x] = true;
        CHECK(gridIs(drawn));
    }
    // Tightly packed (stride 0): commands 12 bytes apart. From byte 32: {4, 1, 1}, {0, 0, 1}.
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.multi(32, 2, 0);
    {
        bool drawn[4][8] = {};
        for (int x = 0; x < 4; ++x) drawn[0][x] = true;
        CHECK(gridIs(drawn));
    }
    // The draw count from PARAMETER_BUFFER (at most maxdrawcount).
    const uint32_t count[2] = {7, 2};
    glGenBuffers(1, &parameters);
    glBindBuffer(GL_PARAMETER_BUFFER, parameters);
    glBufferData(GL_PARAMETER_BUFFER, sizeof(count), count, GL_STATIC_DRAW);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.count(16, 4, 4, 16);
    CHECK_GL();
    {
        bool drawn[4][8] = {};
        for (int x = 0; x < 8; ++x) drawn[0][x] = true;
        for (int x = 0; x < 4; ++x) drawn[1][x] = true;
        CHECK(gridIs(drawn));
    }
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.count(16, 0, 3, 16);  // 7 commands, at most 3
    {
        bool drawn[4][8] = {};
        for (int x = 0; x < 8; ++x) drawn[0][x] = true;
        for (int x = 0; x < 4; ++x) drawn[1][x] = true;
        CHECK(gridIs(drawn));
    }
    // gl_DrawID in a #version 450 mesh shader.
    {
        std::string at450 = kGridMesh;
        at450.replace(at450.find("#version 460"), 12, "#version 450");
        GLuint q = link({{GL_MESH_SHADER_EXT, at450.c_str()}, {GL_FRAGMENT_SHADER, kColorFragment}});
        glUseProgram(q);
        glClear(GL_COLOR_BUFFER_BIT);
        mesh.multi(16, 4, 16);
        CHECK_GL();
        bool drawn[4][8] = {};
        for (int x = 0; x < 8; ++x) drawn[0][x] = true;
        for (int x = 0; x < 4; ++x) drawn[1][x] = true;
        for (int x = 0; x < 2; ++x) drawn[3][x] = true;
        CHECK(gridIs(drawn));
        glUseProgram(p);
        glDeleteProgram(q);
    }
    // Errors (EXT_mesh_shader section 13.x).
    mesh.multi(16, 0, 16);  // drawcount not positive
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.count(16, 0, 0, 16);  // maxdrawcount not positive
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.indirect(2);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.indirect(-4);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.indirect(80);  // past the buffer
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    mesh.multi(16, 2, 8);  // stride below the command's 12 bytes
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.multi(16, 2, 14);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.multi(16, -1, 16);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.multi(16, 5, 16);  // the fifth command is past the buffer
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    mesh.count(16, 2, 4, 16);  // unaligned draw count offset
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.count(16, 8, 4, 16);  // past PARAMETER_BUFFER
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindBuffer(GL_PARAMETER_BUFFER, 0);
    mesh.count(16, 0, 4, 16);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    mesh.indirect(16);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glDeleteBuffers(1, &parameters);
    glDeleteBuffers(1, &commands);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Link rules, draw errors, the limits and the statistics queries.
GPU_TEST_VERSION(gpu_mesh_shader_rules, 46) {
    if (!advertised("GL_EXT_mesh_shader")) {
        // Without the extension the shader types do not exist.
        CHECK_EQ(glCreateShader(GL_MESH_SHADER_EXT), 0u);
        CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_ENUM));
        return;
    }
    MeshCommands mesh;
    const char* vs = R"(#version 460
void main() { gl_Position = vec4(0.0); })";
    GLint linked = 1;
    // Mesh with vertex processing stages, and task without mesh.
    GLuint bad = link({{GL_VERTEX_SHADER, vs}, {GL_MESH_SHADER_EXT, kQuadMesh}, {GL_FRAGMENT_SHADER, kQuadFragment}}, false, &linked);
    CHECK_EQ(linked, 0);
    glDeleteProgram(bad);
    bad = link({{GL_TASK_SHADER_EXT, kStripTask}, {GL_FRAGMENT_SHADER, kColorFragment}}, false, &linked);
    CHECK_EQ(linked, 0);
    glDeleteProgram(bad);
    GLuint p = link({{GL_MESH_SHADER_EXT, kQuadMesh}, {GL_FRAGMENT_SHADER, kQuadFragment}});
    const char* white = R"(#version 460
out vec4 o;
void main() { o = vec4(1.0); })";
    GLuint plain = link({{GL_VERTEX_SHADER, vs}, {GL_FRAGMENT_SHADER, white}});
    GLint value = 0;
    glGetProgramiv(p, GL_TASK_WORK_GROUP_SIZE_EXT, &value);  // no task stage
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glGetProgramiv(plain, GL_MESH_VERTICES_OUT_EXT, &value);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    // Vertex draws with a mesh program, mesh draws without one.
    glUseProgram(p);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glUseProgram(plain);
    mesh.draw(1, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glUseProgram(0);
    mesh.draw(1, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    // Work group counts past the limits.
    glUseProgram(p);
    GLint counts[3] = {}, total = 0;
    for (GLuint i = 0; i < 3; ++i) glGetIntegeri_v(GL_MAX_MESH_WORK_GROUP_COUNT_EXT, i, &counts[i]);
    glGetIntegerv(GL_MAX_MESH_WORK_GROUP_TOTAL_COUNT_EXT, &total);
    // The extension's minimums (draws past Metal's mesh grid are launched
    // by the driver's object function).
    CHECK(counts[0] == 65535 && counts[1] == 65535 && counts[2] == 65535 && total == (1 << 22));
    mesh.draw(static_cast<GLuint>(counts[0]) + 1u, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    mesh.draw(static_cast<GLuint>(counts[0]), static_cast<GLuint>(counts[1]), static_cast<GLuint>(counts[2]));
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_VALUE));
    // Limits: the extension's minimums (Table 23.63 and 23.64), but for the
    // memory Metal's 32 KiB of threadgroup memory leaves (docs/unsupported.md):
    // the task stage's shared variables (16 bytes short) and the mesh stage's
    // shared variables and outputs, which share it; and the 124 components of
    // a Metal mesh vertex, gl_Position's among them.
    const struct {
        GLenum pname;
        GLint minimum;
    } limits[] = {
        {GL_MAX_TASK_WORK_GROUP_TOTAL_COUNT_EXT, 1 << 22},  {GL_MAX_TASK_WORK_GROUP_INVOCATIONS_EXT, 128},
        {GL_MAX_TASK_UNIFORM_BLOCKS_EXT, 12},               {GL_MAX_TASK_TEXTURE_IMAGE_UNITS_EXT, 16},
        {GL_MAX_TASK_ATOMIC_COUNTER_BUFFERS_EXT, 8},        {GL_MAX_TASK_ATOMIC_COUNTERS_EXT, 8},
        {GL_MAX_TASK_IMAGE_UNIFORMS_EXT, 8},                {GL_MAX_TASK_SHADER_STORAGE_BLOCKS_EXT, 12},
        {GL_MAX_TASK_UNIFORM_COMPONENTS_EXT, 512},          {GL_MAX_COMBINED_TASK_UNIFORM_COMPONENTS_EXT, 512},
        {GL_MAX_TASK_PAYLOAD_SIZE_EXT, 16384},              {GL_MAX_TASK_SHARED_MEMORY_SIZE_EXT, 32768 - 16},
        {GL_MAX_TASK_PAYLOAD_AND_SHARED_MEMORY_SIZE_EXT, 32768},
        {GL_MAX_MESH_WORK_GROUP_TOTAL_COUNT_EXT, 1 << 22},  {GL_MAX_MESH_WORK_GROUP_INVOCATIONS_EXT, 128},
        {GL_MAX_MESH_UNIFORM_BLOCKS_EXT, 12},               {GL_MAX_MESH_TEXTURE_IMAGE_UNITS_EXT, 16},
        {GL_MAX_MESH_ATOMIC_COUNTER_BUFFERS_EXT, 8},        {GL_MAX_MESH_ATOMIC_COUNTERS_EXT, 8},
        {GL_MAX_MESH_IMAGE_UNIFORMS_EXT, 8},                {GL_MAX_MESH_SHADER_STORAGE_BLOCKS_EXT, 12},
        {GL_MAX_MESH_UNIFORM_COMPONENTS_EXT, 512},          {GL_MAX_COMBINED_MESH_UNIFORM_COMPONENTS_EXT, 512},
        {GL_MAX_MESH_SHARED_MEMORY_SIZE_EXT, 1},            {GL_MAX_MESH_PAYLOAD_AND_SHARED_MEMORY_SIZE_EXT, 1},
        {GL_MAX_MESH_OUTPUT_MEMORY_SIZE_EXT, 1},            {GL_MAX_MESH_PAYLOAD_AND_OUTPUT_MEMORY_SIZE_EXT, 1},
        {GL_MAX_MESH_OUTPUT_PRIMITIVES_EXT, 256},           {GL_MAX_MESH_OUTPUT_VERTICES_EXT, 256},
        {GL_MAX_MESH_OUTPUT_COMPONENTS_EXT, 120},           {GL_MAX_MESH_OUTPUT_LAYERS_EXT, 1},
        {GL_MAX_MESH_MULTIVIEW_VIEW_COUNT_EXT, 1},          {GL_MAX_PREFERRED_MESH_WORK_GROUP_INVOCATIONS_EXT, 1},
    };
    for (const auto& l : limits) {
        GLint v = -1;
        glGetIntegerv(l.pname, &v);
        if (v < l.minimum) std::fprintf(stderr, "  limit 0x%x is %d\n", l.pname, v);
        CHECK(v >= l.minimum);
    }
    for (GLuint i = 0; i < 3; ++i) {
        GLint v = 0;
        glGetIntegeri_v(GL_MAX_TASK_WORK_GROUP_COUNT_EXT, i, &v);
        CHECK(v >= 65535);
        glGetIntegeri_v(GL_MAX_MESH_WORK_GROUP_SIZE_EXT, i, &v);
        CHECK(v >= (i == 2 ? 64 : 128));
    }
    CHECK_GL();
    // Statistics: task invocations, mesh invocations, mesh primitives.
    GLuint task = link({{GL_TASK_SHADER_EXT, kStripTask}, {GL_MESH_SHADER_EXT, kStripMesh}, {GL_FRAGMENT_SHADER, kColorFragment}});
    glUseProgram(task);
    glUniform1ui(glGetUniformLocation(task, "groups"), 3u);
    GLuint counter = 0, tint = 0;
    glGenBuffers(1, &counter);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, counter);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 4, nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &tint);
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, tint);
    glBufferData(GL_UNIFORM_BUFFER, 16, nullptr, GL_DYNAMIC_DRAW);
    GLuint queries[3] = {};
    glGenQueries(3, queries);
    glBeginQuery(GL_TASK_SHADER_INVOCATIONS_EXT, queries[0]);
    glBeginQuery(GL_MESH_SHADER_INVOCATIONS_EXT, queries[1]);
    glBeginQuery(GL_MESH_PRIMITIVES_GENERATED_EXT, queries[2]);
    mesh.draw(2, 1, 1);  // 2 task groups of 2, 3 mesh groups of 1 each, 2 triangles each
    glUseProgram(p);
    mesh.draw(1, 1, 1);  // 1 mesh group of 4, 2 triangles
    glEndQuery(GL_TASK_SHADER_INVOCATIONS_EXT);
    glEndQuery(GL_MESH_SHADER_INVOCATIONS_EXT);
    glEndQuery(GL_MESH_PRIMITIVES_GENERATED_EXT);
    GLuint64 results[3] = {};
    for (int i = 0; i < 3; ++i) glGetQueryObjectui64v(queries[i], GL_QUERY_RESULT, &results[i]);
    CHECK_EQ(results[0], GLuint64{4});
    CHECK_EQ(results[1], GLuint64{6 + 4});
    CHECK_EQ(results[2], GLuint64{12 + 2});
    CHECK_GL();
    glDeleteQueries(3, queries);
    glDeleteBuffers(1, &tint);
    glDeleteBuffers(1, &counter);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(task);
    glDeleteProgram(plain);
    glDeleteProgram(p);
}

// Separable task, mesh and fragment programs in a program pipeline.
GPU_TEST_VERSION(gpu_mesh_shader_pipeline, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    GLuint meshProgram = link({{GL_MESH_SHADER_EXT, kQuadMesh}}, true, nullptr, true);
    GLuint fragmentProgram = link({{GL_FRAGMENT_SHADER, kQuadFragment}}, true, nullptr, true);
    const char* vs = R"(#version 460
out gl_PerVertex { vec4 gl_Position; };
void main() { gl_Position = vec4(0.0); })";
    GLuint vertexProgram = link({{GL_VERTEX_SHADER, vs}}, true, nullptr, true);
    GLuint pipeline = 0, vao = 0;
    glGenProgramPipelines(1, &pipeline);
    glUseProgramStages(pipeline, GL_MESH_SHADER_BIT_EXT, meshProgram);
    glUseProgramStages(pipeline, GL_FRAGMENT_SHADER_BIT, fragmentProgram);
    GLint stage = 0;
    glGetProgramPipelineiv(pipeline, GL_MESH_SHADER_EXT, &stage);
    CHECK_EQ(stage, static_cast<GLint>(meshProgram));
    glBindProgramPipeline(pipeline);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    CHECK(pixelIs(8, 8, 255, 0, 255));
    CHECK(pixelIs(56, 56, 0, 255, 255));
    // A vertex stage beside the mesh stage: the pipeline does not validate.
    glUseProgramStages(pipeline, GL_VERTEX_SHADER_BIT, vertexProgram);
    glValidateProgramPipeline(pipeline);
    GLint valid = 1;
    glGetProgramPipelineiv(pipeline, GL_VALIDATE_STATUS, &valid);
    CHECK_EQ(valid, 0);
    mesh.draw(1, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glUseProgramStages(pipeline, GL_VERTEX_SHADER_BIT, 0);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    glBindProgramPipeline(0);
    glDeleteProgramPipelines(1, &pipeline);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(vertexProgram);
    glDeleteProgram(fragmentProgram);
    glDeleteProgram(meshProgram);
}

// Point and line meshes: gl_PointSize with PROGRAM_POINT_SIZE, glPointSize without.
GPU_TEST_VERSION(gpu_mesh_shader_points_lines, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* points = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 1) in;
layout(points, max_vertices = 1, max_primitives = 1) out;
layout(location = 0) out vec4 color[];
void main() {
    SetMeshOutputsEXT(1u, 1u);
    gl_MeshVerticesEXT[0].gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    gl_MeshVerticesEXT[0].gl_PointSize = 8.0;
    color[0] = vec4(1.0);
    gl_PrimitivePointIndicesEXT[0] = 0u;
})";
    const char* lines = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 1) in;
layout(lines, max_vertices = 2, max_primitives = 1) out;
layout(location = 0) out vec4 color[];
void main() {
    SetMeshOutputsEXT(2u, 1u);
    gl_MeshVerticesEXT[0].gl_Position = vec4(-1.0, 0.015625, 0.0, 1.0);
    gl_MeshVerticesEXT[1].gl_Position = vec4(1.0, 0.015625, 0.0, 1.0);
    color[0] = color[1] = vec4(0.0, 1.0, 0.0, 1.0);
    gl_PrimitiveLineIndicesEXT[0] = uvec2(0u, 1u);
})";
    GLuint pointProgram = link({{GL_MESH_SHADER_EXT, points}, {GL_FRAGMENT_SHADER, kColorFragment}});
    GLuint lineProgram = link({{GL_MESH_SHADER_EXT, lines}, {GL_FRAGMENT_SHADER, kColorFragment}});
    GLint type = 0;
    glGetProgramiv(pointProgram, GL_MESH_OUTPUT_TYPE_EXT, &type);
    CHECK_EQ(type, GL_POINTS);
    glGetProgramiv(lineProgram, GL_MESH_OUTPUT_TYPE_EXT, &type);
    CHECK_EQ(type, GL_LINES);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUseProgram(pointProgram);
    glEnable(GL_PROGRAM_POINT_SIZE);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(29, 29, 255, 255, 255));  // 8 pixels across the centre
    CHECK(pixelIs(27, 32, 0, 0, 0));
    glDisable(GL_PROGRAM_POINT_SIZE);
    glPointSize(2.0f);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(32, 32, 255, 255, 255));
    CHECK(pixelIs(29, 29, 0, 0, 0));
    glPointSize(1.0f);
    glUseProgram(lineProgram);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(10, 32, 0, 255, 0));
    CHECK(pixelIs(10, 36, 0, 0, 0));
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(lineProgram);
    glDeleteProgram(pointProgram);
}

// Per-primitive built-ins (gl_PrimitiveID, gl_CullPrimitiveEXT), clip
// distances, and the resources of the task and mesh stages: an atomic
// counter in the task stage, image and storage stores in the mesh stage.
GPU_TEST_VERSION(gpu_mesh_shader_builtins_resources, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* task = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(binding = 0, offset = 0) uniform atomic_uint tasks;
void main() {
    atomicCounterIncrement(tasks);
    EmitMeshTasksEXT(1u, 1u, 1u);
})";
    const char* meshSource = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(r32ui, binding = 0) uniform writeonly uimage2D marks;
layout(std430, binding = 0) buffer Out { uint written[4]; };
out gl_MeshPerVertexEXT { vec4 gl_Position; float gl_ClipDistance[1]; } gl_MeshVerticesEXT[];
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint i = gl_LocalInvocationIndex;
    vec2 p = vec2((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0);
    gl_MeshVerticesEXT[i].gl_Position = vec4(p, 0.0, 1.0);
    // Clip everything left of x = -0.5.
    gl_MeshVerticesEXT[i].gl_ClipDistance[0] = p.x + 0.5;
    imageStore(marks, ivec2(int(i), 0), uvec4(i + 10u));
    written[i] = i * 3u;
    if (i < 2u) {
        gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
        gl_MeshPrimitivesEXT[i].gl_PrimitiveID = int(i) + 5;
        gl_MeshPrimitivesEXT[i].gl_CullPrimitiveEXT = cullSecond && i == 1u;
    }
})";
    const char* fragment = R"(#version 460
out vec4 o;
void main() { o = vec4(float(gl_PrimitiveID) / 10.0, 1.0, 0.0, 1.0); })";
    std::string meshWithUniform = meshSource;
    meshWithUniform.insert(meshWithUniform.find("void main()"), "uniform bool cullSecond;\n");
    GLuint p = link({{GL_TASK_SHADER_EXT, task}, {GL_MESH_SHADER_EXT, meshWithUniform.c_str()}, {GL_FRAGMENT_SHADER, fragment}});
    glUseProgram(p);
    GLuint counter = 0, out = 0, tex = 0, vao = 0;
    glGenBuffers(1, &counter);
    const uint32_t zero = 0;
    glBindBufferBase(GL_ATOMIC_COUNTER_BUFFER, 0, counter);
    glBufferData(GL_ATOMIC_COUNTER_BUFFER, 4, &zero, GL_DYNAMIC_DRAW);
    const uint32_t zeros[4] = {};
    glGenBuffers(1, &out);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, out);
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zeros), zeros, GL_DYNAMIC_DRAW);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, 4, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 4, 1, GL_RED_INTEGER, GL_UNSIGNED_INT, zeros);
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_R32UI);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glEnable(GL_CLIP_DISTANCE0);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(3, 1, 1);
    CHECK_GL();
    // Left of x = -0.5 (window x 16) is clipped; primitive IDs 5 and 6.
    CHECK(pixelIs(8, 8, 0, 0, 0));
    CHECK(pixelIs(24, 8, 128, 255, 0));
    CHECK(pixelIs(56, 56, 153, 255, 0));
    // With the clip plane disabled the distance is ignored; with cullSecond, primitive 1 is culled.
    glDisable(GL_CLIP_DISTANCE0);
    glUniform1i(glGetUniformLocation(p, "cullSecond"), 1);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 8, 128, 255, 0));
    CHECK(pixelIs(56, 56, 0, 0, 0));
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    uint32_t tasks = 0;
    glBindBuffer(GL_ATOMIC_COUNTER_BUFFER, counter);
    glGetBufferSubData(GL_ATOMIC_COUNTER_BUFFER, 0, 4, &tasks);
    CHECK_EQ(tasks, 16u);  // 3 + 1 task groups of 4
    uint32_t written[4] = {};
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, out);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(written), written);
    CHECK(written[0] == 0 && written[1] == 3 && written[2] == 6 && written[3] == 9);
    uint32_t marks[4] = {};
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, marks);
    CHECK(marks[0] == 10 && marks[1] == 11 && marks[2] == 12 && marks[3] == 13);
    GLint value = 0;
    glGetActiveAtomicCounterBufferiv(p, 0, GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_TASK_SHADER_EXT, &value);
    CHECK_EQ(value, 1);
    glGetActiveAtomicCounterBufferiv(p, 0, GL_ATOMIC_COUNTER_BUFFER_REFERENCED_BY_MESH_SHADER_EXT, &value);
    CHECK_EQ(value, 0);
    CHECK_GL();
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(1, &tex);
    glDeleteBuffers(1, &out);
    glDeleteBuffers(1, &counter);
    glDeleteProgram(p);
}

// A task stage in a separable program of its own, its payload read by the
// mesh stage of another.
GPU_TEST_VERSION(gpu_mesh_shader_pipeline_task, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    GLuint taskProgram = link({{GL_TASK_SHADER_EXT, kStripTask}}, true, nullptr, true);
    GLuint meshProgram = link({{GL_MESH_SHADER_EXT, kStripMesh}}, true, nullptr, true);
    GLuint fragmentProgram = link({{GL_FRAGMENT_SHADER, kColorFragment}}, true, nullptr, true);
    GLuint pipeline = 0, vao = 0, counter = 0, tint = 0;
    glGenProgramPipelines(1, &pipeline);
    glUseProgramStages(pipeline, GL_TASK_SHADER_BIT_EXT, taskProgram);
    glUseProgramStages(pipeline, GL_MESH_SHADER_BIT_EXT, meshProgram);
    glUseProgramStages(pipeline, GL_FRAGMENT_SHADER_BIT, fragmentProgram);
    glBindProgramPipeline(pipeline);
    glActiveShaderProgram(pipeline, taskProgram);
    glUniform1ui(glGetUniformLocation(taskProgram, "groups"), 4u);
    glGenBuffers(1, &counter);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, counter);
    glBufferData(GL_SHADER_STORAGE_BUFFER, 4, nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &tint);
    const float green[4] = {0.0f, 1.0f, 0.0f, 0.0f};
    glBindBufferBase(GL_UNIFORM_BUFFER, 1, tint);
    glBufferData(GL_UNIFORM_BUFFER, sizeof(green), green, GL_STATIC_DRAW);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(2, 1, 1);
    CHECK_GL();
    for (int k = 0; k < 8; ++k) CHECK(pixelIs(8 * k + 4, 32, static_cast<uint8_t>((k + 1) * 255 / 8), 255, 0, 3));
    // Without the mesh stage the task stage cannot draw.
    glUseProgramStages(pipeline, GL_MESH_SHADER_BIT_EXT, 0);
    mesh.draw(1, 1, 1);
    CHECK_EQ(glGetError(), static_cast<GLenum>(GL_INVALID_OPERATION));
    glBindProgramPipeline(0);
    glDeleteProgramPipelines(1, &pipeline);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &tint);
    glDeleteBuffers(1, &counter);
    glDeleteProgram(fragmentProgram);
    glDeleteProgram(meshProgram);
    glDeleteProgram(taskProgram);
}

// gl_CullDistance: a primitive whose vertices all have a negative distance
// (for any one of the distances) is culled; others are drawn whole.
GPU_TEST_VERSION(gpu_mesh_shader_cull_distance, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* meshSource = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
out gl_MeshPerVertexEXT { vec4 gl_Position; float gl_CullDistance[2]; } gl_MeshVerticesEXT[];
uniform int which;
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint i = gl_LocalInvocationIndex;
    vec2 p = vec2((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0);
    gl_MeshVerticesEXT[i].gl_Position = vec4(p, 0.0, 1.0);
    // Distance `which` is negative at vertices 0, 1 and 2: primitive 0 (0, 1, 2)
    // is culled, primitive 1 (1, 3, 2) is not. The other distance is positive.
    float d = i == 3u ? 1.0 : -1.0;
    gl_MeshVerticesEXT[i].gl_CullDistance[which] = d;
    gl_MeshVerticesEXT[i].gl_CullDistance[1 - which] = 0.5;
    if (i < 2u) gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
})";
    const char* fragment = R"(#version 460
out vec4 o;
void main() { o = vec4(1.0); })";
    GLuint p = link({{GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, fragment}});
    glUseProgram(p);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    for (int which = 0; which < 2; ++which) {
        glUniform1i(glGetUniformLocation(p, "which"), which);
        glClear(GL_COLOR_BUFFER_BIT);
        mesh.draw(1, 1, 1);
        CHECK_GL();
        CHECK(pixelIs(8, 8, 0, 0, 0));          // primitive 0: culled
        CHECK(pixelIs(56, 56, 255, 255, 255));  // primitive 1: drawn whole
        CHECK(pixelIs(40, 30, 255, 255, 255));  // (including where its distance is negative)
    }
    // With per-primitive outputs and gl_CullPrimitiveEXT (either culls), and a
    // fragment stage reading the distances.
    std::string withPrimitives = meshSource;
    withPrimitives.insert(withPrimitives.find("uniform int which;"),
                          "layout(location = 0) perprimitiveEXT flat out float shade[];\nuniform bool cullOther;\n");
    withPrimitives.insert(withPrimitives.rfind('}'), R"(    if (i < 2u) {
        shade[i] = 1.0;
        gl_MeshPrimitivesEXT[i].gl_CullPrimitiveEXT = cullOther && i == 1u;
    }
)");
    const char* reading = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(location = 0) perprimitiveEXT flat in float shade;
in float gl_CullDistance[2];
out vec4 o;
void main() { o = vec4(shade, gl_CullDistance[1], 0.0, 1.0); })";
    GLuint q = link({{GL_MESH_SHADER_EXT, withPrimitives.c_str()}, {GL_FRAGMENT_SHADER, reading}});
    glUseProgram(q);
    glUniform1i(glGetUniformLocation(q, "which"), 0);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    CHECK(pixelIs(8, 8, 0, 0, 0));
    CHECK(pixelIs(56, 56, 255, 128, 0));  // distance 1 is 0.5 everywhere
    glUniform1i(glGetUniformLocation(q, "cullOther"), 1);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK(pixelIs(8, 8, 0, 0, 0));
    CHECK(pixelIs(56, 56, 0, 0, 0));
    glDeleteProgram(q);
    // Distances declared but not written cull nothing.
    std::string unwritten = meshSource;
    for (const char* line : {"    gl_MeshVerticesEXT[i].gl_CullDistance[which] = d;\n",
                             "    gl_MeshVerticesEXT[i].gl_CullDistance[1 - which] = 0.5;\n"})
        unwritten.erase(unwritten.find(line), std::strlen(line));
    GLuint u = link({{GL_MESH_SHADER_EXT, unwritten.c_str()}, {GL_FRAGMENT_SHADER, fragment}});
    glUseProgram(u);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    CHECK(pixelIs(8, 8, 255, 255, 255));
    CHECK(pixelIs(56, 56, 255, 255, 255));
    glDeleteProgram(u);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Per-primitive gl_Layer (a layered framebuffer) and gl_ViewportIndex.
GPU_TEST_VERSION(gpu_mesh_shader_layer_viewport, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* meshSource = R"(#version 460
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
uniform int layer, viewport;
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint i = gl_LocalInvocationIndex;
    gl_MeshVerticesEXT[i].gl_Position = vec4((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0, 0.0, 1.0);
    if (i < 2u) {
        gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
        gl_MeshPrimitivesEXT[i].gl_Layer = layer;
        gl_MeshPrimitivesEXT[i].gl_ViewportIndex = viewport;
    }
})";
    const char* fragment = R"(#version 460
out vec4 o;
void main() { o = vec4(float(gl_Layer), 1.0, float(gl_ViewportIndex), 1.0); })";
    GLuint p = link({{GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, fragment}});
    glUseProgram(p);
    GLuint vao = 0, tex = 0, fbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
    glTexStorage3D(GL_TEXTURE_2D_ARRAY, 1, GL_RGBA8, 16, 16, 2);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0);
    CHECK_EQ(glCheckFramebufferStatus(GL_FRAMEBUFFER), static_cast<GLenum>(GL_FRAMEBUFFER_COMPLETE));
    glViewport(0, 0, 16, 16);
    glViewportIndexedf(1, 0, 0, 8, 16);  // viewport 1: the left half
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform1i(glGetUniformLocation(p, "layer"), 1);
    glUniform1i(glGetUniformLocation(p, "viewport"), 1);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    GLuint read = 0;
    glGenFramebuffers(1, &read);
    glBindFramebuffer(GL_FRAMEBUFFER, read);
    for (int l = 0; l < 2; ++l) {
        glFramebufferTextureLayer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, tex, 0, l);
        if (l == 0) {
            CHECK(pixelIs(4, 8, 0, 0, 0));
        } else {
            CHECK(pixelIs(4, 8, 255, 255, 255));  // layer 1, viewport 1
            CHECK(pixelIs(12, 8, 0, 0, 0));       // outside viewport 1
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glDeleteFramebuffers(1, &read);
    glDeleteFramebuffers(1, &fbo);
    glDeleteTextures(1, &tex);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// GL_KHR_shader_subgroup in task and mesh shaders (GL_EXT_mesh_shader adds
// their stage bits to SUBGROUP_SUPPORTED_STAGES_KHR).
GPU_TEST_VERSION(gpu_mesh_shader_subgroups, 46) {
    if (!advertised("GL_EXT_mesh_shader") || !advertised("GL_KHR_shader_subgroup")) return;
    GLint stages = 0;
    glGetIntegerv(GL_SUBGROUP_SUPPORTED_STAGES_KHR, &stages);
    CHECK((stages & GL_TASK_SHADER_BIT_EXT) && (stages & GL_MESH_SHADER_BIT_EXT));
    MeshCommands mesh;
    const char* task = R"(#version 460
#extension GL_EXT_mesh_shader : require
#extension GL_KHR_shader_subgroup_arithmetic : require
#extension GL_KHR_shader_subgroup_ballot : require
layout(local_size_x = 32) in;
layout(std430, binding = 0) buffer Out { uint sums[4]; };
taskPayloadSharedEXT uint base;
void main() {
    uint s = subgroupAdd(gl_SubgroupInvocationID);
    uvec4 b = subgroupBallot(gl_SubgroupInvocationID < 5u);
    if (subgroupElect()) { sums[0] = s; sums[1] = subgroupBallotBitCount(b); base = gl_SubgroupSize; }
    EmitMeshTasksEXT(1u, 1u, 1u);
})";
    const char* meshSource = R"(#version 460
#extension GL_EXT_mesh_shader : require
#extension GL_KHR_shader_subgroup_arithmetic : require
layout(local_size_x = 32) in;
layout(points, max_vertices = 1, max_primitives = 1) out;
layout(std430, binding = 0) buffer Out { uint sums[4]; };
taskPayloadSharedEXT uint base;
void main() {
    SetMeshOutputsEXT(0u, 0u);
    uint m = subgroupMax(gl_SubgroupInvocationID);
    if (gl_LocalInvocationIndex == 0u) { sums[2] = m; sums[3] = base; }
})";
    const char* fragment = R"(#version 460
out vec4 o;
void main() { o = vec4(1.0); })";
    GLuint p = link({{GL_TASK_SHADER_EXT, task}, {GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, fragment}});
    GLuint out = 0, vao = 0;
    glGenBuffers(1, &out);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, out);
    const uint32_t zeros[4] = {};
    glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zeros), zeros, GL_DYNAMIC_DRAW);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glUseProgram(p);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    uint32_t sums[4] = {};
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(sums), sums);
    CHECK_EQ(sums[0], 496u);  // 0 + 1 + ... + 31
    CHECK_EQ(sums[1], 5u);
    CHECK_EQ(sums[2], 31u);
    CHECK_EQ(sums[3], 32u);
    glDeleteVertexArrays(1, &vao);
    glDeleteBuffers(1, &out);
    glDeleteProgram(p);
}

// Mesh draws without a task stage past Metal's mesh grid (1024 work groups on
// M1 and M2, 2^20 - 1 on M3 and M4) and indirect ones run through the
// driver's object function: every work group runs once, with GL's
// gl_WorkGroupID, gl_NumWorkGroups and gl_GlobalInvocationID, and draws.
GPU_TEST_VERSION(gpu_mesh_shader_large_grid, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* meshSource = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 2, local_size_y = 1) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(std430, binding = 0) buffer Seen { uint invocations; uint wrong; uint maxX; uint maxY; uint maxZ; uint groups[3]; };
uniform uvec3 drawing;
void main() {
    atomicAdd(invocations, 1u);
    if (gl_GlobalInvocationID != gl_WorkGroupID * gl_WorkGroupSize + gl_LocalInvocationID) atomicAdd(wrong, 1u);
    if (gl_LocalInvocationIndex == 0u) {
        atomicMax(maxX, gl_WorkGroupID.x);
        atomicMax(maxY, gl_WorkGroupID.y);
        atomicMax(maxZ, gl_WorkGroupID.z);
    }
    if (gl_WorkGroupID == uvec3(0u) && gl_LocalInvocationIndex == 0u) {
        groups[0] = gl_NumWorkGroups.x;
        groups[1] = gl_NumWorkGroups.y;
        groups[2] = gl_NumWorkGroups.z;
    }
    // One work group draws the whole target.
    bool draws = gl_WorkGroupID == drawing;
    SetMeshOutputsEXT(draws ? 4u : 0u, draws ? 2u : 0u);
    if (draws) {
        for (uint v = gl_LocalInvocationIndex; v < 4u; v += 2u)
            gl_MeshVerticesEXT[v].gl_Position = vec4((v & 1u) != 0u ? 1.0 : -1.0, (v & 2u) != 0u ? 1.0 : -1.0, 0.0, 1.0);
        gl_PrimitiveTriangleIndicesEXT[gl_LocalInvocationIndex] =
            gl_LocalInvocationIndex == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
    }
})";
    const char* fragment = R"(#version 450
out vec4 o;
void main() { o = vec4(0.0, 1.0, 0.0, 1.0); })";
    GLuint p = link({{GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, fragment}});
    glUseProgram(p);
    auto uniform3ui = proc<PFN_glUniform3ui>("glUniform3ui");
    GLuint vao = 0, seen = 0, commands = 0, queries[2] = {};
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &seen);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, seen);
    glGenBuffers(1, &commands);
    glGenQueries(2, queries);
    glViewport(0, 0, 16, 16);
    glClearColor(0, 0, 0, 1);
    struct Case {
        uint32_t x, y, z;
        bool indirect;
    };
    for (const Case c : {Case{65535, 17, 1, false}, Case{3000, 2, 1, false}, Case{1000, 3, 2, true}}) {
        const uint32_t zero[8] = {};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, seen);
        glBufferData(GL_SHADER_STORAGE_BUFFER, sizeof(zero), zero, GL_DYNAMIC_DRAW);
        uniform3ui(glGetUniformLocation(p, "drawing"), c.x - 1, c.y - 1, c.z - 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBeginQuery(GL_TASK_SHADER_INVOCATIONS_EXT, queries[0]);
        glBeginQuery(GL_MESH_SHADER_INVOCATIONS_EXT, queries[1]);
        if (c.indirect) {
            const uint32_t command[3] = {c.x, c.y, c.z};
            glBindBuffer(GL_DRAW_INDIRECT_BUFFER, commands);
            glBufferData(GL_DRAW_INDIRECT_BUFFER, sizeof(command), command, GL_STATIC_DRAW);
            mesh.indirect(0);
        } else {
            mesh.draw(c.x, c.y, c.z);
        }
        glEndQuery(GL_TASK_SHADER_INVOCATIONS_EXT);
        glEndQuery(GL_MESH_SHADER_INVOCATIONS_EXT);
        CHECK_GL();
        glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
        uint32_t got[8] = {};
        glBindBuffer(GL_SHADER_STORAGE_BUFFER, seen);
        glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, sizeof(got), got);
        const uint32_t invocations = 2 * c.x * c.y * c.z;
        CHECK_EQ(got[0], invocations);
        CHECK_EQ(got[1], 0u);
        CHECK_EQ(got[2], c.x - 1);
        CHECK_EQ(got[3], c.y - 1);
        CHECK_EQ(got[4], c.z - 1);
        CHECK_EQ(got[5], c.x);
        CHECK_EQ(got[6], c.y);
        CHECK_EQ(got[7], c.z);
        GLuint taskCount = 1, meshCount = 0;
        glGetQueryObjectuiv(queries[0], GL_QUERY_RESULT, &taskCount);
        glGetQueryObjectuiv(queries[1], GL_QUERY_RESULT, &meshCount);
        CHECK_EQ(taskCount, 0u);
        CHECK_EQ(meshCount, invocations);
        CHECK(pixelIs(8, 8, 0, 255, 0));
    }
    glDeleteQueries(2, queries);
    glDeleteBuffers(1, &commands);
    glDeleteBuffers(1, &seen);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// Mesh outputs of every interface shape: arrays (and arrays of arrays) per
// vertex, matrices, output blocks with array members and per-primitive arrays
// reach the fragment stage at their locations.
GPU_TEST_VERSION(gpu_mesh_shader_interface, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* meshSource = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 3, max_primitives = 1) out;
layout(location = 0) out vec4 arr[][2];
layout(location = 2) out mat2 m[];
layout(location = 4) out Block { vec4 c; float f[2]; } blk[];
layout(location = 7) out vec2 grid[][2][2];
layout(location = 11) perprimitiveEXT flat out ivec2 pp[][2];
void main() {
    SetMeshOutputsEXT(3u, 1u);
    uint i = gl_LocalInvocationIndex;
    if (i < 3u) {
        gl_MeshVerticesEXT[i].gl_Position = vec4(i == 1u ? 3.0 : -1.0, i == 2u ? 3.0 : -1.0, 0.0, 1.0);
        arr[i][0] = vec4(1.0, 2.0, 3.0, 4.0);
        arr[i][1] = vec4(5.0, 6.0, 7.0, 8.0);
        m[i] = mat2(9.0, 10.0, 11.0, 12.0);
        blk[i].c = vec4(13.0);
        blk[i].f[0] = 14.0;
        blk[i].f[1] = 15.0;
        for (int a = 0; a < 2; ++a)
            for (int b = 0; b < 2; ++b) grid[i][a][b] = vec2(float(16 + 2 * a + b), 0.5);
    }
    if (i == 0u) {
        gl_PrimitiveTriangleIndicesEXT[0] = uvec3(0u, 1u, 2u);
        pp[0][0] = ivec2(20, 21);
        pp[0][1] = ivec2(22, 23);
    }
})";
    const char* fragment = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(location = 0) in vec4 arr[2];
layout(location = 2) in mat2 m;
layout(location = 4) in Block { vec4 c; float f[2]; } blk;
layout(location = 7) in vec2 grid[2][2];
layout(location = 11) perprimitiveEXT flat in ivec2 pp[2];
out vec4 o;
void main() {
    bool ok = arr[0] == vec4(1.0, 2.0, 3.0, 4.0) && arr[1] == vec4(5.0, 6.0, 7.0, 8.0) &&
              m == mat2(9.0, 10.0, 11.0, 12.0) && blk.c == vec4(13.0) && blk.f[0] == 14.0 && blk.f[1] == 15.0 &&
              grid[0][0].x == 16.0 && grid[0][1].x == 17.0 && grid[1][0].x == 18.0 && grid[1][1] == vec2(19.0, 0.5) &&
              pp[0] == ivec2(20, 21) && pp[1] == ivec2(22, 23);
    o = ok ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
})";
    GLuint p = link({{GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, fragment}});
    glUseProgram(p);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 8, 8);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    CHECK(pixelIs(4, 4, 0, 255, 0));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// What Metal's mesh functions cannot hold fails to link (rather than to build
// its pipeline at the draw): threadgroup memory past 32768 bytes (the
// outputs, 16 bytes a vec4 element, and the shared variables) and per-vertex
// and per-primitive components past 124 with gl_Position.
GPU_TEST_VERSION(gpu_mesh_shader_memory_limits, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    GLint components = 0;
    glGetIntegerv(GL_MAX_MESH_OUTPUT_COMPONENTS_EXT, &components);
    CHECK_EQ(components, 120);
    struct Case {
        int outputs, vertices, primitives, primitiveOutputs, shared;
        bool links;
    };
    // 16 * vertices * (outputs + 1) + 16 * primitives (indices) + 8 (counts) + 16 * shared.
    const Case cases[] = {
        {5, 256, 256, 0, 0, true},     // 28680 bytes
        {6, 256, 256, 0, 0, false},    // 32776
        {16, 256, 256, 0, 0, false},   // 73736 (Metal's compiler fails on it)
        {4, 256, 256, 0, 511, true},   // 32760
        {4, 256, 256, 0, 512, false},  // 32776
        {30, 3, 1, 0, 0, true},        // 124 components
        {29, 3, 1, 1, 0, true},        // 124
        {30, 3, 1, 1, 0, false},       // 128
    };
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 4, 4);
    glClearColor(0, 0, 0, 1);
    for (const Case& c : cases) {
        const std::string n = std::to_string(c.outputs), pp = std::to_string(c.primitiveOutputs);
        std::string meshSource = "#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(local_size_x = 32) in;\n"
                                 "layout(triangles, max_vertices = " + std::to_string(c.vertices) +
                                 ", max_primitives = " + std::to_string(c.primitives) + ") out;\n"
                                 "layout(location = 0) out vec4 a[][" + n + "];\n";
        if (c.primitiveOutputs) meshSource += "layout(location = " + n + ") perprimitiveEXT out vec4 q[][" + pp + "];\n";
        if (c.shared) meshSource += "shared vec4 s[" + std::to_string(c.shared) + "];\n";
        meshSource += "void main() {\n    SetMeshOutputsEXT(3u, 1u);\n    uint i = gl_LocalInvocationIndex;\n";
        if (c.shared) meshSource += "    s[i] = vec4(1.0);\n    barrier();\n";
        meshSource += "    if (i < 3u) {\n"
                      "        gl_MeshVerticesEXT[i].gl_Position = vec4(i == 1u ? 3.0 : -1.0, i == 2u ? 3.0 : -1.0, 0.0, 1.0);\n"
                      "        for (int k = 0; k < " + n + "; ++k) a[i][k] = vec4(float(k + 1)" +
                      (c.shared ? " * s[k].x" : "") + ");\n    }\n"
                      "    if (i == 0u) gl_PrimitiveTriangleIndicesEXT[0] = uvec3(0u, 1u, 2u);\n";
        if (c.primitiveOutputs) meshSource += "    if (i == 0u) for (int k = 0; k < " + pp + "; ++k) q[0][k] = vec4(1.0);\n";
        meshSource += "}\n";
        std::string fragment = "#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(location = 0) in vec4 a[" + n + "];\n";
        if (c.primitiveOutputs) fragment += "layout(location = " + n + ") perprimitiveEXT in vec4 q[" + pp + "];\n";
        fragment += "out vec4 o;\nvoid main() { o = vec4(a[" + std::to_string(c.outputs - 1) + "].x == " +
                    std::to_string(c.outputs) + ".0 ? 1.0 : 0.0, " + (c.primitiveOutputs ? "q[0].x" : "1.0") + ", 0.0, 1.0); }\n";
        GLint linked = 0;
        GLuint p = link({{GL_MESH_SHADER_EXT, meshSource.c_str()}, {GL_FRAGMENT_SHADER, fragment.c_str()}}, c.links, &linked);
        CHECK_EQ(linked != 0, c.links);
        if (linked) {
            glUseProgram(p);
            glClear(GL_COLOR_BUFFER_BIT);
            mesh.draw(1, 1, 1);
            CHECK_GL();
            CHECK(pixelIs(1, 1, 255, 255, 0));
        } else {
            char log[1024] = {};
            glGetProgramInfoLog(p, sizeof(log), nullptr, log);
            CHECK(std::strstr(log, "Metal") != nullptr);
        }
        glDeleteProgram(p);
    }
    glDeleteVertexArrays(1, &vao);
}

// Vertex and mesh draws in one pass, with vertex buffers, textures and
// uniforms of their own: each draw finds its own bindings after the other.
GPU_TEST_VERSION(gpu_mesh_shader_mixed_draws, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* vertexSource = R"(#version 450
layout(location = 0) in vec2 pos;
void main() { gl_Position = vec4(pos, 0.0, 1.0); })";
    const char* vertexFragment = R"(#version 450
layout(binding = 0) uniform sampler2D tex;
uniform float scale;
out vec4 o;
void main() { o = vec4(texture(tex, vec2(0.5)).rgb * scale, 1.0); })";
    const char* meshSource = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
void main() {
    SetMeshOutputsEXT(4u, 2u);
    uint i = gl_LocalInvocationIndex;
    gl_MeshVerticesEXT[i].gl_Position = vec4((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0, 0.0, 1.0);
    if (i < 2u) gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
})";
    const char* meshFragment = R"(#version 450
layout(binding = 1) uniform sampler2D tex;
uniform vec4 tint;
out vec4 o;
void main() { o = texture(tex, vec2(0.5)) * tint; })";
    GLuint vp = link({{GL_VERTEX_SHADER, vertexSource}, {GL_FRAGMENT_SHADER, vertexFragment}});
    GLuint mp = link({{GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, meshFragment}});
    auto uniform1f = proc<PFN_glUniform1f>("glUniform1f");
    auto uniform4f = proc<PFN_glUniform4f>("glUniform4f");
    // Texture 0 red, texture 1 white.
    GLuint textures[2] = {};
    glGenTextures(2, textures);
    const uint8_t texels[2][4] = {{255, 0, 0, 255}, {255, 255, 255, 255}};
    for (int t = 0; t < 2; ++t) {
        glActiveTexture(static_cast<GLenum>(GL_TEXTURE0 + t));
        glBindTexture(GL_TEXTURE_2D, textures[t]);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels[t]);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    const float quad[12] = {-1, -1, 1, -1, -1, 1, 1, -1, 1, 1, -1, 1};
    GLuint vao = 0, vbo = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, 64, 16);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    // Quarters left to right: vertex (red), mesh (green tint), vertex (half red), mesh (blue tint).
    glScissor(0, 0, 16, 16);
    glUseProgram(vp);
    uniform1f(glGetUniformLocation(vp, "scale"), 1.0f);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glScissor(16, 0, 16, 16);
    glUseProgram(mp);
    uniform4f(glGetUniformLocation(mp, "tint"), 0.0f, 1.0f, 0.0f, 1.0f);
    mesh.draw(1, 1, 1);
    glScissor(32, 0, 16, 16);
    glUseProgram(vp);
    uniform1f(glGetUniformLocation(vp, "scale"), 0.5f);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    glScissor(48, 0, 16, 16);
    glUseProgram(mp);
    uniform4f(glGetUniformLocation(mp, "tint"), 0.0f, 0.0f, 1.0f, 1.0f);
    mesh.draw(1, 1, 1);
    glDisable(GL_SCISSOR_TEST);
    CHECK_GL();
    CHECK(pixelIs(8, 8, 255, 0, 0));
    CHECK(pixelIs(24, 8, 0, 255, 0));
    CHECK(pixelIs(40, 8, 128, 0, 0, 3));
    CHECK(pixelIs(56, 8, 0, 0, 255));
    glDeleteBuffers(1, &vbo);
    glDeleteVertexArrays(1, &vao);
    glDeleteTextures(2, textures);
    glDeleteProgram(vp);
    glDeleteProgram(mp);
}

// A mesh shader that returns early: each return writes the outputs (GL's
// orientation and depth range, and the statistics, at each).
GPU_TEST_VERSION(gpu_mesh_shader_early_return, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* meshSource = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(location = 0) out vec4 color[];
void quad(float x0, float x1, vec4 c) {
    uint i = gl_LocalInvocationIndex;
    // The bottom half of the target in GL's orientation.
    gl_MeshVerticesEXT[i].gl_Position = vec4((i & 1u) != 0u ? x1 : x0, (i & 2u) != 0u ? 0.0 : -1.0, 0.5, 1.0);
    color[i] = c;
    if (i < 2u) gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
}
void main() {
    if (gl_WorkGroupID.x == 0u) {
        SetMeshOutputsEXT(4u, 2u);
        quad(-1.0, 0.0, vec4(1.0, 0.0, 0.0, 1.0));
        return;
    }
    if (gl_WorkGroupID.x == 2u) {
        SetMeshOutputsEXT(0u, 0u);
        return;
    }
    SetMeshOutputsEXT(4u, 2u);
    quad(0.0, 1.0, vec4(0.0, 1.0, 0.0, 1.0));
})";
    GLuint p = link({{GL_MESH_SHADER_EXT, meshSource}, {GL_FRAGMENT_SHADER, kColorFragment}});
    glUseProgram(p);
    GLuint vao = 0, query = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenQueries(1, &query);
    glViewport(0, 0, 64, 64);
    glClearColor(0, 0, 0, 1);
    glClearDepth(1.0);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    glBeginQuery(GL_MESH_PRIMITIVES_GENERATED_EXT, query);
    mesh.draw(3, 1, 1);
    glEndQuery(GL_MESH_PRIMITIVES_GENERATED_EXT);
    CHECK_GL();
    GLuint primitives = 0;
    glGetQueryObjectuiv(query, GL_QUERY_RESULT, &primitives);
    CHECK_EQ(primitives, 4u);
    // Window y grows upward in GL: the quads are in the bottom rows.
    CHECK(pixelIs(16, 16, 255, 0, 0));
    CHECK(pixelIs(48, 16, 0, 255, 0));
    CHECK(pixelIs(16, 48, 0, 0, 0));
    CHECK(pixelIs(48, 48, 0, 0, 0));
    // Depth 0.5 maps to 0.75 in [0, 1] from both returns.
    float depth[2] = {};
    glReadPixels(16, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[0]);
    glReadPixels(48, 16, 1, 1, GL_DEPTH_COMPONENT, GL_FLOAT, &depth[1]);
    CHECK(std::fabs(depth[0] - 0.75f) < 0.01f);
    CHECK(std::fabs(depth[1] - 0.75f) < 0.01f);
    glDisable(GL_DEPTH_TEST);
    glDeleteQueries(1, &query);
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}

// A task payload of every kind of member (bool, vec3, matrices, nested
// structs and arrays, after MSL's alignment) reaches the mesh stage whole.
GPU_TEST_VERSION(gpu_mesh_shader_payload_layout, 46) {
    if (!advertised("GL_EXT_mesh_shader")) return;
    MeshCommands mesh;
    const char* payload = R"(
struct Inner { bool flag; vec3 v; float f[3]; };
struct Payload { bool b; vec3 a; mat3 m; Inner inner[2]; uvec2 u; double pad; float last; };
taskPayloadSharedEXT Payload payload;
)";
    std::string task = std::string("#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(local_size_x = 1) in;\n") + payload + R"(
void main() {
    payload.b = true;
    payload.a = vec3(1.0, 2.0, 3.0);
    payload.m = mat3(4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0);
    for (int k = 0; k < 2; ++k) {
        payload.inner[k].flag = k == 1;
        payload.inner[k].v = vec3(13.0 + float(k));
        for (int j = 0; j < 3; ++j) payload.inner[k].f[j] = float(20 + 3 * k + j);
    }
    payload.u = uvec2(30u, 31u);
    payload.pad = 32.0;
    payload.last = 33.0;
    EmitMeshTasksEXT(1, 1, 1);
})";
    std::string meshSource = std::string("#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(local_size_x = 4) in;\n"
                                         "layout(triangles, max_vertices = 4, max_primitives = 2) out;\n"
                                         "layout(location = 0) out vec4 color[];\n") + payload + R"(
void main() {
    bool ok = payload.b && payload.a == vec3(1.0, 2.0, 3.0) &&
              payload.m == mat3(4.0, 5.0, 6.0, 7.0, 8.0, 9.0, 10.0, 11.0, 12.0) &&
              !payload.inner[0].flag && payload.inner[1].flag && payload.inner[0].v == vec3(13.0) &&
              payload.inner[1].v == vec3(14.0) && payload.inner[0].f[2] == 22.0 && payload.inner[1].f[0] == 23.0 &&
              payload.inner[1].f[2] == 25.0 && payload.u == uvec2(30u, 31u) && payload.pad == 32.0 && payload.last == 33.0;
    SetMeshOutputsEXT(4u, 2u);
    uint i = gl_LocalInvocationIndex;
    gl_MeshVerticesEXT[i].gl_Position = vec4((i & 1u) != 0u ? 1.0 : -1.0, (i & 2u) != 0u ? 1.0 : -1.0, 0.0, 1.0);
    color[i] = ok ? vec4(0.0, 1.0, 0.0, 1.0) : vec4(1.0, 0.0, 0.0, 1.0);
    if (i < 2u) gl_PrimitiveTriangleIndicesEXT[i] = i == 0u ? uvec3(0u, 1u, 2u) : uvec3(1u, 3u, 2u);
})";
    GLuint p = link({{GL_TASK_SHADER_EXT, task.c_str()}, {GL_MESH_SHADER_EXT, meshSource.c_str()}, {GL_FRAGMENT_SHADER, kColorFragment}});
    glUseProgram(p);
    GLuint vao = 0;
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, 8, 8);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    mesh.draw(1, 1, 1);
    CHECK_GL();
    CHECK(pixelIs(4, 4, 0, 255, 0));
    glDeleteVertexArrays(1, &vao);
    glDeleteProgram(p);
}
