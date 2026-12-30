#include <algorithm>
#include <cstdio>
#include <map>
#include <set>
#include <utility>

#include "core/limits.h"
#include "core/shader/border.h"
#include "core/shader/compiler.h"
#include "core/shader/glsl_upgrade.h"
#include "core/shader/include.h"
#include <mach-o/loader.h>

#include "core/shader/link_file_cache.h"
#include "test.h"

using namespace wmgl::shader;

namespace {

const UniformInfo* findUniform(const LinkResult& r, const std::string& name) {
    for (const auto& u : r.uniforms)
        if (u.name == name) return &u;
    return nullptr;
}

const AttribInfo* findAttrib(const LinkResult& r, const std::string& name) {
    for (const auto& a : r.attribs)
        if (a.name == name) return &a;
    return nullptr;
}

const char* kFs = "#version 330 core\nuniform vec4 tint; out vec4 color; void main() { color = tint; }\n";

}  // namespace

TEST(shader_compile_reports_errors) {
    CHECK(compile(Stage::Vertex, "#version 330 core\nvoid main() { gl_Position = vec4(0); }\n").ok);
    CompileResult bad = compile(Stage::Vertex, "#version 330 core\nvoid main() { gl_Position = undefined_thing; }\n");
    CHECK(!bad.ok);
    CHECK(bad.log.find("undefined_thing") != std::string::npos);
}

TEST(shader_link_basic_interface) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 330 core\nlayout(location = 3) in vec3 pos; in vec2 uv; uniform mat4 mvp; uniform float unused;\n"
                          "out vec2 v; void main() { v = uv; gl_Position = mvp * vec4(pos, 1.0); }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nin vec2 v; uniform sampler2D tex; uniform vec4 tint; out vec4 color;\n"
                                           "void main() { color = texture(tex, v) * tint; }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(findUniform(r, "mvp") != nullptr);
    CHECK(findUniform(r, "tint") != nullptr);
    CHECK(findUniform(r, "tex") != nullptr);
    CHECK(findUniform(r, "unused") == nullptr);  // inactive uniforms are not reported
    const AttribInfo* pos = findAttrib(r, "pos");
    const AttribInfo* uv = findAttrib(r, "uv");
    CHECK(pos && pos->location == 3);
    CHECK(uv && uv->location == 0);
    CHECK_EQ(r.samplers.size(), size_t(1));
    CHECK(r.stages[0].msl.find("vertex") != std::string::npos);
    CHECK(r.stages[4].msl.find("fragment") != std::string::npos);
}

TEST(shader_attrib_binding_applies) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 a; in vec4 b; void main() { gl_Position = a + b; }\n"});
    in.shaders.push_back({Stage::Fragment, kFs});
    in.attribBindings["b"] = 0;
    in.attribBindings["a"] = 5;
    LinkResult r = link(in);
    CHECK(r.ok);
    CHECK(findAttrib(r, "a") && findAttrib(r, "a")->location == 5);
    CHECK(findAttrib(r, "b") && findAttrib(r, "b")->location == 0);
    // The MSL must use the GL locations.
    CHECK(r.stages[0].msl.find("[[attribute(5)]]") != std::string::npos);
}

TEST(shader_struct_array_names) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 330 core\nstruct S { float a; vec2 b[2]; };\nuniform S s[2]; uniform float f[3];\n"
                          "void main() { gl_Position = vec4(s[1].a, s[0].b[1], f[2]); }\n"});
    in.shaders.push_back({Stage::Fragment, kFs});
    LinkResult r = link(in);
    CHECK(r.ok);
    CHECK(findUniform(r, "s[0].a") != nullptr);
    CHECK(findUniform(r, "s[1].a") != nullptr);
    CHECK(findUniform(r, "s[1].b[0]") != nullptr);
    const UniformInfo* fa = findUniform(r, "f[0]");
    CHECK(fa && fa->size == 3);
    // Locations are consecutive per element and unique.
    std::vector<int> locations;
    for (const auto& u : r.uniforms)
        if (u.blockIndex < 0)
            for (int e = 0; e < u.size; ++e) locations.push_back(u.location + e);
    std::sort(locations.begin(), locations.end());
    CHECK(std::adjacent_find(locations.begin(), locations.end()) == locations.end());
}

TEST(shader_uniform_block_interface) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 330 core\nlayout(std140) uniform Camera { mat4 view; vec4 light; } cam;\n"
                          "void main() { gl_Position = cam.view * cam.light; }\n"});
    in.shaders.push_back({Stage::Fragment, kFs});
    LinkResult r = link(in);
    CHECK(r.ok);
    CHECK_EQ(r.blocks.size(), size_t(1));
    if (!r.blocks.empty()) {
        CHECK_EQ(r.blocks[0].name, std::string("Camera"));
        CHECK_EQ(r.blocks[0].dataSize, 80);
        CHECK_EQ(r.blocks[0].stageSlot[0], 2);
    }
    const UniformInfo* light = findUniform(r, "Camera.light");
    CHECK(light && light->offset == 64);
}

// wined3d links a Direct3D 9 vertex shader from two vertex shader objects: the
// body, and setup_vs_output, which writes gl_Position and declares it
// invariant. Only one position output may come out of the link (EverQuest,
// metalsharp/MetalSharp-Wine#222).
TEST(shader_invariant_position_in_one_unit) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 440\n#extension GL_ARB_cull_distance : enable\n"
                          "invariant gl_Position;\nlayout(location = 0) in vec4 vs_in0;\nout float ffp_varying_fogcoord;\nvoid setup_vs_output(in vec4[2]);\n"
                          "void main() { vec4 vs_out[2]; vs_out[0] = vs_in0; vs_out[1] = vs_in0.yxzw;\n"
                          "  setup_vs_output(vs_out); ffp_varying_fogcoord = gl_Position.w; }\n"});
    in.shaders.push_back({Stage::Vertex,
                          "#version 440\ninvariant gl_Position;\nout vec4 ffp_varying_diffuse;\n"
                          "void setup_vs_output(in vec4 outputs[2]) { ffp_varying_diffuse = outputs[1]; gl_Position = outputs[0]; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 440\nin vec4 ffp_varying_diffuse; in float ffp_varying_fogcoord; out vec4 c;\n"
                          "void main() { c = ffp_varying_diffuse * ffp_varying_fogcoord; }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[0].msl;
    size_t positions = 0;
    for (size_t at = msl.find("[[position"); at != std::string::npos; at = msl.find("[[position", at + 1)) ++positions;
    if (positions != 1) std::fprintf(stderr, "%s\n", msl.c_str());
    CHECK_EQ(positions, size_t(1));
}

// A std140 block's size includes the padding to a multiple of 16 bytes. Unity
// looks its single-pass stereo block up by name and size 16.
TEST(shader_uniform_block_size_padded) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 330 core\nlayout(std140) uniform UnityStereoEyeIndex { int unity_StereoEyeIndex; };\n"
                          "layout(std140) uniform Tail { vec4 a; float b; };\n"
                          "void main() { gl_Position = vec4(float(unity_StereoEyeIndex)) + a * b; }\n"});
    in.shaders.push_back({Stage::Fragment, kFs});
    LinkResult r = link(in);
    CHECK(r.ok);
    CHECK_EQ(r.blocks.size(), size_t(2));
    for (const auto& b : r.blocks) {
        if (b.name == "UnityStereoEyeIndex") CHECK_EQ(b.dataSize, 16);
        if (b.name == "Tail") CHECK_EQ(b.dataSize, 32);
    }
}

TEST(shader_legacy_glsl_110) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 110\nattribute vec4 pos; uniform mat4 m; varying vec2 v;\n"
                          "void main() { v = pos.xy; gl_Position = m * pos; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 110\nvarying vec2 v; uniform sampler2D t;\nvoid main() { gl_FragColor = texture2D(t, v); }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CHECK(findUniform(r, "m") != nullptr);
    CHECK(findAttrib(r, "pos") != nullptr);
}

// A legacy sampler named after a GLSL 1.30 texture function, read with
// texture2D (Another Brick in the Mall's v3f-t2f-c4f.frag, issue #100): the
// upgrade's texture() calls still reach the function, and the program
// reports the uniform by its own name.
TEST(shader_legacy_sampler_named_texture) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "void main() { gl_TexCoord[0] = gl_MultiTexCoord0; gl_FrontColor = gl_Color;\n"
                                         "    gl_Position = ftransform(); }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "uniform sampler2D texture;\nuniform sampler2D textureLod;\n"
                          "void main() {\n"
                          "    float a = texture2D(texture, gl_TexCoord[0].xy).r;\n"
                          "    float b = texture2DLod(textureLod, gl_TexCoord[0].xy, 0.0).r;\n"
                          "    gl_FragColor = vec4(gl_Color.rgb, gl_Color.a * a * b);\n"
                          "}\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CHECK(findUniform(r, "texture") != nullptr);
    CHECK(findUniform(r, "textureLod") != nullptr);
    // Other types too, in any stage: a texture matrix named texture, read
    // next to a texture lookup (fate/stay night REMASTERED, issue #134).
    LinkInput matrix;
    matrix.shaders.push_back({Stage::Vertex, "#version 120\nuniform mat4 texture;\nuniform sampler2D heights;\n"
                                             "attribute vec4 pos;\nvarying vec4 uv;\n"
                                             "void main() { uv = texture * pos;\n"
                                             "    gl_Position = pos + texture2DLod(heights, pos.xy, 0.0); }\n"});
    matrix.shaders.push_back({Stage::Fragment, "#version 120\nvarying vec4 uv;\nuniform sampler2D s;\n"
                                               "void main() { float texture = uv.w;\n"
                                               "    gl_FragColor = texture2D(s, uv.xy) * texture; }\n"});
    LinkResult m = link(matrix);
    if (!m.ok) std::fprintf(stderr, "%s\n", m.log.c_str());
    CHECK(m.ok);
    // texture() itself, called (GLSL 1.30) or named by a macro, stays the function.
    CompileResult called = compile(Stage::Fragment, "#version 130\nuniform sampler2D t; in vec2 uv;\n"
                                                    "#define TEX texture\n"
                                                    "void main() { gl_FragColor = texture (t, uv) + TEX(t, uv); }\n");
    if (!called.ok) std::fprintf(stderr, "%s\n", called.log.c_str());
    CHECK(called.ok);
}

TEST(shader_legacy_macros) {
    // Built-ins and legacy functions inside #define bodies are rewritten too.
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 120\n#define MVP gl_ModelViewProjectionMatrix\nvarying vec2 v;\n"
                          "void main() { v = gl_MultiTexCoord0.xy; gl_Position = MVP * gl_Vertex; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 120\n#define TEX(s, c) texture2D(s, c)\n#define OUT(x) \\\n    gl_FragColor = x\n"
                          "varying vec2 v; uniform sampler2D t;\nvoid main() { OUT(TEX(t, v)); }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
}

// GL_EXT_gpu_shader4 in GLSL 1.20, as OpenMW's shaders require it (issue
// #42): integers, bitwise operators and the extension's texel fetches, with
// the compatibility built-ins and the line numbers of the original.
TEST(shader_legacy_gpu_shader4) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 120\n\n#if 1\n    #extension GL_EXT_gpu_shader4: require\n#endif\n"
                          "varying vec2 uv;\n"
                          "void main() { uv = gl_MultiTexCoord0.xy; gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 120\n#extension GL_EXT_gpu_shader4 : enable\n"
                          "uniform sampler2D t; uniform isampler2D it; uniform sampler2DArray ta; varying vec2 uv;\n"
                          "void main() {\n"
                          "#ifdef GL_EXT_gpu_shader4\n"
                          "    vec2 textureSize = textureSize2D(t, 0);\n"  // OpenMW's alpha.glsl names a variable so
                          "    ivec2 size = ivec2(textureSize);\n"
                          "    int bits = (int(uv.x * 255.0) & 0xf0) >> 4;\n"
                          "    gl_FragData[0] = texelFetch2D(t, ivec2(uv * vec2(size)), 0) * float(bits)\n"
                          "        + vec4(texelFetch2DOffset(it, ivec2(0), 0, ivec2(1)))\n"
                          "        + texture2DArray(ta, vec3(uv, 1.0)) + texture2DLodOffset(t, uv, 1.0, ivec2(-1, 1));\n"
                          "#endif\n"
                          "}\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CompileResult bad = compile(Stage::Fragment, "#version 120\n#extension GL_EXT_gpu_shader4 : require\n\nvoid main() { undeclared = 1; }\n");
    CHECK(!bad.ok);
    CHECK(bad.log.find("0:4:") != std::string::npos);
    if (bad.log.find("0:4:") == std::string::npos) std::fprintf(stderr, "%s\n", bad.log.c_str());
}

// GLSL 1.10's texture functions in core GLSL 1.40+, which drivers accept
// (SpaceEngine's #version 460 core atmosphere shaders call texture2D, issue
// #35), with bias in fragment shaders and shadow lookups as vec4. A shader
// that defines one itself keeps its own.
TEST(shader_core_legacy_texture_functions) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 460 core\nlayout(location = 0) in vec2 p; uniform sampler2D h;\n"
                                         "out vec2 uv;\n"
                                         "void main() { uv = p; gl_Position = vec4(p, texture2DLod(h, p, 0.0).r, 1.0); }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 460 core\nin vec2 uv; uniform sampler2D t; uniform samplerCube c;\n"
                          "uniform sampler2DShadow s; out vec4 o;\n"
                          "void main() {\n"
                          "    vec4 textureSize = texture2D(t, uv, 1.0);\n"
                          "    o = textureSize + textureCube(c, vec3(uv, 1.0)) + shadow2D(s, vec3(uv, 0.5)) + texture2DProj(t, vec3(uv, 2.0));\n"
                          "}\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CompileResult own = compile(Stage::Fragment, "#version 460 core\nuniform sampler2D t; out vec4 o;\n"
                                                 "vec4 texture2D(sampler2D s, vec2 p) { return texture(s, p) * 2.0; }\n"
                                                 "void main() { o = texture2D(t, vec2(0.5)); }\n");
    if (!own.ok) std::fprintf(stderr, "%s\n", own.log.c_str());
    CHECK(own.ok);
    // SpaceEngine's header: comments before #version, and an #extension in a
    // conditional; the functions go after both, and line numbers stay.
    CompileResult header = compile(Stage::Fragment, "// Atmosphere\n/* scattering\n   tables */\n#version 460 core\n\n"
                                                    "#ifdef LOG_Z_BUFFER_FS\n#extension GL_ARB_conservative_depth : enable\n#endif\n"
                                                    "#define _FRAGMENT_\nuniform sampler2D t; out vec4 o;\n"
                                                    "void main() { o = texture2D(t, vec2(0.5)) + undeclared; }\n");
    CHECK(!header.ok);
    CHECK(header.log.find("0:11:") != std::string::npos && header.log.find("undeclared") != std::string::npos);
    if (header.log.find("0:11:") == std::string::npos) std::fprintf(stderr, "%s\n", header.log.c_str());
    CompileResult headerOk = compile(Stage::Fragment, "// Atmosphere\n#version 460 core\n#ifdef X\n#extension GL_ARB_conservative_depth : enable\n"
                                                      "#endif\nuniform sampler2D t; out vec4 o;\nvoid main() { o = texture2D(t, vec2(0.5)); }\n");
    if (!headerOk.ok) std::fprintf(stderr, "%s\n", headerOk.log.c_str());
    CHECK(headerOk.ok);
    CompileResult line = compile(Stage::Fragment, "#version 460 core\nuniform sampler2D t; out vec4 o;\n\n"
                                                  "void main() { o = texture2D(t, vec2(0.5)) + undeclared; }\n");
    CHECK(!line.ok);
    CHECK(line.log.find("0:4:") != std::string::npos);
    if (line.log.find("0:4:") == std::string::npos) std::fprintf(stderr, "%s\n", line.log.c_str());
}

TEST(shader_legacy_fragdata) {
    UpgradeResult u = upgradeLegacyGlsl(Stage::Fragment, "#version 120\nvoid main() { gl_FragData[1] = vec4(1.0); }\n");
    CHECK(u.ok);
    CHECK(u.source.find("wmgl_FragData[1]") != std::string::npos);
    CHECK(u.source.find("#version 140") == 0);
    UpgradeResult both = upgradeLegacyGlsl(Stage::Fragment,
                                           "#version 120\nvoid main() { gl_FragColor = vec4(0.0); gl_FragData[0] = vec4(1.0); }\n");
    CHECK(!both.ok);
}

// Doom 3 BFG's generated GLSL (issue #25): GLSL 1.50 without a profile that
// redeclares built-ins and uses the compatibility profile's, as desktop
// drivers accept.
TEST(shader_glsl150_redeclared_compatibility_builtins) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 150\n#define PC\n\nuniform vec4 _va_[4];\n"
                          "in vec4 in_Position;\nin vec2 in_TexCoord;\nin vec4 in_Color;\n\n"
                          "out vec4 gl_Position;\nout vec4 vofi_TexCoord0;\nout vec4 gl_FrontColor;\n\n"
                          "void main() {\n\tgl_Position . x = dot ( in_Position , _va_[0] ) ;\n"
                          "\tgl_Position . y = dot ( in_Position , _va_[1] ) ;\n"
                          "\tgl_Position . z = dot ( in_Position , _va_[2] ) ;\n"
                          "\tgl_Position . w = dot ( in_Position , _va_[3] ) ;\n"
                          "\tvofi_TexCoord0 = vec4 ( in_TexCoord , 0 , 0 ) ;\n"
                          "\tgl_FrontColor = in_Color ;\n}\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 150\n#define PC\n\nuniform sampler2D samp0;\n\n"
                          "in vec4 gl_FragCoord;\nin vec4 vofi_TexCoord0;\nin vec4 gl_Color;\n\n"
                          "out vec4 gl_FragColor;\nout float gl_FragDepth;\n\n"
                          "void main() {\n\tgl_FragColor = texture ( samp0 , vofi_TexCoord0 . xy ) * gl_Color ;\n"
                          "\tgl_FragDepth = gl_FragCoord . z ;\n}\n"});
    for (const ShaderSource& shader : in.shaders) {
        CompileResult c = compile(shader.stage, shader.source);
        if (!c.ok) std::fprintf(stderr, "%s\n", c.log.c_str());
        CHECK(c.ok);
    }
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CHECK(findAttrib(r, "in_Position") != nullptr);
    CHECK(findAttrib(r, "in_Color") != nullptr);
    CHECK(findUniform(r, "samp0") != nullptr);

    const std::string relaxed = relaxDesktopGlsl("#version 150\nout vec4 gl_Position;\nout vec4 gl_FrontColor;\n"
                                                 "void main() { gl_FrontColor = vec4(1.0); }\n");
    CHECK(relaxed.find("#version 150 compatibility\n") == 0);
    CHECK(relaxed.find("gl_Position") == std::string::npos);
    CHECK(relaxed.find("out vec4 gl_FrontColor;") != std::string::npos);  // glslang takes this one
    CHECK_EQ(std::count(relaxed.begin(), relaxed.end(), '\n'), 4);        // line numbers stay
    // Without compatibility built-ins the profile stays core; an explicit
    // core profile stays strict.
    CHECK(relaxDesktopGlsl("#version 150\nout vec4 gl_Position;\nvoid main() {}\n").find("#version 150\n") == 0);
    CHECK(relaxDesktopGlsl("#version 150 core\nout vec4 gl_FrontColor;\n").find("#version 150 core\n") == 0);
    // Redeclarations with qualifiers are kept.
    CHECK(relaxDesktopGlsl("#version 150\nlayout(origin_upper_left) in vec4 gl_FragCoord;\n").find("gl_FragCoord") !=
          std::string::npos);
}

TEST(shader_version_parsing) {
    CHECK_EQ(parseGlslVersion("// comment\n/* block */\n#version 330 core\n").number, 330);
    CHECK(!parseGlslVersion("#version 330 core\n").compatibility);
    CHECK(parseGlslVersion("#version 150 compatibility\n").compatibility);
    CHECK(parseGlslVersion("void main() {}").compatibility);
    CHECK_EQ(parseGlslVersion("void main() {}").number, 110);
}

TEST(shader_transform_feedback_vertex_capture) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 330 core\nin vec4 pos; out vec3 a; flat out ivec2 b; out float c[3];\n"
                          "void main() { a = pos.xyz; b = ivec2(gl_VertexID); c[0] = 1.0; c[1] = 2.0; c[2] = 3.0; gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, kFs});
    in.transformFeedbackVaryings = {"gl_Position", "a", "b", "c[1]"};
    in.transformFeedbackMode = GL_INTERLEAVED_ATTRIBS;
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK_EQ(r.transformFeedback.size(), static_cast<size_t>(4));
    CHECK_EQ(r.xfbStride[0], 4u + 3u + 2u + 1u);
    CHECK(r.xfbVertexCapture);
    if (r.transformFeedback.size() == 4) {
        CHECK_EQ(r.transformFeedback[3].offset, 9u);
        CHECK(r.transformFeedback[3].type == GL_FLOAT && r.transformFeedback[3].size == 1);
    }
    const std::string& msl = r.stages[static_cast<int>(Stage::Vertex)].msl;
    CHECK(msl.find("[[buffer(30)]]") != std::string::npos);
    CHECK(msl.find("[[buffer(16)]]") != std::string::npos);

    in.transformFeedbackMode = GL_SEPARATE_ATTRIBS;
    in.transformFeedbackVaryings = {"a", "c"};  // c is 3 components: allowed separately
    r = link(in);
    CHECK(r.ok && r.xfbBufferCount == 2 && r.xfbStride[0] == 3 && r.xfbStride[1] == 3);
}

TEST(shader_transform_feedback_link_errors) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nout vec4 a; out mat2 m; void main() { a = vec4(1); m = mat2(1); gl_Position = a; }\n"});
    in.shaders.push_back({Stage::Fragment, kFs});
    in.transformFeedbackVaryings = {"missing"};
    CHECK(!link(in).ok);
    in.transformFeedbackVaryings = {"a", "a"};
    CHECK(!link(in).ok);
    in.transformFeedbackVaryings = {"a[0]"};
    CHECK(!link(in).ok);
    in.transformFeedbackMode = GL_SEPARATE_ATTRIBS;
    in.transformFeedbackVaryings = {"m", "a"};  // m has 4 components: fine; 5 would not be
    CHECK(link(in).ok);
    LinkInput fragmentOnly;
    fragmentOnly.shaders.push_back({Stage::Fragment, kFs});
    fragmentOnly.transformFeedbackVaryings = {"color"};
    CHECK(!link(fragmentOnly).ok);
}

TEST(shader_geometry_emulation) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex,
                          "#version 330 core\nin vec4 pos; out VS_OUT { vec4 color; } vs_out; out float w;\n"
                          "void main() { vs_out.color = pos; w = 2.0; gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Geometry,
                          "#version 330 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 4) out;\n"
                          "in VS_OUT { vec4 color; } gs_in[]; in float w[];\nuniform float scale; uniform sampler2D tex;\n"
                          "out vec4 fcol; flat out int prim;\n"
                          "void emit(int i) { fcol = gs_in[i].color * texture(tex, vec2(0.5)) * w[i]; prim = gl_PrimitiveIDIn;\n"
                          "    gl_Position = gl_in[i].gl_Position * scale; EmitVertex(); }\n"
                          "void main() { for (int i = 0; i < 3; ++i) emit(i); EndPrimitive(); }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 330 core\nin vec4 fcol; flat in int prim; uniform vec4 tint; out vec4 color;\n"
                          "void main() { color = fcol * tint + float(prim); }\n"});
    in.transformFeedbackVaryings = {"fcol", "gl_Position"};
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CHECK(r.geometry.active);
    CHECK_EQ(r.geometryInputType, static_cast<GLenum>(GL_TRIANGLES));
    CHECK_EQ(r.geometryOutputType, static_cast<GLenum>(GL_TRIANGLE_STRIP));
    CHECK_EQ(r.geometryVerticesOut, 4);
    CHECK_EQ(r.geometry.inputStride, 4u + 4u + 1u);   // gl_Position, VS_OUT.color, w
    CHECK_EQ(r.geometry.outputStride, 4u + 4u + 1u);  // gl_Position, fcol, prim
    CHECK(r.transformFeedback.size() == 2 && r.xfbStride[0] == 8u);
    CHECK(!r.geometry.kernel.msl.empty() && !r.geometry.passthrough.msl.empty());
    CHECK(r.geometry.kernel.msl.find("kernel void") != std::string::npos);
    const UniformInfo* tex = findUniform(r, "tex");
    CHECK(tex && tex->samplerSlot >= 0 && r.samplers[tex->samplerSlot].stageTexture[static_cast<int>(Stage::Compute)] == 0);
    CHECK(findUniform(r, "scale") != nullptr);
    CHECK(r.stages[static_cast<int>(Stage::Vertex)].mslNoRaster.find("[[buffer(16)]]") != std::string::npos);
}

TEST(shader_fragment_point_coord_and_flat) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos; flat out int id; void main() { id = 1; gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nflat in int id; out vec4 color;\n"
                                           "void main() { color = vec4(gl_PointCoord, float(id), 1.0); }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    const StageOutput& fs = r.stages[static_cast<int>(Stage::Fragment)];
    CHECK(fs.usesPointCoord && fs.flatInputs);
    CHECK(fs.msl.find("wmgl_fs_driver[0]") != std::string::npos);
    in.shaders[1].source = "#version 330 core\nout vec4 color; void main() { color = vec4(1.0); }\n";
    r = link(in);
    CHECK(r.ok && !r.stages[static_cast<int>(Stage::Fragment)].usesPointCoord && !r.stages[static_cast<int>(Stage::Fragment)].flatInputs);
}

TEST(shader_instance_id_excludes_base_instance) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nflat out int id; void main() { id = gl_InstanceID; gl_Position = vec4(0.0); }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nflat in int id; out vec4 color; void main() { color = vec4(float(id)); }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    // GL's gl_InstanceID does not include the base instance (GL_ARB_base_instance).
    const std::string& msl = r.stages[static_cast<int>(Stage::Vertex)].msl;
    CHECK(msl.find("[[base_instance]]") != std::string::npos);
}

TEST(shader_base_instance_uses_native_attribute) {
    // gl_BaseInstance (and gl_BaseInstanceARB) maps directly to Metal's
    // [[base_instance]] rather than a uniform, and reading gl_InstanceID in the
    // same vertex stage reuses that parameter instead of declaring a second.
    auto checkNative = [](const char* vs) {
        LinkInput in;
        in.shaders.push_back({Stage::Vertex, vs});
        in.shaders.push_back({Stage::Fragment, "#version 450 core\nflat in ivec2 ids; out vec4 o; void main() { o = vec4(ids, 0, 1); }\n"});
        LinkResult r = link(in);
        CHECK(r.ok);
        CHECK_EQ(r.builtinUniforms.baseInstance, -1);
        const std::string& msl = r.stages[static_cast<int>(Stage::Vertex)].msl;
        const size_t first = msl.find("[[base_instance]]");
        CHECK(first != std::string::npos);
        CHECK(msl.find("[[base_instance]]", first + 1) == std::string::npos);
        CHECK(msl.find("wmgl_instance_index - ") != std::string::npos);
    };
    checkNative("#version 460 core\nflat out ivec2 ids; void main() { ids = ivec2(gl_BaseInstance, gl_InstanceID); gl_Position = vec4(0.0); }\n");
    checkNative("#version 450 core\n#extension GL_ARB_shader_draw_parameters : require\n"
                "flat out ivec2 ids; void main() { ids = ivec2(gl_BaseInstanceARB, gl_InstanceID); gl_Position = vec4(0.0); }\n");
}

TEST(shader_explicit_attrib_location_beats_binding) {
    // layout(location) wins over glBindAttribLocation, and stays reserved.
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nlayout(location = 0) in vec4 pos; in vec4 color; out vec4 c;\n"
                                         "void main() { c = color; gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nin vec4 c; out vec4 o; void main() { o = c; }\n"});
    in.attribBindings["pos"] = 5;
    LinkResult r = link(in);
    CHECK(r.ok);
    CHECK(findAttrib(r, "pos") && findAttrib(r, "pos")->location == 0);
    CHECK(findAttrib(r, "color") && findAttrib(r, "color")->location == 1);
}

TEST(shader_fragment_output_explicit_index) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos; void main() { gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nlayout(location = 0, index = 0) out vec4 o0;\n"
                                           "layout(location = 0, index = 1) out vec4 o1;\n"
                                           "void main() { o0 = vec4(1.0); o1 = vec4(0.5); }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    bool sawIndex1 = false;
    for (const FragOutputInfo& f : r.fragOutputs) {
        if (f.name == "o0") CHECK(f.location == 0 && f.index == 0);
        if (f.name == "o1") sawIndex1 = f.location == 0 && f.index == 1;
    }
    CHECK(sawIndex1);
}

TEST(shader_struct_sampler_members) {
    // glslang moves samplers out of struct uniforms; its place holder is not a uniform.
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos; out vec2 uv; void main() { uv = pos.xy; gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nstruct S { sampler2D t; float k; };\nuniform S s;\nin vec2 uv; out vec4 o;\n"
                                           "void main() { o = texture(s.t, uv) * s.k; }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    CHECK_EQ(r.uniforms.size(), size_t(2));
    for (const UniformInfo& u : r.uniforms) CHECK(u.name.find("/*") == std::string::npos);
    const UniformInfo* k = findUniform(r, "s.k");
    const UniformInfo* t = findUniform(r, "s.t");
    CHECK(k && k->samplerSlot < 0);
    CHECK(t && t->samplerSlot >= 0);
}

TEST(shader_legacy_declarations_outside_conditionals) {
    // Declarations must not land inside a compiled-out #ifdef block.
    const char* fs = "#version 120\n#ifdef GL_ES\nprecision mediump float;\n#endif\nvarying vec4 vv;\n"
                     "void main() { gl_FragColor = vv; }\n";
    UpgradeResult u = upgradeLegacyGlsl(Stage::Fragment, fs);
    CHECK(u.ok);
    CHECK(u.source.find("out vec4 wmgl_FragColor;") < u.source.find("#ifdef GL_ES"));
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "attribute vec4 pos; varying vec4 vv; void main() { gl_Position = pos; vv = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, fs});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
}

TEST(shader_legacy_redeclared_builtin_varyings) {
    // GLSL 1.10 lets shaders size gl_TexCoord; 1.30 adds interpolation qualifiers.
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 120\nvarying vec4 gl_TexCoord[2];\n"
                                         "void main() { gl_Position = ftransform(); gl_TexCoord[0] = gl_MultiTexCoord0; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 120\nuniform sampler2D t;\nvarying vec4 gl_TexCoord[2];\n"
                                           "void main() { gl_FragColor = texture2D(t, gl_TexCoord[0].xy); }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    LinkInput flat;
    flat.shaders.push_back({Stage::Vertex, "#version 130\nflat out vec4 gl_FrontColor;\n"
                                           "void main() { gl_Position = ftransform(); gl_FrontColor = gl_Color; }\n"});
    flat.shaders.push_back({Stage::Fragment, "#version 130\nflat in vec4 gl_Color;\nvoid main() { gl_FragColor = gl_Color; }\n"});
    r = link(flat);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CHECK(r.ok && r.stages[static_cast<int>(Stage::Fragment)].flatInputs);
}

TEST(shader_legacy_helpers_in_several_objects) {
    // Generated helpers must not be defined once per shader object of a stage.
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 120\nvec4 xf() { return ftransform(); }\n"});
    in.shaders.push_back({Stage::Vertex, "#version 120\nvec4 xf();\n"
                                         "void main() { gl_Position = xf() + ftransform(); gl_TexCoord[0] = gl_MultiTexCoord0; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 120\nuniform sampler2DShadow sh;\n"
                                           "vec4 light() { return gl_LightSource[0].diffuse * shadow2D(sh, vec3(0.5)); }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 120\nuniform sampler2DShadow sh; uniform sampler2D t;\nvec4 light();\n"
                                           "void main() { gl_FragColor = light() + shadow2DProj(sh, vec4(texture2D(t, gl_TexCoord[0].xy).xy, "
                                           "0.5, 1.0)).r * vec4(1.0); }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    UpgradeResult u = upgradeLegacyGlsl(Stage::Fragment, "#version 120\nuniform sampler2DShadow s;\n"
                                                         "void main() { gl_FragColor = shadow2D(s, vec3(f(1.0), 0.5, 0.5)); }\n");
    CHECK(u.source.find("vec4(texture(s, vec3(f(1.0), 0.5, 0.5)))") != std::string::npos);
}

TEST(shader_separable_block_varyings_match_by_block_name) {
    auto locations = [](const std::string& msl) {
        std::set<std::string> found;
        for (size_t at = msl.find("[[user(locn"); at != std::string::npos; at = msl.find("[[user(locn", at + 1))
            found.insert(msl.substr(at, msl.find(')', at) - at));
        return found;
    };
    LinkInput vs;
    vs.separable = true;
    vs.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos; out VS_OUT { vec4 c; } vs_out;\n"
                                         "void main() { gl_Position = pos; vs_out.c = pos; }\n"});
    LinkInput fs;
    fs.separable = true;
    fs.shaders.push_back({Stage::Fragment, "#version 330 core\nin VS_OUT { vec4 c; } fs_in; out vec4 o; void main() { o = fs_in.c; }\n"});
    LinkResult v = link(vs), f = link(fs);
    CHECK(v.ok && f.ok);
    CHECK(!locations(f.stages[static_cast<int>(Stage::Fragment)].msl).empty());
    CHECK(locations(v.stages[static_cast<int>(Stage::Vertex)].msl) == locations(f.stages[static_cast<int>(Stage::Fragment)].msl));
    // With a geometry stage, the pass-through stage declares the same hashed locations.
    LinkInput vg = vs;
    vg.shaders.push_back({Stage::Geometry, "#version 330 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\n"
                                           "in VS_OUT { vec4 c; } gs_in[]; out VS_OUT { vec4 c; } gs_out;\n"
                                           "void main() { for (int i = 0; i < 3; ++i) { gs_out.c = gs_in[i].c; "
                                           "gl_Position = gl_in[i].gl_Position; EmitVertex(); } }\n"});
    LinkResult g = link(vg);
    if (!g.ok) std::fprintf(stderr, "%s\n", g.log.c_str());
    CHECK(g.ok && g.geometry.active);
    CHECK(g.ok && locations(g.geometry.passthrough.msl) == locations(f.stages[static_cast<int>(Stage::Fragment)].msl));
}

TEST(shader_glsl420_pack_rules) {
    // invariant inputs outside the vertex stage, in any qualifier order.
    CHECK(compile(Stage::Fragment, "#version 420\nhighp in layout(location = 1) smooth invariant vec4 v;\n"
                                   "out vec4 o; void main() { o = v; }\n").ok);
    CHECK(!compile(Stage::Vertex, "#version 420\ninvariant in vec4 v; void main() { gl_Position = v; }\n").ok);
    // Image bindings name image units; block bindings stay below GL_MAX_UNIFORM_BUFFER_BINDINGS.
    CHECK(compile(Stage::Fragment, "#version 420\nlayout(binding = 15, rgba8) readonly uniform image2D i;\n"
                                   "out vec4 o; void main() { o = imageLoad(i, ivec2(0)); }\n").ok);
    CHECK(!compile(Stage::Fragment, "#version 420\nlayout(binding = 16, rgba8) readonly uniform image2D i;\n"
                                    "out vec4 o; void main() { o = imageLoad(i, ivec2(0)); }\n").ok);
    CHECK(compile(Stage::Fragment, "#version 420\nlayout(std140, binding = 82) uniform B { vec4 a; } b[2];\n"
                                   "out vec4 o; void main() { o = b[1].a; }\n").ok);
    CHECK(!compile(Stage::Fragment, "#version 420\nlayout(std140, binding = 82) uniform B { vec4 a; } b[3];\n"
                                    "out vec4 o; void main() { o = b[2].a; }\n").ok);
}

TEST(shader_fourteen_uniform_blocks_per_stage) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 420\nlayout(std140, binding = 2) uniform G { vec4 a; } g[14];\n"
                                         "void main() { vec4 s = vec4(0); for (int i = 0; i < 14; ++i) s += g[i].a;\n"
                                         "gl_Position = s; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 420\nout vec4 o; void main() { o = vec4(1); }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok && r.blocks.size() == 14);
    if (r.blocks.size() == 14) CHECK_EQ(r.blocks[13].stageSlot[0], static_cast<int>(kSlotFirstUniformBlock + 13));
}

TEST(shader_rectangle_texture_outside_fragment_stages) {
    // Translated back to GLSL for the tessellation control kernel, which has no textureLod for rectangles.
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 420\nout vec4 v; void main() { v = vec4(1); gl_Position = vec4(0); }\n"});
    in.shaders.push_back({Stage::TessControl, "#version 420\nlayout(vertices = 1) out; in vec4 v[]; out vec4 c[];\n"
                                              "uniform sampler2DRect r;\n"
                                              "void main() { c[gl_InvocationID] = v[gl_InvocationID] + texture(r, vec2(0)) +\n"
                                              "texelFetch(r, ivec2(0)); gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = 1.0; }\n"});
    in.shaders.push_back({Stage::TessEval, "#version 420\nlayout(isolines, point_mode) in; in vec4 c[]; out vec4 e;\n"
                                           "void main() { e = c[0]; gl_Position = vec4(0); }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 420\nin vec4 e; out vec4 o; void main() { o = e; }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
}

// ---- GL 4.3 reflection (program interface query)

namespace {

LinkResult link43(const char* vs, const char* fs, Stage first = Stage::Vertex) {
    LinkInput in;
    if (vs) in.shaders.push_back({first, vs});
    if (fs) in.shaders.push_back({Stage::Fragment, fs});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    return r;
}

const char* kPassFs = "#version 430 core\nout vec4 color;\nvoid main() { color = vec4(1.0); }\n";

}  // namespace

// Storage blocks: a non-last member sized by its largest constant index
// moves the members after it (glslang relays the block at link).
TEST(shader_ssbo_implicitly_sized_member_offsets) {
    LinkResult r = link43("#version 430 core\nlayout(std430) buffer B { vec4 a[]; vec4 b[]; } g;\n"
                          "void main() { gl_Position = g.a[1] + g.b[gl_VertexID]; }\n",
                          kPassFs);
    CHECK(r.ok);
    CHECK_EQ(r.bufferVariables.size(), size_t(2));
    if (r.bufferVariables.size() == 2) {
        CHECK_EQ(r.bufferVariables[0].size, 2);
        CHECK_EQ(r.bufferVariables[1].offset, 32);
        CHECK_EQ(r.bufferVariables[1].size, 0);  // unsized
    }
}

// Buffer variables of a top-level array of arrays: the first outer element
// only, each innermost array once (GL 4.3 section 7.3.1.1).
TEST(shader_ssbo_top_level_array_names) {
    LinkResult r = link43(nullptr, "#version 430 core\nbuffer Block { vec4 a[5][4][3]; vec4 d[]; };\nout vec4 color;\n"
                                   "void main() { color = a[0][0][0] + d[0]; }\n");
    CHECK(r.ok);
    CHECK_EQ(r.bufferVariables.size(), size_t(5));
    if (r.bufferVariables.size() == 5) {
        CHECK(r.bufferVariables[0].name == "a[0][0][0]");
        CHECK(r.bufferVariables[3].name == "a[0][3][0]");
        CHECK_EQ(r.bufferVariables[0].size, 3);
        CHECK_EQ(r.bufferVariables[0].topLevelArraySize, 5);
        CHECK(r.bufferVariables[0].topLevelArrayStride > 0);
        CHECK(r.bufferVariables[4].name == "d[0]");
        CHECK_EQ(r.bufferVariables[4].topLevelArraySize, 1);  // a plain array is not a top-level array
    }
}

// Uniforms are referenced by the stages whose code reads them, although the
// default block is shared; arrays of blocks per element.
TEST(shader_uniform_referenced_by_stage) {
    LinkResult r = link43("#version 430 core\nuniform vec4 a;\nvoid main() { gl_Position = a; }\n",
                          "#version 430 core\nuniform vec4 b;\nuniform B { vec4 c; } e[2];\nout vec4 color;\n"
                          "void main() { color = b + e[1].c; }\n");
    CHECK(r.ok);
    const UniformInfo* a = findUniform(r, "a");
    const UniformInfo* b = findUniform(r, "b");
    CHECK(a && a->stageMask == 1u << static_cast<int>(Stage::Vertex));
    CHECK(b && b->stageMask == 1u << static_cast<int>(Stage::Fragment));
    CHECK_EQ(r.blocks.size(), size_t(2));
    if (r.blocks.size() == 2) {
        CHECK_EQ(r.blocks[0].stageMask, 0u);
        CHECK_EQ(r.blocks[1].stageMask, 1u << static_cast<int>(Stage::Fragment));
    }
}

// Explicit uniform locations (GL 4.3): unused ones stay reserved, implicit
// ones take the lowest free locations, overlaps fail to link.
TEST(shader_explicit_uniform_locations) {
    LinkResult r = link43("#version 430 core\nlayout(location = 0) uniform float unused;\nlayout(location = 2) uniform vec4 b;\n"
                          "uniform vec4 c[2];\nuniform vec4 d;\nvoid main() { gl_Position = b + c[1] + d; }\n",
                          kPassFs);
    CHECK(r.ok);
    const UniformInfo* b = findUniform(r, "b");
    const UniformInfo* c = findUniform(r, "c[0]");
    const UniformInfo* d = findUniform(r, "d");
    CHECK(b && b->location == 2);
    CHECK(c && c->location == 3);
    CHECK(d && d->location == 1);
    LinkResult bad = link43("#version 430 core\nlayout(location = 1) uniform vec4 x[2];\nlayout(location = 2) uniform vec4 y;\n"
                            "void main() { gl_Position = x[0] + y; }\n",
                            kPassFs);
    CHECK(!bad.ok);
}

// Program inputs and outputs of a separable vertex-only program: block
// members and built-ins under their GL names.
TEST(shader_program_interface_inputs_outputs) {
    LinkInput in;
    in.separable = true;
    in.shaders.push_back({Stage::Vertex, "#version 430 core\nlayout(location = 0) in vec4 v;\nout Color { float r; vec4 c; } o;\n"
                                         "void main() { gl_Position = v + vec4(float(gl_VertexID)); o.r = 1.0; o.c = v; }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    auto has = [](const std::vector<InterfaceVariableInfo>& list, const char* name) {
        return std::any_of(list.begin(), list.end(), [&](const InterfaceVariableInfo& x) { return x.name == name; });
    };
    CHECK(has(r.programInputs, "v"));
    CHECK(has(r.programInputs, "gl_VertexID"));
    CHECK(has(r.programOutputs, "gl_Position"));
    CHECK(has(r.programOutputs, "Color.r"));
    CHECK(has(r.programOutputs, "Color.c"));
    CHECK(!has(r.programOutputs, "gl_PointSize"));
}

// A vertex input that is an array of matrices links (SPIRV-Cross flattens
// it into one Metal attribute per column).
TEST(shader_vertex_input_matrix_array) {
    LinkResult r = link43("#version 430 core\nin mat2x3 m[2];\nvoid main() { gl_Position = vec4(m[1][1], 1.0); }\n", kPassFs);
    CHECK(r.ok);
    CHECK(r.stages[0].msl.find("m_3 [[attribute(") != std::string::npos);
}

// A user-defined struct type whose name is an MSL keyword ("vertex", as in
// Mewgenics) compiles: the type's own name is renamed, like variable, function
// and member names are (issue #77).
TEST(shader_msl_reserved_struct_type_name) {
    const char* vs =
        "#version 430 core\n"
        "struct vertex { vec4 color; vec2 texcoord; };\n"
        "in vec4 in_color;\n"
        "void main() { vertex v; v.color = in_color; v.texcoord = in_color.xy;\n"
        "              gl_Position = v.color; }\n";
    const LinkResult r = link43(vs, kPassFs);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    CHECK(r.stages[0].msl.find("struct vertex\n") == std::string::npos);
}

// GLSL 4.30: an array of arrays with an initializer may leave any dimension
// unsized; the initializer sizes them.
TEST(shader_unsized_arrays_of_arrays_with_initializer) {
    const char* src =
        "#version 430 core\n"
        "uniform int x[2][][2][] = int[2][2][2][2](int[2][2][2](int[2][2](int[2](1, 2), int[2](3, 4)), int[2][2](int[2](5, 6), "
        "int[2](7, 8))), int[2][2][2](int[2][2](int[2](11, 12), int[2](13, 14)), int[2][2](int[2](15, 16), int[2](17, 18))));\n"
        "void main() { gl_Position = vec4(float(x[1][1][1][1])); }\n";
    const CompileResult r = compile(Stage::Vertex, src);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
}

// Draw parameters and gl_DepthRange become hidden uniforms declared before
// the first code, never inside a #define line before it.
TEST(shader_builtin_uniforms_after_defines) {
    CHECK(compile(Stage::Vertex, "#version 460 core\n#define CULL 1\n#define SHIFT \\\n  7\n"
                                 "layout(location = 0) in vec2 grid;\nout vec2 v;\n"
                                 "void main() { v = grid + vec2(float(gl_BaseInstance - SHIFT * gl_DrawID));\n"
                                 "#if CULL\n  gl_Position = vec4(gl_DepthRange.near);\n#endif\n}\n").ok);
}

// wined3d's literal constants: a global const initialized from a bit cast.
TEST(shader_bitcast_global_constants) {
    CHECK(compile(Stage::Fragment, "#version 440\n"
                                   "const vec4 lc0 = intBitsToFloat(ivec4(0x3f800000 /* 1.0 */, 0, 0, 0x3f000000));\n"
                                   "const uvec2 lc1 = floatBitsToUint(vec2(1.0, 2.0));\nout vec4 o;\n"
                                   "void main() { o = lc0 + vec4(lc1.xyxy); }\n").ok);
    // A const used where a constant expression is required keeps its const.
    CHECK(compile(Stage::Fragment, "#version 440\nconst int n = 2;\nuniform vec4 v[n];\nout vec4 o;\n"
                                   "void main() { o = v[1]; }\n").ok);
}

// A sampler array inside a struct is one uniform of the array's size
// (dEQP uniform_api.info_query.array_in_struct.sampler2D_samplerCube_both).
TEST(shader_struct_sampler_array_size) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 300 es\nin vec4 p; void main() { gl_Position = p; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 300 es\nprecision mediump float;\n"
                          "struct S { sampler2D m0; samplerCube m1; sampler2D m2[3]; };\n"
                          "uniform S u_var; out vec4 color;\n"
                          "void main() { color = texture(u_var.m0, vec2(0)) + texture(u_var.m1, vec3(0)) +\n"
                          "  texture(u_var.m2[0], vec2(0)) + texture(u_var.m2[1], vec2(0)) + texture(u_var.m2[2], vec2(0)); }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    const UniformInfo* m2 = findUniform(r, "u_var.m2[0]");
    CHECK(m2 && m2->size == 3);
}

// OpenGL ES contexts: GLSL ES 1.00 (no #version) compiles and links as the
// desktop GLSL compileEs makes of it, with its extensions' names.
TEST(shader_glsl_es_100) {
    const char* vs = "attribute vec4 a_pos; attribute vec2 a_uv; varying mediump vec2 v_uv;\n"
                     "void main() { v_uv = a_uv; gl_Position = a_pos; gl_PointSize = 1.0; }\n";
    const char* fs = "#extension GL_EXT_shader_texture_lod : enable\n#extension GL_OES_standard_derivatives : enable\n"
                     "precision mediump float; uniform sampler2D u_tex; varying vec2 v_uv;\n"
                     "void main() { gl_FragColor = texture2DLodEXT(u_tex, v_uv, 0.0) + vec4(dFdx(v_uv.x));\n"
                     "#if __VERSION__ == 100 && defined(GL_ES)\n gl_FragColor.a = 1.0;\n#endif\n}\n";
    EsCompileResult v = compileEs(Stage::Vertex, vs);
    EsCompileResult f = compileEs(Stage::Fragment, fs);
    CHECK(v.ok);
    CHECK(f.ok);
    if (!f.ok) std::fprintf(stderr, "%s\n", f.log.c_str());
    CHECK(f.desktop.find("gl_FragColor.a = 1.0") != std::string::npos);  // ES macros were expanded
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, v.desktop});
    in.shaders.push_back({Stage::Fragment, f.desktop});
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(findUniform(r, "u_tex") != nullptr);
}

// GLSL ES's own rules: no implicit int to float conversion, a default
// float precision in fragment shaders, and no desktop #version.
TEST(shader_glsl_es_rules) {
    CHECK(!compileEs(Stage::Vertex, "void main() { float x = 1; gl_Position = vec4(x); }\n").ok);
    CHECK(!compileEs(Stage::Fragment, "void main() { float x = 1.0; gl_FragColor = vec4(x); }\n").ok);
    CHECK(!compileEs(Stage::Vertex, "#version 330\nvoid main() { gl_Position = vec4(0); }\n").ok);
    CHECK(compileEs(Stage::Vertex, "#version 300 es\nin vec4 p; void main() { gl_Position = p; }\n").ok);
}

// Uniforms in several stages have one precision (GLSL ES 1.00 section 4.5.3).
TEST(shader_glsl_es_uniform_precision) {
    const char* vs = "uniform highp float u; void main() { gl_Position = vec4(u); }\n";
    const char* fsSame = "precision mediump float; uniform highp float u; void main() { gl_FragColor = vec4(u); }\n";
    const char* fsOther = "precision mediump float; uniform mediump float u; void main() { gl_FragColor = vec4(u); }\n";
    CHECK(checkEsLink({{Stage::Vertex, vs}, {Stage::Fragment, fsSame}}).empty());
    CHECK(!checkEsLink({{Stage::Vertex, vs}, {Stage::Fragment, fsOther}}).empty());
}

// KHR_blend_equation_advanced: the fragment shader's blend_support layouts
// are reflected, and the blend variant reads color 0 by framebuffer fetch.
TEST(shader_advanced_blend_support) {
    EsCompileResult v = compileEs(Stage::Vertex, "#version 320 es\nin vec4 p; void main() { gl_Position = p; }\n");
    EsCompileResult f = compileEs(Stage::Fragment, "#version 320 es\nprecision mediump float;\n"
                                                   "layout(blend_support_multiply, blend_support_hsl_hue) out;\n"
                                                   "layout(location = 0) out vec4 o; void main() { o = vec4(1.0); }\n");
    CHECK(v.ok);
    CHECK(f.ok);
    if (!f.ok) std::fprintf(stderr, "%s\n", f.log.c_str());
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, v.desktop});
    in.shaders.push_back({Stage::Fragment, f.desktop});
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.blendSupport & 1u);          // MULTIPLY
    CHECK(r.blendSupport & (1u << 11));  // HSL_HUE
    CHECK(!(r.blendSupport & (1u << 1)));
    const std::string msl = fragmentWithAdvancedBlend(r.stages[4].msl, 0);
    CHECK(msl.find("[[color(0)]]") != std::string::npos);
    CHECK(msl.find("wmgl_advanced_blend(out.") != std::string::npos);
}

// EXT_clip_cull_distance (no GLSL ES form in glslang): compiled as GLSL 4.50.
TEST(shader_glsl_es_clip_cull_distance) {
    EsCompileResult f = compileEs(Stage::Fragment,
                                  "#version 310 es\n\n#extension GL_EXT_clip_cull_distance : enable\n\nprecision highp float;\n\n"
                                  "flat in  int out_gs;\nout int out_fs;\n\nvoid main()\n{\n    if (out_gs == gl_MaxCullDistances)\n"
                                  "    {\n        out_fs = gl_MaxCullDistances;\n    }\n    else\n    {\n        out_fs = -1;\n    }\n}\n");
    CHECK(f.ok);
    if (!f.ok) std::fprintf(stderr, "%s\n", f.log.c_str());
    EsCompileResult v = compileEs(Stage::Vertex, "#version 300 es\n#extension GL_EXT_clip_cull_distance : require\n"
                                                 "in vec4 p; void main() { gl_Position = p; gl_ClipDistance[0] = p.x;"
                                                 " gl_CullDistance[0] = p.y; }\n");
    CHECK(v.ok);
    if (!v.ok) std::fprintf(stderr, "%s\n", v.log.c_str());
}

// Struct sampler array elements keep their own slots (each bound to its own
// texture), and unused leading elements still count (u_var.m3[0], size 3).
TEST(shader_struct_sampler_array_elements) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 300 es\nin vec4 p; void main() { gl_Position = p; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 300 es\nprecision mediump float;\n"
                          "struct S { sampler2D m2[2]; samplerCube m3[3]; };\n"
                          "uniform S u_var; out vec4 color;\n"
                          "void main() { color = texture(u_var.m2[0], vec2(0)) + texture(u_var.m2[1], vec2(0)) +\n"
                          "  texture(u_var.m3[2], vec3(0)); }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    const UniformInfo* m2 = findUniform(r, "u_var.m2[0]");
    const UniformInfo* m3 = findUniform(r, "u_var.m3[0]");
    CHECK(m2 && m2->size == 2);
    CHECK(m3 && m3->size == 3);
    CHECK(findUniform(r, "u_var.m3[2]") == nullptr);
    if (m2 && m3) {
        const int fs = static_cast<int>(Stage::Fragment);
        const int t0 = r.samplers[m2->samplerSlot].stageTexture[fs], t1 = r.samplers[m2->samplerSlot + 1].stageTexture[fs];
        CHECK(t0 >= 0 && t1 >= 0 && t0 != t1);
        CHECK(r.samplers[m3->samplerSlot + 2].stageTexture[fs] >= 0);
    }
}

// Transform feedback of a struct output's member ("s.member"), and stage
// interfaces matched by location under different names (GLSL ES 3.10).
TEST(shader_es_struct_feedback_and_location_matching) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, compileEs(Stage::Vertex,
                                                   "#version 310 es\nstruct S { highp float a; highp vec2 b; };\n"
                                                   "out S target; layout(location = 3) out highp vec4 shaderOutput;\n"
                                                   "void main() { target.a = 1.0; target.b = vec2(2.0); shaderOutput = vec4(3.0);"
                                                   " gl_Position = vec4(0.0); }\n").desktop});
    in.shaders.push_back({Stage::Fragment, compileEs(Stage::Fragment,
                                                     "#version 310 es\nprecision mediump float;\n"
                                                     "layout(location = 3) in highp vec4 shaderInput; out vec4 o;\n"
                                                     "void main() { o = shaderInput; }\n").desktop});
    in.transformFeedbackVaryings = {"target.a", "target.b"};
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK_EQ(r.transformFeedback.size(), size_t(2));
}

// Struct sampler array elements seen out of order (another sampler between
// them) still make one uniform of the array's size.
TEST(shader_struct_sampler_array_interleaved) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 300 es\nin vec4 p; void main() { gl_Position = p; }\n"});
    in.shaders.push_back({Stage::Fragment,
                          "#version 300 es\nprecision mediump float;\n"
                          "struct S { sampler2D m0; samplerCube m3[3]; samplerCube m1; };\n"
                          "uniform S u_var; out vec4 color;\n"
                          "void main() { color = texture(u_var.m3[0], vec3(0)) + texture(u_var.m1, vec3(0)) +\n"
                          "  texture(u_var.m3[2], vec3(0)) + texture(u_var.m0, vec2(0)); }\n"});
    LinkResult r = link(in);
    CHECK(r.ok);
    const UniformInfo* m3 = findUniform(r, "u_var.m3[0]");
    CHECK(m3 && m3->size == 3);
    CHECK(findUniform(r, "u_var.m3[2]") == nullptr);
}

// A struct member of an interface block with an explicit location takes it
// (dEQP-GLES31 program_input.location.interface_blocks.in.named_block.var_struct_explicit_location).
TEST(shader_block_struct_member_location) {
    LinkInput in;
    in.separable = true;
    const EsCompileResult f = compileEs(Stage::Fragment,
                                        "#version 320 es\nprecision highp float;\n"
                                        "struct S { highp vec4 target; highp vec2 more; };\n"
                                        "in TargetInterface { layout(location = 2) S target; layout(location = 5) highp vec4 after; } inst;\n"
                                        "layout(location = 0) out vec4 o;\n"
                                        "void main() { o = inst.target.target + inst.after + inst.target.more.xyxy; }\n");
    CHECK(f.ok);
    if (!f.ok) std::fprintf(stderr, "%s\n", f.log.c_str());
    in.shaders.push_back({Stage::Fragment, f.desktop});
    LinkResult r = link(in);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    for (const InterfaceVariableInfo& v : r.programInputs) {
        if (v.name == "TargetInterface.target.target") CHECK_EQ(v.location, 2);
        if (v.name == "TargetInterface.target.more") CHECK_EQ(v.location, 3);
        if (v.name == "TargetInterface.after") CHECK_EQ(v.location, 5);
    }
}

TEST(shader_line_continuation_before_420) {
    // Godot 3's GLES3 canvas shader (Cassette Beasts, issue #31): multi-line
    // macros in "#version 330", which desktop drivers accept.
    const char* fs =
        "#version 330\n"
        "uniform sampler2D shadow_texture;\n"
        "in vec2 uv;\n"
        "out vec4 color;\n"
        "#define SHADOW_TEST(m_ofs)                                     \\\n"
        "\t{                                                          \\\n"
        "\t\thighp float sd = texture(shadow_texture, vec2(m_ofs, uv.y)).r; \\\n"
        "\t\tattenuation += step(0.5, sd);                            \\\n"
        "\t}\n"
        "void main() {\n"
        "    float attenuation = 0.0;\n"
        "    SHADOW_TEST(uv.x);\n"
        "    SHADOW_TEST(uv.x + 0.25);\n"
        "    color = vec4(attenuation);\n"
        "}\n";
    CompileResult r = compile(Stage::Fragment, fs);
    CHECK(r.ok);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330\nin vec4 p; out vec2 uv; void main() { uv = p.xy; gl_Position = p; }\n"});
    in.shaders.push_back({Stage::Fragment, fs});
    LinkResult l = link(in);
    CHECK(l.ok);
    if (!l.ok) std::fprintf(stderr, "%s\n", l.log.c_str());
    // Lines after a continued one keep their numbers in the log.
    CompileResult bad = compile(Stage::Fragment,
                                "#version 330\nout vec4 c;\n#define A(x) \\\n  (x)\nvoid main() {\n  c = undefined_thing;\n}\n");
    CHECK(!bad.ok);
    CHECK(bad.log.find("0:6:") != std::string::npos);
    if (bad.log.find("0:6:") == std::string::npos) std::fprintf(stderr, "%s\n", bad.log.c_str());
    // Without a backslash at the end of the line nothing changes; CRLF continuations join too.
    CHECK_EQ(spliceLineContinuations("a\\b\nc"), std::string("a\\b\nc"));
    CHECK_EQ(spliceLineContinuations("a \\\r\nb\nc"), std::string("a b\n\nc"));
}

// Link results kept on disk read back as they were written: a round trip of
// programs with geometry, tessellation, transform feedback, blocks, images
// and subroutines gives the same bytes and the same translations.
TEST(shader_link_results_round_trip) {
    std::vector<LinkInput> inputs(4);
    inputs[0].shaders.push_back({Stage::Vertex, "#version 330 core\nlayout(location = 3) in vec3 pos; uniform mat4 mvp;\n"
                                               "out vec2 v; void main() { v = pos.xy; gl_Position = mvp * vec4(pos, 1.0); }\n"});
    inputs[0].shaders.push_back({Stage::Fragment, "#version 330 core\nin vec2 v; uniform sampler2D tex;\n"
                                                 "layout(std140) uniform B { vec4 tint; }; out vec4 color;\n"
                                                 "void main() { color = texture(tex, v) * tint; }\n"});
    inputs[1].shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos; out float w; void main() { w = 2.0; gl_Position = pos; }\n"});
    inputs[1].shaders.push_back({Stage::Geometry, "#version 330 core\nlayout(triangles) in; layout(triangle_strip, max_vertices = 3) out;\n"
                                                 "in float w[]; out vec4 fcol;\n"
                                                 "void main() { for (int i = 0; i < 3; ++i) { fcol = vec4(w[i]); gl_Position = gl_in[i].gl_Position;"
                                                 " EmitVertex(); } EndPrimitive(); }\n"});
    inputs[1].shaders.push_back({Stage::Fragment, "#version 330 core\nin vec4 fcol; out vec4 color; void main() { color = fcol; }\n"});
    inputs[1].transformFeedbackVaryings = {"fcol", "gl_Position"};
    inputs[2].shaders.push_back({Stage::Vertex, "#version 420\nout vec4 v; void main() { v = vec4(1); gl_Position = vec4(0); }\n"});
    inputs[2].shaders.push_back({Stage::TessControl, "#version 420\nlayout(vertices = 3) out; in vec4 v[]; out vec4 c[];\n"
                                                    "void main() { c[gl_InvocationID] = v[gl_InvocationID];\n"
                                                    "gl_TessLevelOuter[0] = gl_TessLevelOuter[1] = gl_TessLevelOuter[2] = 2.0;"
                                                    " gl_TessLevelInner[0] = 2.0; }\n"});
    inputs[2].shaders.push_back({Stage::TessEval, "#version 420\nlayout(triangles) in; in vec4 c[]; out vec4 e;\n"
                                                 "void main() { e = c[0] * gl_TessCoord.x; gl_Position = vec4(gl_TessCoord, 1.0); }\n"});
    inputs[2].shaders.push_back({Stage::Fragment, "#version 420\nin vec4 e; out vec4 o; void main() { o = e; }\n"});
    inputs[3].shaders.push_back({Stage::Vertex, "#version 430\nvoid main() { gl_Position = vec4(0); }\n"});
    inputs[3].shaders.push_back({Stage::Fragment, "#version 430\nlayout(r32ui) uniform uimage2D img;\n"
                                                 "layout(std430, binding = 1) buffer S { uint n[]; };\n"
                                                 "subroutine vec4 shade(); subroutine(shade) vec4 red() { return vec4(1, 0, 0, 1); }\n"
                                                 "subroutine uniform shade pick; out vec4 o;\n"
                                                 "void main() { imageAtomicAdd(img, ivec2(0), 1u); n[0] = 1u; o = pick(); }\n"});
    for (const LinkInput& in : inputs) {
        const LinkResult r = link(in);
        if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
        CHECK(r.ok);
        const std::vector<uint8_t> bytes = serializeLinkResult(r);
        LinkResult back;
        CHECK(deserializeLinkResult(bytes, back));
        CHECK(serializeLinkResult(back) == bytes);
        for (int s = 0; s < kStageCount; ++s) CHECK(back.stages[s].msl == r.stages[s].msl);
        CHECK(back.uniforms.size() == r.uniforms.size() && back.blocks.size() == r.blocks.size());
        CHECK(back.geometry.active == r.geometry.active && back.geometry.kernel.msl == r.geometry.kernel.msl);
        CHECK(back.tess.active == r.tess.active && (r.tess.evaluation == nullptr) == (back.tess.evaluation == nullptr));
        if (r.tess.evaluation && back.tess.evaluation)
            CHECK(serializeLinkResult(*back.tess.evaluation) == serializeLinkResult(*r.tess.evaluation));
        // Truncated data is refused, not misread.
        std::vector<uint8_t> cut(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(bytes.size() / 2));
        CHECK(!deserializeLinkResult(cut, back));
    }
}

// The cache tells builds apart by the core's image UUID (the linker's, kept by
// copies of a build), not by the file's path and modification time.
TEST(shader_cache_image_uuid) {
    // A header with another load command before the UUID.
    alignas(8) uint8_t image[sizeof(mach_header_64) + sizeof(symtab_command) + sizeof(uuid_command)] = {};
    auto* header = reinterpret_cast<mach_header_64*>(image);
    header->magic = MH_MAGIC_64;
    header->ncmds = 2;
    auto* other = reinterpret_cast<symtab_command*>(image + sizeof(mach_header_64));
    other->cmd = LC_SYMTAB;
    other->cmdsize = sizeof(symtab_command);
    auto* uuid = reinterpret_cast<uuid_command*>(image + sizeof(mach_header_64) + sizeof(symtab_command));
    uuid->cmd = LC_UUID;
    uuid->cmdsize = sizeof(uuid_command);
    for (int i = 0; i < 16; ++i) uuid->uuid[i] = static_cast<uint8_t>(0x10 * (i % 16) + i);
    CHECK(imageUuid(image) == "00112233445566778899aabbccddeeff");
    // No UUID command, a UUID command that is not there, and not a 64-bit Mach-O image.
    header->ncmds = 1;
    CHECK(imageUuid(image).empty());
    header->ncmds = 2;
    uuid->cmd = LC_SYMTAB;
    CHECK(imageUuid(image).empty());
    uuid->cmd = LC_UUID;
    header->magic = MH_MAGIC;
    CHECK(imageUuid(image).empty());
    CHECK(imageUuid(nullptr).empty());
    // The image this code is in has one (every linked image does), and it stays the same.
    const std::string own = coreImageUuid();
    CHECK(own.size() == 32);
    CHECK(own.find_first_not_of("0123456789abcdef") == std::string::npos);
    CHECK(own == coreImageUuid());
}

// Sampler arrays indexed by a variable below GLSL 4.00, which desktop drivers
// accept (Foundry Mari's viewport shaders, issue #88).
TEST(shader_variable_indexed_sampler_array_before_400) {
    for (const char* version : {"#version 330 core\n", "#version 150 compatibility\n"}) {
        LinkInput in;
        in.shaders.push_back({Stage::Vertex, std::string(version) + "in vec4 pos; out vec2 uv; flat out int layer;\n"
                                                                      "void main() { uv = pos.xy; layer = int(pos.z); gl_Position = pos; }\n"});
        in.shaders.push_back({Stage::Fragment, std::string(version) + "uniform sampler2D tiles[4]; in vec2 uv; flat in int layer;\n"
                                                                        "out vec4 color;\n"
                                                                        "void main() { color = texture(tiles[layer], uv); }\n"});
        LinkResult r = link(in);
        if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
        CHECK(r.ok);
    }
}

// GLSL names that are functions in MSL but not in GLSL (Mari's
// `vec3 dfdx = dFdx(F);`, issue #88) are renamed in the MSL.
TEST(shader_msl_function_names_as_variables) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos; out vec3 F;\n"
                                         "void main() { F = pos.xyz; gl_Position = pos; }\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nin vec3 F; out vec4 color;\n"
                                           "void main() {\n"
                                           "    vec3 dfdx = dFdx(F);\n"
                                           "    vec3 dfdy = dFdy(F);\n"
                                           "    float rsqrt = inversesqrt(dot(F, F));\n"
                                           "    color = vec4(normalize(cross(dfdx, dfdy)) * rsqrt, 1.0);\n"
                                           "}\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[static_cast<int>(Stage::Fragment)].msl;
    CHECK(msl.find(" dfdx = dfdx(") == std::string::npos);
    CHECK(msl.find(" dfdy = dfdy(") == std::string::npos);
    CHECK(msl.find(" rsqrt = rsqrt(") == std::string::npos);
    if (msl.find(" dfdx = dfdx(") != std::string::npos) std::fprintf(stderr, "%s\n", msl.c_str());
}

// Functions and structs named like Metal type traits (metal_type_traits:
// disjunction, conjunction, conditional, decay, ...) are renamed so MSL does
// not treat them as ambiguous with namespace metal.
TEST(shader_msl_type_trait_names) {
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec4 pos;\n"
                                         "bvec3 disjunction(bvec3 a, bvec3 b) { return bvec3(a.x || b.x, a.y || b.y, a.z || b.z); }\n"
                                         "struct decay { float k; };\n"
                                         "float conditional(bool c, decay d) { return c ? d.k : 0.0; }\n"
                                         "void main() {\n"
                                         "    bool ok = all(disjunction(lessThan(pos.xyz, vec3(0.0)), greaterThan(pos.xyz, vec3(0.5))));\n"
                                         "    gl_Position = vec4(pos.xy, conditional(ok, decay(1.0)), 1.0);\n"
                                         "}\n"});
    in.shaders.push_back({Stage::Fragment, "#version 330 core\nout vec4 color;\n"
                                           "void main() { color = vec4(1.0); }\n"});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[static_cast<int>(Stage::Vertex)].msl;
    CHECK(msl.find("disjunction0(") != std::string::npos);
    CHECK(msl.find("conditional0(") != std::string::npos);
    CHECK(msl.find("struct decay0") != std::string::npos);
}

// The border variant of a draw's slots, remembered by the slots: the same id
// as the definitions it stands for, per stage, every time; other slots,
// another id.
TEST(shader_border_variant_cache) {
    using wmgl::shader::BorderSlot;
    BorderSlot shadow;
    shadow.texture = 3;
    shadow.compare = 0x0203;  // GL_LEQUAL
    shadow.emulate = false;
    shadow.clampReference = true;
    BorderSlot clamp;
    clamp.texture = 1;
    clamp.axes = 3;
    clamp.magLinear = clamp.minLinear = true;
    clamp.border[0] = 0x3f800000;
    const std::vector<BorderSlot> a{shadow}, b{shadow, clamp};
    for (const bool fragment : {true, false}) {
        for (const auto* slots : {&a, &b}) {
            const uint16_t direct = wmgl::shader::borderVariantId(wmgl::shader::borderDefinitions(*slots, fragment));
            CHECK(direct != 0);
            CHECK_EQ(wmgl::shader::borderVariantIdFor(*slots, fragment), direct);
            CHECK_EQ(wmgl::shader::borderVariantIdFor(*slots, fragment), direct);  // remembered
        }
    }
    CHECK(wmgl::shader::borderVariantIdFor(a, true) != wmgl::shader::borderVariantIdFor(b, true));
}

// Faults desktop drivers let through (core/shader/tolerance.h).
#include "core/shader/tolerance.h"

TEST(shader_tolerates_errors_in_uncalled_functions) {
    using namespace wmgl::shader;
    // Arc: a function nothing calls reads a uniform that is not declared.
    const std::string source = R"(#version 430 core
layout(local_size_x = 1) in;
const float levels[5] = float[](0.1, 0.4, 0.7, 0.9, 1.0);
float unused() {
    return levels[abs(moonPhase - 4)];
}
float alsoUnused() { return unused() * 2.0; }
float used(float x) { return x * 2.0; }
layout(std430, binding = 0) buffer B { float value; };
void main() { value = used(1.0); }
)";
    CHECK(!compile(Stage::Compute, source).ok);
    std::string repaired;
    const CompileResult result = compileTolerant(Stage::Compute, source, repaired);
    if (!result.ok) std::fprintf(stderr, "%s\n", result.log.c_str());
    CHECK(result.ok);
    CHECK(result.log.find("never called") != std::string::npos);
    CHECK(repaired.find("moonPhase") == std::string::npos && repaired.find("used(float x)") != std::string::npos);
    // The lines stay where they were.
    CHECK_EQ(std::count(repaired.begin(), repaired.end(), '\n'), std::count(source.begin(), source.end(), '\n'));
    // The same fault in a function main() reaches is an error still.
    std::string reached = source;
    reached.replace(reached.find("value = used(1.0)"), 17, "value = alsoUnused()");
    CHECK(!compileTolerant(Stage::Compute, reached, repaired).ok);
    CHECK(repaired.empty());
}

TEST(shader_tolerates_int_to_float_without_version) {
    using namespace wmgl::shader;
    // A cocos2d-x game's fragment shader: no #version, a float times an int.
    const std::string source = R"(varying vec2 v_texCoord;
uniform sampler2D maskTexture;
uniform float Intensity;
void main()
{
    vec4 maskTexColor = texture2D(maskTexture, v_texCoord);
    gl_FragColor = vec4((1.0 - maskTexColor.a * 10) * Intensity);
}
)";
    CHECK(!compile(Stage::Fragment, source).ok);
    std::string repaired;
    const CompileResult result = compileTolerant(Stage::Fragment, source, repaired);
    if (!result.ok) std::fprintf(stderr, "%s\n", result.log.c_str());
    CHECK(result.ok);
    CHECK(result.log.find("compiled as GLSL 1.20") != std::string::npos);
    CHECK(repaired.rfind("#version 120\n", 0) == 0);
    // A shader that declares #version 110 asked for the specification's rules.
    std::string declared = "#version 110\n" + source;
    CHECK(!compileTolerant(Stage::Fragment, declared, repaired).ok);
}

TEST(shader_tolerates_uniform_redeclared_from_block) {
    using namespace wmgl::shader;
    // RenderPearl through Iris 1.11.7: the block's member, declared again.
    const std::string source = R"(#version 460 core
layout(std140) uniform u_Globals {
    mat4 u_ProjectionMatrix;
    mat4 u_ModelViewMatrix;
};
in vec3 position;
uniform mat4 u_ModelViewMatrix, projectionMatrix, textureMatrix;
void main() { gl_Position = projectionMatrix * textureMatrix * u_ModelViewMatrix * vec4(position, 1.0); }
)";
    CHECK(!compile(Stage::Vertex, source).ok);
    std::string repaired;
    const CompileResult result = compileTolerant(Stage::Vertex, source, repaired);
    if (!result.ok) std::fprintf(stderr, "%s\n", result.log.c_str());
    CHECK(result.ok);
    CHECK(repaired.find("uniform mat4 projectionMatrix, textureMatrix;") != std::string::npos);
    // Another type than the block's member has is an error still.
    std::string other = source;
    other.replace(other.find("uniform mat4 u_ModelViewMatrix, projectionMatrix"), 48, "uniform mat3 u_ModelViewMatrix; uniform mat4 projectionMatrix");
    CHECK(!compileTolerant(Stage::Vertex, other, repaired).ok);
}

TEST(shader_tolerates_output_initializers) {
    using namespace wmgl::shader;
    // The Witcher 2's macOS port (its Direct3D layer declares outputs so).
    const std::string source = R"(#version 150
in vec4 p;
uniform vec4 scale;
vec4 twice(vec4 x) { vec4 y = x; return y + x; }
out vec4 eON_Varyings[3] = vec4[3](vec4(0.0), /* a comment, */ vec4(1.0),
    vec4(0.5));
smooth out float fog = 0.0, depth = twice(scale).x, plain;
#ifdef NOT_DEFINED
out vec4 absent = vec4(0.0);
#else
out vec4 present = vec4(2.0);
#endif
vec4 global = vec4(3.0);
void main() { gl_Position = p * global; plain = 1.0; }
)";
    CHECK(!compile(Stage::Vertex, source).ok);
    std::string repaired;
    const CompileResult result = compileTolerant(Stage::Vertex, source, repaired);
    if (!result.ok) std::fprintf(stderr, "%s\n", result.log.c_str());
    CHECK(result.ok);
    CHECK(result.log.find("initializer on a shader output") != std::string::npos);
    const size_t body = repaired.find("void main() {");
    CHECK(body != std::string::npos);
    const std::string main = repaired.substr(body);
    CHECK(main.find("eON_Varyings = vec4[3](vec4(0.0),") != std::string::npos);
    CHECK(main.find(" fog = 0.0; depth = twice(scale).x;") != std::string::npos);
    CHECK(main.find("present = vec4(2.0);") != std::string::npos);
    CHECK(main.find("absent") == std::string::npos);
    CHECK(repaired.find("vec4 global = vec4(3.0);") != std::string::npos);
    CHECK_EQ(std::count(repaired.begin(), repaired.end(), '\n'), std::count(source.begin(), source.end(), '\n'));
    // GLSL 1.20's varyings.
    const std::string varying = "#version 120\nvarying vec4 v = vec4(1.0);\nvoid main() { gl_Position = gl_Vertex; }\n";
    CHECK(compileTolerant(Stage::Vertex, varying, repaired).ok);
    CHECK(repaired.find("main() { v = vec4(1.0);") != std::string::npos);
    // #line moves the lines errors name.
    const std::string moved = "#version 150\n#line 100\nin vec4 p;\nout float f = 1.0;\nvoid main() { gl_Position = p; }\n";
    CHECK(compileTolerant(Stage::Vertex, moved, repaired).ok);
    // An input has no value to be given, and a wrong value is an error still.
    CHECK(!compileTolerant(Stage::Vertex, "#version 150\nin vec4 p = vec4(0.0);\nvoid main() { gl_Position = p; }\n", repaired).ok);
    CHECK(!compileTolerant(Stage::Vertex, "#version 150\nout vec4 v = vec2(0.0);\nvoid main() { gl_Position = v; }\n", repaired).ok);
    CHECK(repaired.empty());
}

TEST(shader_tolerates_variable_texel_offsets) {
    using namespace wmgl::shader;
    // Arc's final pass: the offset is a function's parameter.
    const std::string source = R"(#version 330 core
uniform sampler2D tex;
in vec2 uv;
out vec4 o;
float lumaOffset(const in vec2 p, const in ivec2 offset) {
    float l = textureLodOffset(tex, p, 0.0, offset).r;
    return l + textureOffset(tex, p, offset).g + texelFetchOffset(tex, ivec2(p), 0, offset).b;
}
void main() { o = vec4(lumaOffset(uv, ivec2(1, 0))); }
)";
    CHECK(!compile(Stage::Fragment, source).ok);
    std::string repaired;
    const CompileResult result = compileTolerant(Stage::Fragment, source, repaired);
    if (!result.ok) std::fprintf(stderr, "%s\n", result.log.c_str());
    CHECK(result.ok);
    CHECK(repaired.find("textureOffset(") == std::string::npos && repaired.find("LodOffset(") == std::string::npos &&
          repaired.find("FetchOffset(") == std::string::npos);
    CHECK(repaired.find("textureLod(tex, ( p) + vec2( offset) / vec2(textureSize(tex, int( 0.0))),  0.0)") != std::string::npos);
}

TEST(shader_tolerates_extraneous_semicolons) {
    using namespace wmgl::shader;
    // Issue #188: stray global-scope semicolons before GLSL 4.60 (standalone,
    // after a function body, or "};;" after a block/struct).
    const std::string source = R"(#version 430
;
struct S { float x; };;
layout(std140) uniform U { vec4 v; };;
float helper() { for (int i = 0; i < 1; ++i) ; return v.x; };
void main() { gl_Position = vec4(helper()); };
)";
    CHECK(!compile(Stage::Vertex, source).ok);
    std::string repaired;
    const CompileResult result = compileTolerant(Stage::Vertex, source, repaired);
    if (!result.ok) std::fprintf(stderr, "%s\n", result.log.c_str());
    CHECK(result.ok);
    CHECK(result.log.find("extraneous semicolon") != std::string::npos);
    CHECK(repaired.find("struct S { float x; }; ") != std::string::npos);
    CHECK(repaired.find("uniform U { vec4 v; }; ") != std::string::npos);
    CHECK_EQ(std::count(repaired.begin(), repaired.end(), '\n'), std::count(source.begin(), source.end(), '\n'));

    // Macro whose body ends in ';' invoked with another ';' inside #if (issue #188).
    const std::string macroSource = R"(#version 430
#define BLOCK(name, type, value) layout(std140) uniform name { type value[1]; };
#if 1
BLOCK(A, vec4, a);
#endif
void main() { gl_Position = a[0]; }
)";
    CHECK(!compile(Stage::Vertex, macroSource).ok);
    std::string macroRepaired;
    const CompileResult macroResult = compileTolerant(Stage::Vertex, macroSource, macroRepaired);
    if (!macroResult.ok) std::fprintf(stderr, "%s\n", macroResult.log.c_str());
    CHECK(macroResult.ok);
    CHECK(macroResult.log.find("extraneous semicolon") != std::string::npos);
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, macroRepaired});
    in.shaders.push_back({Stage::Fragment, "#version 430\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n"});
    const LinkResult linked = link(in);
    if (!linked.ok) std::fprintf(stderr, "%s\n", linked.log.c_str());
    CHECK(linked.ok);

    // Earlier versions, profiles, fragment stage, and macro-defined function bodies.
    CHECK(compileTolerant(Stage::Vertex, "#version 150\n;\nvoid main() { gl_Position = vec4(0.0); }\n", repaired).ok);
    CHECK(compileTolerant(Stage::Vertex, "#version 330 core\n;\nvoid main() { gl_Position = vec4(0.0); }\n", repaired).ok);
    CHECK(compileTolerant(Stage::Vertex, "#version 430 compatibility\n;\nvoid main() { gl_Position = vec4(0.0); }\n", repaired).ok);
    CHECK(compileTolerant(Stage::Fragment, "#version 450\n;\nout vec4 o;\nvoid main() { o = vec4(1.0); };\n", repaired).ok);
    const std::string macroFn = "#version 430\n#define MAKE_MAIN() void main() { gl_Position = vec4(0.0); }\nMAKE_MAIN();\n";
    CHECK(compileTolerant(Stage::Vertex, macroFn, repaired).ok);

    // A block whose keyword or name is a macro's keeps the semicolon it needs,
    // as does a declaration that ends in one of several #if groups.
    CHECK(compileTolerant(Stage::Vertex, R"(#version 430
;
#define UBO(name) uniform name
#define NAME(name) name
layout(std140) UBO(A) { vec4 a; };
layout(std140) uniform NAME(B) { vec4 b; };
uniform vec4 c
#if 0
;
#else
;
#endif
void main() { gl_Position = a + b + c; };
)", repaired).ok);

    // #line with a string number, as engines number their files.
    const CompileResult numbered =
        compileTolerant(Stage::Vertex, "#version 430\n#line 100 3\n;\nvoid main() { gl_Position = vec4(0.0); }\n", repaired);
    CHECK(numbered.ok);
    CHECK(numbered.log.find("WARNING: 3:100: 'extraneous semicolon'") != std::string::npos);

    // GLSL 4.60 allows empty global declarations without needing tolerance.
    const CompileResult glsl460 = compileTolerant(Stage::Vertex, "#version 460\n;\nvoid main() { gl_Position = vec4(0.0); }\n", repaired);
    CHECK(glsl460.ok);
    CHECK(repaired.empty());

    // Another real error alongside an extraneous semicolon is still rejected.
    CHECK(!compileTolerant(Stage::Vertex, "#version 430\n;\nvoid main() { gl_Position = missingVar; }\n", repaired).ok);
    CHECK(repaired.empty());

    // OpenGL ES remains strict.
    CHECK(!compileEs(Stage::Vertex, "#version 300 es\n;\nvoid main() { gl_Position = vec4(0.0); }\n").ok);
}

TEST(shader_arb_derivative_control_before_400) {
    using namespace wmgl::shader;
    // Distant Horizons SSAO: #version 330 core with GL_ARB_derivative_control.
    const std::string withExtension = R"(#version 330 core
#extension GL_ARB_derivative_control : enable
in vec3 viewPos;
out vec4 fragColor;
void main() {
#ifdef GL_ARB_derivative_control
    vec3 n = cross(dFdxFine(viewPos), dFdyFine(viewPos));
    float w = fwidthFine(viewPos.x) + fwidthCoarse(viewPos.y);
    vec3 c = dFdxCoarse(viewPos) + dFdyCoarse(viewPos);
    fragColor = vec4(normalize(n) + c, w);
#else
    fragColor = vec4(0.0);
#endif
}
)";
    const CompileResult ok = compile(Stage::Fragment, withExtension);
    if (!ok.ok) std::fprintf(stderr, "%s\n", ok.log.c_str());
    CHECK(ok.ok);

    LinkInput in;
    in.shaders.push_back({Stage::Vertex, "#version 330 core\nin vec3 pos; out vec3 viewPos;\n"
                                         "void main() { viewPos = pos; gl_Position = vec4(pos, 1.0); }\n"});
    in.shaders.push_back({Stage::Fragment, withExtension});
    const LinkResult linked = link(in);
    if (!linked.ok) std::fprintf(stderr, "%s\n", linked.log.c_str());
    CHECK(linked.ok);

    // Without the extension directive, dFdxFine must still be rejected below 4.50.
    const std::string withoutExtension = R"(#version 330 core
in vec3 viewPos;
out vec4 fragColor;
void main() {
    fragColor = vec4(dFdxFine(viewPos), 1.0);
}
)";
    CHECK(!compile(Stage::Fragment, withoutExtension).ok);
}

TEST(shader_link_undefines_vulkan_macro) {
    const std::string vs = R"(#version 330 core
in vec3 pos;
#ifdef VULKAN
layout(push_constant) uniform PC {
    vec3 u_RegionOffset;
    int u_CurrentTime;
    uint u_RegionID;
};
#else
uniform vec3 u_RegionOffset;
uniform int u_CurrentTime;
uniform uint u_RegionID;
#endif
void main() {
    gl_Position = vec4(pos + u_RegionOffset + float(u_CurrentTime) + float(u_RegionID), 1.0);
}
)";
    CHECK(compile(Stage::Vertex, vs).ok);
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, vs});
    in.shaders.push_back({Stage::Fragment, kFs});
    LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const UniformInfo* regionOffset = findUniform(r, "u_RegionOffset");
    const UniformInfo* currentTime = findUniform(r, "u_CurrentTime");
    const UniformInfo* regionId = findUniform(r, "u_RegionID");
    CHECK(regionOffset && regionOffset->blockIndex < 0 && regionOffset->location >= 0);
    CHECK(currentTime && currentTime->blockIndex < 0 && currentTime->location >= 0);
    CHECK(regionId && regionId->blockIndex < 0 && regionId->location >= 0);
    CHECK(r.stages[0].msl.find("struct PC") == std::string::npos);
}

TEST(shader_helper_invocation_discard_in_helper_function) {
    // Fragment shader using gl_HelperInvocation in main() and calling a helper
    // function whose discard sits in a branch block with no other ops (OpKill).
    // SPIRV-Cross must still pass gl_HelperInvocation into the helper function.
    const std::string vs = R"(#version 460 core
in vec2 pos;
out vec2 uv;
void main() {
    uv = pos * 0.5 + 0.5;
    gl_Position = vec4(pos, 0.0, 1.0);
}
)";
    const std::string fs = R"(#version 460 core
in vec2 uv;
out vec4 fragColor;
vec4 shade(float alpha) {
    if (alpha < 0.5) {
        discard;
    }
    return vec4(uv, alpha, 1.0);
}
void main() {
    vec2 d = dFdx(uv);
    if (gl_HelperInvocation) return;
    if (d.x > 10.0) discard;
    fragColor = shade(uv.x);
}
)";
    LinkInput in;
    in.shaders.push_back({Stage::Vertex, vs});
    in.shaders.push_back({Stage::Fragment, fs});
    const LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[4].msl;
    const size_t fn = msl.find("shade(");
    if (fn == std::string::npos) std::fprintf(stderr, "%s\n", msl.c_str());
    CHECK(fn != std::string::npos);
    if (fn != std::string::npos) {
        const size_t sigEnd = msl.find(')', fn);
        CHECK(sigEnd != std::string::npos);
        if (sigEnd != std::string::npos) {
            const std::string sig = msl.substr(fn, sigEnd - fn);
            if (sig.find("gl_HelperInvocation") == std::string::npos) std::fprintf(stderr, "%s\n", msl.c_str());
            CHECK(sig.find("gl_HelperInvocation") != std::string::npos);
        }
    }
    CHECK(msl.find("gl_HelperInvocation = true, discard_fragment()") != std::string::npos);
}

// GL_ARB_shading_language_include's paths: validity and "."/".." resolution.
TEST(shader_include_paths) {
    using namespace wmgl::shader;
    CHECK(validAbsoluteIncludePath("/a/b.glsl"));
    CHECK(validAbsoluteIncludePath("/foo/.bar"));
    CHECK(!validAbsoluteIncludePath("a/b"));
    CHECK(!validAbsoluteIncludePath("/a//b"));
    CHECK(!validAbsoluteIncludePath("/a/"));
    CHECK(!validAbsoluteIncludePath("/"));
    CHECK(!validAbsoluteIncludePath(""));
    CHECK(!validAbsoluteIncludePath("/a\"b"));
    CHECK(!validAbsoluteIncludePath("/a<b"));
    CHECK(!validAbsoluteIncludePath("/a\tb"));
    CHECK(validAbsoluteIncludePath("/a b"));
    CHECK_EQ(canonicalIncludePath("/a/./b/../c"), std::string("/a/c"));
    CHECK_EQ(canonicalIncludePath("/../../a"), std::string("/a"));
    CHECK_EQ(canonicalIncludePath("../c", "/a/b"), std::string("/a/c"));
    CHECK_EQ(canonicalIncludePath("c", "/"), std::string("/c"));
    CHECK_EQ(canonicalIncludePath("a//b"), std::string());
}

// #include expansion: directives in comments stay, cycles end, and what
// cannot be resolved is left for the compiler.
TEST(shader_include_expansion) {
    using namespace wmgl::shader;
    const std::map<std::string, std::string> strings = {
        {"/x/a.h", "A\n#include \"b.h\"\n"}, {"/x/b.h", "B\n#include \"a.h\"\n"}, {"/y/c.h", "C"}};
    const auto lookup = [&](const std::string& path) -> std::optional<std::string> {
        auto it = strings.find(path);
        return it == strings.end() ? std::nullopt : std::optional<std::string>(it->second);
    };
    bool expanded = false;
    const std::string source = "#version 430\n/* #include \"/y/c.h\"\n*/\n// #include \"/y/c.h\"\n#include </x/a.h>\n  #  include \"c.h\"\n#include \"missing.h\"\nend\n";
    const std::string out = expandIncludes(source, {"/y"}, lookup, &expanded);
    CHECK(expanded);
    CHECK(out.find("/* #include \"/y/c.h\"") != std::string::npos);
    CHECK(out.find("// #include \"/y/c.h\"") != std::string::npos);
    CHECK(out.find("A\n") != std::string::npos);
    CHECK(out.find("B\n") != std::string::npos);
    CHECK(out.find("\nC\n") != std::string::npos);
    CHECK(out.find("#include \"missing.h\"") != std::string::npos);
    CHECK(out.find("#include </x/a.h>") == std::string::npos);
    CHECK(out.find("#line 6\n") != std::string::npos);  // after the include on line 5
    // "a.h" inside b.h (inside a.h) is a cycle: once only.
    CHECK_EQ(std::count(out.begin(), out.end(), 'A'), 1);
    const std::string none = "#version 430\nvoid main() {}\n";
    CHECK_EQ(expandIncludes(none, {}, lookup, &expanded), none);
    CHECK(!expanded);
}

// GL_EXT_mesh_shader: task, mesh and fragment stages compile with the GL
// rules (no SPIR-V target), link into an object function, a mesh function
// with the driver's clip-control and point-size handling, and a fragment
// function; the payload's size and the mesh layout are recorded.
TEST(mesh_shader_link) {
    const char* task = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 4) in;
struct Payload { uint base; vec3 offset; };
taskPayloadSharedEXT Payload payload;
uniform uint count;
void main() { payload.base = gl_WorkGroupID.x * 4u; payload.offset = vec3(1.0); EmitMeshTasksEXT(count, 1, 1); }
)";
    const char* mesh = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 3) in;
layout(triangles, max_vertices = 3, max_primitives = 1) out;
struct Payload { uint base; vec3 offset; };
taskPayloadSharedEXT Payload payload;
layout(location = 0) out vec4 color[];
layout(location = 1) perprimitiveEXT flat out uint prim[];
uniform vec4 tint;
layout(std430, binding = 0) buffer B { vec4 pos[]; };
void main() {
    SetMeshOutputsEXT(3, 1);
    gl_MeshVerticesEXT[gl_LocalInvocationIndex].gl_Position = pos[gl_LocalInvocationIndex];
    color[gl_LocalInvocationIndex] = tint;
    if (gl_LocalInvocationIndex == 0u) { gl_PrimitiveTriangleIndicesEXT[0] = uvec3(0, 1, 2); prim[0] = payload.base; }
}
)";
    const char* fragment = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(location = 0) in vec4 color;
layout(location = 1) perprimitiveEXT flat in uint prim;
out vec4 o;
void main() { o = color + vec4(float(prim)); }
)";
    for (const auto& [stage, source] : {std::pair{Stage::Task, task}, {Stage::Mesh, mesh}, {Stage::Fragment, fragment}}) {
        const CompileResult c = compile(stage, source);
        if (!c.ok) std::fprintf(stderr, "%s\n", c.log.c_str());
        CHECK(c.ok);
    }
    LinkInput in;
    in.shaders.push_back({Stage::Task, task});
    in.shaders.push_back({Stage::Mesh, mesh});
    in.shaders.push_back({Stage::Fragment, fragment});
    const LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& object = r.stages[static_cast<int>(Stage::Task)].msl;
    const std::string& meshMsl = r.stages[static_cast<int>(Stage::Mesh)].msl;
    CHECK(object.find("[[object]]") != std::string::npos);
    CHECK(object.find("set_threadgroups_per_grid") != std::string::npos);
    CHECK(meshMsl.find("[[mesh]]") != std::string::npos);
    // Driver uniforms: the Y flip and the depth remap follow glClipControl.
    CHECK(meshMsl.find("wmgl_DriverUniforms& wmgl_driver [[buffer(1)]]") != std::string::npos);
    CHECK(meshMsl.find("if ((wmgl_driver.clipFlags & 2u) == 0u) spvV.gl_Position.y = -(spvV.gl_Position.y);") != std::string::npos);
    CHECK(meshMsl.find("spvV.gl_Position.z = (spvV.gl_Position.z + spvV.gl_Position.w) * 0.5;") != std::string::npos);
    CHECK(r.stages[static_cast<int>(Stage::Fragment)].msl.find("[[stage_in]]") != std::string::npos);
    // The layout: a uint and a vec3 (16-byte aligned in MSL) make 32 bytes.
    CHECK_EQ(r.mesh.maxVertices, 3);
    CHECK_EQ(r.mesh.maxPrimitives, 1);
    CHECK_EQ(r.mesh.outputType, static_cast<GLenum>(GL_TRIANGLES));
    CHECK_EQ(r.mesh.meshLocalSize[0], 3u);
    CHECK_EQ(r.mesh.taskLocalSize[0], 4u);
    CHECK_EQ(r.mesh.payloadSize, 32u);
    // The statistics variants count invocations and emitted primitives.
    const std::string counting = meshStageCounting(meshMsl, kMeshCountInvocations | kMeshCountPrimitives);
    CHECK(counting.find("wmgl_invocations [[buffer(16)]]") != std::string::npos);
    CHECK(counting.find("wmgl_primitives [[buffer(17)]]") != std::string::npos);
    CHECK(counting.find("atomic_fetch_add_explicit(wmgl_primitives, spvMeshSizes.y") != std::string::npos);
    CHECK(meshStageCounting(object, kMeshCountInvocations).find("wmgl_invocations") != std::string::npos);

    // Task and mesh stages replace the vertex processing stages; a task stage needs a mesh stage.
    LinkInput mixed;
    mixed.shaders.push_back({Stage::Vertex, "#version 450\nvoid main() { gl_Position = vec4(0.0); }\n"});
    mixed.shaders.push_back({Stage::Mesh, mesh});
    mixed.shaders.push_back({Stage::Fragment, fragment});
    CHECK(!link(mixed).ok);
    LinkInput alone;
    alone.shaders.push_back({Stage::Task, task});
    alone.shaders.push_back({Stage::Fragment, fragment});
    CHECK(!link(alone).ok);
    alone.separable = true;  // (a separable program may hold the task stage alone)
    alone.shaders.pop_back();
    const LinkResult separate = link(alone);
    if (!separate.ok) std::fprintf(stderr, "%s\n", separate.log.c_str());
    CHECK(separate.ok);
}

// A point mesh writes [[point_size]]: the shader's with PROGRAM_POINT_SIZE, else glPointSize's.
TEST(mesh_shader_point_size) {
    LinkInput in;
    in.shaders.push_back({Stage::Mesh, R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 1) in;
layout(points, max_vertices = 1, max_primitives = 1) out;
void main() {
    SetMeshOutputsEXT(1, 1);
    gl_MeshVerticesEXT[0].gl_Position = vec4(0.0, 0.0, 0.0, 1.0);
    gl_PrimitivePointIndicesEXT[0] = 0u;
}
)"});
    in.shaders.push_back({Stage::Fragment, "#version 450\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n"});
    const LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[static_cast<int>(Stage::Mesh)].msl;
    CHECK(msl.find("[[point_size]]") != std::string::npos);
    CHECK(msl.find("spvV.gl_PointSize = wmgl_driver.pointSize;") != std::string::npos);
    CHECK_EQ(r.mesh.outputType, static_cast<GLenum>(GL_POINTS));
}

// Mesh draws without a task stage launched by the driver's object function
// (meshLaunched): the work group built-ins come from its payload.
TEST(mesh_shader_launched) {
    const char* mesh = R"(#version 450
#extension GL_EXT_mesh_shader : require
layout(local_size_x = 2, local_size_y = 2) in;
layout(triangles, max_vertices = 4, max_primitives = 2) out;
layout(location = 0) out vec4 color[];
void main() {
    SetMeshOutputsEXT(4, 2);
    uvec3 g = gl_WorkGroupID + gl_NumWorkGroups + gl_GlobalInvocationID;
    gl_MeshVerticesEXT[gl_LocalInvocationIndex].gl_Position = vec4(vec3(g), 1.0);
    color[gl_LocalInvocationIndex] = vec4(1.0);
    if (gl_LocalInvocationIndex < 2u) gl_PrimitiveTriangleIndicesEXT[gl_LocalInvocationIndex] = uvec3(0, 1, 2);
}
)";
    const char* fragment = "#version 450\nlayout(location = 0) in vec4 color;\nout vec4 o;\nvoid main() { o = color; }\n";
    LinkInput in;
    in.shaders.push_back({Stage::Mesh, mesh});
    in.shaders.push_back({Stage::Fragment, fragment});
    const LinkResult r = link(in);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[static_cast<int>(Stage::Mesh)].msl;
    CHECK(meshLaunchable(msl));
    const std::string launched = meshLaunched(msl, r.mesh.meshLocalSize);
    CHECK(launched.find("const object_data wmgl_MeshLaunch& wmgl_launch [[payload]]") != std::string::npos);
    CHECK(launched.find("uint3 wmgl_meshGroup [[threadgroup_position_in_grid]]") != std::string::npos);
    CHECK(launched.find("uint3 gl_WorkGroupID = wmgl_launch.base + uint3(wmgl_meshGroup.x, 0u, 0u);") != std::string::npos);
    CHECK(launched.find("uint3 gl_NumWorkGroups = wmgl_launch.groups;") != std::string::npos);
    CHECK(launched.find("uint3 gl_GlobalInvocationID = wmgl_meshThread + wmgl_launch.base * uint3(2u, 2u, 1u);") !=
          std::string::npos);
    CHECK(launched.find("struct wmgl_MeshLaunch") < launched.find("[[mesh]] void main0("));
    // The object function's payload is the same struct.
    CHECK(meshLauncherMsl().find("[[object]] void wmgl_mesh_launch(") != std::string::npos);
    CHECK(meshLauncherMsl().find("struct wmgl_MeshLaunch\n{\n    uint3 base;\n    uint3 groups;\n};") != std::string::npos);
    // A mesh stage with a task payload of its own is not launched that way.
    const std::string withPayload = "[[mesh]] void main0(const object_data P& payload [[payload]], spvMesh_t spvMesh)\n{\n}\n";
    CHECK(!meshLaunchable(withPayload));
    CHECK(meshLaunched(withPayload, r.mesh.meshLocalSize).empty());
}

// What Metal's mesh functions cannot hold fails to link: threadgroup memory
// past 32768 bytes and more than 124 vertex and primitive components.
TEST(mesh_shader_limits) {
    auto meshSource = [](int outputs, int vertices, int primitiveOutputs) {
        std::string s = "#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(local_size_x = 32) in;\n"
                        "layout(triangles, max_vertices = " + std::to_string(vertices) + ", max_primitives = " +
                        std::to_string(vertices) + ") out;\nlayout(location = 0) out vec4 a[][" + std::to_string(outputs) + "];\n";
        if (primitiveOutputs)
            s += "layout(location = " + std::to_string(outputs) + ") perprimitiveEXT out vec4 q[][" +
                 std::to_string(primitiveOutputs) + "];\n";
        s += "void main() {\n    SetMeshOutputsEXT(3u, 1u);\n    uint i = gl_LocalInvocationIndex;\n"
             "    if (i < 3u) { gl_MeshVerticesEXT[i].gl_Position = vec4(1.0); for (int k = 0; k < " + std::to_string(outputs) +
             "; ++k) a[i][k] = vec4(float(k)); }\n    if (i == 0u) gl_PrimitiveTriangleIndicesEXT[0] = uvec3(0u, 1u, 2u);\n";
        if (primitiveOutputs)
            s += "    if (i == 0u) for (int k = 0; k < " + std::to_string(primitiveOutputs) + "; ++k) q[0][k] = vec4(1.0);\n";
        return s + "}\n";
    };
    auto linkMesh = [&](int outputs, int vertices, int primitiveOutputs) {
        LinkInput in;
        in.shaders.push_back({Stage::Mesh, meshSource(outputs, vertices, primitiveOutputs)});
        in.shaders.push_back({Stage::Fragment, "#version 450\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n"});
        return link(in);
    };
    // 16 * 256 * (5 + 1) + 16 * 256 + 8 = 28680 bytes; with 6 outputs, 32776.
    CHECK(linkMesh(5, 256, 0).ok);
    const LinkResult tooLarge = linkMesh(6, 256, 0);
    CHECK(!tooLarge.ok);
    CHECK(tooLarge.log.find("take 32776 bytes of Metal threadgroup memory") != std::string::npos);
    // 4 + 4 * 30 components; one more vec4 per primitive makes 128.
    CHECK(linkMesh(30, 3, 0).ok);
    CHECK(linkMesh(29, 3, 1).ok);
    const LinkResult tooWide = linkMesh(30, 3, 1);
    CHECK(!tooWide.ok);
    CHECK(tooWide.log.find("take 128 components with gl_Position") != std::string::npos);
    // The per-vertex arrays keep their vertex dimension (flattenArraysOfArrays).
    const LinkResult arrays = linkMesh(4, 3, 0);
    CHECK(arrays.ok);
    const std::string& msl = arrays.stages[static_cast<int>(Stage::Mesh)].msl;
    CHECK(msl.find("threadgroup float4 a[3][4];") != std::string::npos);
    CHECK(msl.find("spvV.a_3 = a[spvVI][3];") != std::string::npos);
}

// The task payload's size is its MSL layout's: booleans are shorts, vec3s
// and their matrices' columns 16 bytes.
TEST(mesh_shader_payload_size) {
    auto payloadSize = [](const std::string& declarations, const std::string& writes) {
        const std::string task = "#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(local_size_x = 1) in;\n" +
                                 declarations + "taskPayloadSharedEXT Payload payload;\nvoid main() {\n" + writes +
                                 "    EmitMeshTasksEXT(1, 1, 1);\n}\n";
        const std::string mesh = "#version 450\n#extension GL_EXT_mesh_shader : require\nlayout(local_size_x = 1) in;\n"
                                 "layout(points, max_vertices = 1, max_primitives = 1) out;\n" + declarations +
                                 "taskPayloadSharedEXT Payload payload;\nvoid main() { SetMeshOutputsEXT(0u, 0u); }\n";
        LinkInput in;
        in.shaders.push_back({Stage::Task, task});
        in.shaders.push_back({Stage::Mesh, mesh});
        in.shaders.push_back({Stage::Fragment, "#version 450\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n"});
        const LinkResult r = link(in);
        if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
        CHECK(r.ok);
        CHECK_EQ(r.mesh.payloadSize, taskPayloadMslBytes(r.stages[static_cast<int>(Stage::Task)].msl));
        return r.mesh.payloadSize;
    };
    // short, float3 at 16, float3x3 at 32, Inner[2] (48 each) at 80, uint2 at
    // 176, ulong (a double) at 184, float at 192: 196, 208 with the alignment.
    CHECK_EQ(payloadSize("struct Inner { bool flag; vec3 v; float f[3]; };\n"
                         "struct Payload { bool b; vec3 a; mat3 m; Inner inner[2]; uvec2 u; double pad; float last; };\n",
                         "    payload.b = true;\n    payload.inner[1].f[2] = 1.0;\n    payload.last = 1.0;\n"),
             208u);
    // 64 booleans: 128 bytes.
    CHECK_EQ(payloadSize("struct Payload { bool flags[64]; };\n", "    payload.flags[63] = true;\n"), 128u);
}

// 64-bit atomics in two stages of a program all take the lock table: an add
// whose result is unused (two 32-bit atomics alone) is not atomic with the
// other stage's locked exchange. Alone in its program it keeps its fast path.
TEST(int64_atomics_program_wide_locks) {
    const std::string block = "#extension GL_ARB_gpu_shader_int64 : require\n#extension GL_NV_shader_atomic_int64 : require\n"
                              "layout(std430, binding = 0) buffer B { uint64_t count; uint64_t last; };\n";
    const std::string vs = "#version 460 core\n" + block +
                           "layout(location = 0) in vec2 p;\nvoid main() { atomicAdd(count, 1ul); gl_Position = vec4(p, 0.0, 1.0); }\n";
    const std::string fsAtomic = "#version 460 core\n" + block +
                                 "out vec4 o;\nvoid main() { o = vec4(float(atomicExchange(last, 1ul))); }\n";
    const std::string fsPlain = "#version 460 core\nout vec4 o;\nvoid main() { o = vec4(1.0); }\n";
    // (A split atomic's function declares the lock table too, unused.)
    auto split = [](const LinkResult& r, Stage s) {
        return r.stages[static_cast<int>(s)].msl.find("spvAtomic64Split(reinterpret_cast") != std::string::npos;
    };
    LinkInput both;
    both.shaders = {{Stage::Vertex, vs}, {Stage::Fragment, fsAtomic}};
    const LinkResult mixed = link(both);
    if (!mixed.ok) std::fprintf(stderr, "%s\n", mixed.log.c_str());
    CHECK(mixed.ok);
    CHECK(!split(mixed, Stage::Vertex));
    CHECK(mixed.stages[static_cast<int>(Stage::Vertex)].atomic64Locks);
    CHECK(mixed.stages[static_cast<int>(Stage::Fragment)].atomic64Locks);
    LinkInput alone;
    alone.shaders = {{Stage::Vertex, vs}, {Stage::Fragment, fsPlain}};
    const LinkResult single = link(alone);
    CHECK(single.ok);
    CHECK(split(single, Stage::Vertex));
}

// Without a Metal 3 GPU (the GPU of macOS 15 virtual machines), shaders
// requiring GL_NV_shader_atomic_int64 or GL_ARB_bindless_texture do not
// compile, and shaders enabling them do not get their features.
TEST(metal3_extensions_elsewhere) {
    const std::string body = "layout(local_size_x = 1) in;\n"
                             "layout(std430, binding = 0) buffer B { uint64_t v; };\n"
                             "void main() { atomicAdd(v, 1ul); }\n";
    const std::string require = "#version 460\n#extension GL_ARB_gpu_shader_int64 : require\n"
                                "#extension GL_NV_shader_atomic_int64 : require\n" + body;
    const std::string enable = "#version 460\n#extension GL_ARB_gpu_shader_int64 : require\n"
                               "#extension GL_NV_shader_atomic_int64 : enable\n" + body;
    const std::string bindless = "#version 460\n#extension GL_ARB_bindless_texture : require\n"
                                 "layout(local_size_x = 1) in;\nlayout(bindless_sampler) uniform sampler2D s;\n"
                                 "layout(std430, binding = 0) buffer B { vec4 o; };\n"
                                 "void main() { o = textureLod(s, vec2(0.5), 0.0); }\n";
    CHECK(compile(Stage::Compute, require).ok);
    CHECK(compile(Stage::Compute, bindless).ok);
    wmgl::limits::metal3().store(false);
    const CompileResult required = compile(Stage::Compute, require + " ");
    const CompileResult enabled = compile(Stage::Compute, enable + " ");
    const CompileResult handles = compile(Stage::Compute, bindless + " ");
    wmgl::limits::metal3().store(true);
    CHECK(!required.ok);
    CHECK(required.log.find("GL_NV_shader_atomic_int64' is not supported") != std::string::npos);
    CHECK(!enabled.ok);
    CHECK(!handles.ok);
}

// GL_ARB_bindless_texture in one stage of a program: a sampler uniform the
// other stage also declares links, as one handle both stages read.
TEST(bindless_in_one_stage) {
    LinkInput in;
    in.shaders = {{Stage::Vertex, "#version 460\n#extension GL_ARB_bindless_texture : require\nlayout(location = 0) in vec2 p;\n"
                                  "uniform sampler2D t;\nout vec4 c;\nvoid main() { c = textureLod(t, p, 0.0); gl_Position = vec4(p, 0.0, 1.0); }\n"},
                  {Stage::Fragment, "#version 460\nuniform sampler2D t;\nin vec4 c;\nout vec4 o;\nvoid main() { o = c + texture(t, vec2(0.5)); }\n"}};
    const LinkResult r = link(in);
    CHECK(r.ok);
    CHECK_EQ(r.uniforms.size(), size_t{1});
    if (r.uniforms.size() == 1) {
        CHECK_EQ(r.uniforms[0].handleSlot, 0);
        CHECK_EQ(r.uniforms[0].stageMask, (1u << static_cast<int>(Stage::Vertex)) | (1u << static_cast<int>(Stage::Fragment)));
    }
}

// An r32f image float atomics use in one stage is r32ui in the others (its
// slot binds an R32Uint view), and a module declaring uint after the image
// still validates (the pass moves uint up).
TEST(float_atomic_image_other_stages) {
    LinkInput in;
    in.shaders = {{Stage::Vertex, "#version 460 core\nlayout(location = 0) in vec2 position;\nlayout(r32f, binding = 0) uniform image2D img;\nout float v;\n"
                                  "void main() { v = imageLoad(img, ivec2(0, 0)).r; gl_Position = vec4(position, 0.0, 1.0); }\n"},
                  {Stage::Fragment, "#version 460 core\n#extension GL_NV_shader_atomic_float : require\nlayout(r32f, binding = 0) uniform image2D img;\n"
                                    "in float v;\nout vec4 color;\nvoid main() { imageAtomicAdd(img, ivec2(1, 0), 1.0); color = vec4(v / 4.0, 0.0, 0.0, 1.0); }\n"}};
    const LinkResult r = link(in);
    CHECK(r.ok);
    CHECK_EQ(r.images.size(), size_t{1});
    if (!r.images.empty()) CHECK_EQ(r.images[0].format, static_cast<GLenum>(GL_R32UI));
    const std::string& vertex = r.stages[static_cast<int>(Stage::Vertex)].msl;
    CHECK(vertex.find("texture2d<uint") != std::string::npos);
    CHECK(vertex.find("texture2d<float, access::read_write> img") == std::string::npos);
}

// GL_ARB_compute_variable_group_size: comments neither declare a variable
// size nor use gl_WorkGroupSize.
TEST(variable_group_size_comments) {
    LinkInput variable;
    variable.shaders = {{Stage::Compute, "#version 460\n#extension GL_ARB_compute_variable_group_size : require\n"
                                         "// gl_WorkGroupSize is undefined here: use gl_LocalGroupSizeARB\n"
                                         "layout(local_size_variable) in;\n"
                                         "layout(std430, binding = 0) buffer B { uvec3 size; };\n"
                                         "/* gl_LocalGroupSizeARB */ void main() { size = gl_LocalGroupSizeARB; }\n"}};
    const LinkResult a = link(variable);
    CHECK(a.ok);
    CHECK(a.computeVariableGroupSize);
    LinkInput fixed;
    fixed.shaders = {{Stage::Compute, "#version 460\n#extension GL_ARB_compute_variable_group_size : enable\n"
                                      "// was: layout(local_size_variable) in;\n"
                                      "layout(local_size_x = 8) in;\n"
                                      "layout(std430, binding = 0) buffer B { uvec3 size; };\n"
                                      "void main() { size = gl_WorkGroupSize; }\n"}};
    const LinkResult b = link(fixed);
    CHECK(b.ok);
    CHECK(!b.computeVariableGroupSize);
    CHECK_EQ(b.computeLocalSize[0], 8);
}

// Flat-input provoking-vertex analysis kills dead earlier stores when a flat
// output is unconditionally overwritten (including across helper calls), while
// keeping per-vertex sources on partial, conditional, early-return, loop, or RMW paths.
TEST(flat_varying_overwrite) {
    const std::string fs = "#version 460 core\nflat in ivec2 vFlat;\nout vec4 o;\n"
                           "void main() { o = vec4(vec2(vFlat), 0.0, 1.0); }\n";
    struct Case {
        const char* body;
        uint32_t expectedAttribs;
    };
    const Case cases[] = {
        // Direct overwrite in main kills earlier attribute store.
        {"void main() { vFlat = ivec2(aOverlay); vFlat = instOverlay[gl_BaseInstance + gl_InstanceID]; gl_Position = vec4(aPos, 0.0, 1.0); }\n", 0u},
        // Interprocedural overwrite: layout helper writes attribute, instance helper overwrites, material helper leaves it alone.
        {"void layoutV() { vFlat = ivec2(aOverlay); }\nvoid instV(ivec2 ov) { vFlat = ov; }\nvoid matV() {}\n"
         "void helper(ivec2 ov) { layoutV(); instV(ov); matV(); gl_Position = vec4(aPos, 0.0, 1.0); }\n"
         "void main() { helper(instOverlay[gl_BaseInstance + gl_InstanceID]); }\n", 0u},
        // Helper without overwrite keeps the attribute dependency.
        {"void layoutV() { vFlat = ivec2(aOverlay); }\nvoid instV() { gl_Position = vec4(aPos, 0.0, 1.0); }\n"
         "void main() { layoutV(); instV(); }\n", 1u << 3},
        // Conditional overwrite on one branch keeps the earlier attribute store.
        {"void main() { vFlat = ivec2(aOverlay); if (uFlag != 0) vFlat = instOverlay[gl_InstanceID]; gl_Position = vec4(aPos, 0.0, 1.0); }\n", 1u << 3},
        // Overwrite on both branches under a uniform condition kills the earlier store.
        {"void main() { vFlat = ivec2(aOverlay); if (uFlag != 0) vFlat = ivec2(1, 2); else vFlat = ivec2(3, 4); gl_Position = vec4(aPos, 0.0, 1.0); }\n", 0u},
        // Overwrite on both branches under a per-vertex condition keeps the condition's attribute.
        {"void main() { vFlat = ivec2(aOverlay); if (aPos.x > 0.0) vFlat = ivec2(1, 2); else vFlat = ivec2(3, 4); gl_Position = vec4(aPos, 0.0, 1.0); }\n", 1u << 0},
        // Helper with early return does not unconditionally overwrite.
        {"void maybeSet() { if (uFlag != 0) return; vFlat = ivec2(0); }\n"
         "void main() { vFlat = ivec2(aOverlay); maybeSet(); gl_Position = vec4(aPos, 0.0, 1.0); }\n", 1u << 3},
        // Partial component overwrite keeps the earlier store.
        {"void main() { vFlat = ivec2(aOverlay); vFlat.x = 0; gl_Position = vec4(aPos, 0.0, 1.0); }\n", 1u << 3},
        // Read-modify-write overwrite still depends on the earlier store.
        {"void main() { vFlat = ivec2(aOverlay); vFlat = vFlat + ivec2(1); gl_Position = vec4(aPos, 0.0, 1.0); }\n", 1u << 3},
        // Loop that may run zero times does not kill the earlier store.
        {"void main() { vFlat = ivec2(aOverlay); for (int i = 0; i < uFlag; ++i) vFlat = ivec2(0); gl_Position = vec4(aPos, 0.0, 1.0); }\n", 1u << 3},
    };
    for (const Case& c : cases) {
        LinkInput in;
        in.shaders = {{Stage::Vertex, std::string("#version 460 core\nlayout(location = 0) in vec2 aPos;\n"
                                                  "layout(location = 3) in vec2 aOverlay;\n"
                                                  "layout(std430, binding = 0) readonly buffer Inst { ivec2 instOverlay[]; };\n"
                                                  "uniform int uFlag;\nflat out ivec2 vFlat;\n") + c.body},
                      {Stage::Fragment, fs}};
        const LinkResult r = link(in);
        if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
        CHECK(r.ok);
        CHECK(!r.flatPerVertex);
        CHECK_EQ(r.flatAttribs, c.expectedAttribs);
    }
}

// Fetch-only (texelFetch / textureSize) samplers get discrete texture slots
// (kSlotFirstFetchTexture..) without consuming Metal's 16 sampler slots or
// spilling filtered samplers into an argument buffer.
TEST(shader_fetch_only_samplers_discrete) {
    const bool prevArg = wmgl::limits::argumentSamplers().exchange(true);
    std::string fs = "#version 430 core\n";
    for (int i = 0; i < 12; ++i) fs += "uniform sampler2D s" + std::to_string(i) + ";\n";
    for (int i = 0; i < 8; ++i) fs += "uniform sampler2D f" + std::to_string(i) + ";\n";
    fs += "out vec4 o;\nvoid main() {\n    vec4 sum = vec4(0.0);\n";
    for (int i = 0; i < 12; ++i) fs += "    sum += texture(s" + std::to_string(i) + ", vec2(0.5));\n";
    for (int i = 0; i < 8; ++i) fs += "    sum += texelFetch(f" + std::to_string(i) + ", ivec2(0), 0);\n";
    fs += "    o = sum;\n}\n";
    LinkInput in;
    in.shaders = {{Stage::Vertex, "#version 430 core\nin vec2 p;\nvoid main() { gl_Position = vec4(p, 0.0, 1.0); }\n"},
                  {Stage::Fragment, fs}};
    const LinkResult r = link(in);
    wmgl::limits::argumentSamplers().store(prevArg);
    if (!r.ok) std::fprintf(stderr, "%s\n", r.log.c_str());
    CHECK(r.ok);
    const std::string& msl = r.stages[static_cast<int>(Stage::Fragment)].msl;
    CHECK(msl.find("spvDescriptorSetBuffer1") == std::string::npos);
    int discreteSampled = 0, discreteFetch = 0;
    for (const SamplerSlotInfo& slot : r.samplers) {
        const int idx = slot.stageTexture[static_cast<int>(Stage::Fragment)];
        CHECK(idx >= 0 && idx < kArgumentSamplerBase);
        if (idx < static_cast<int>(kMaxStageSamplers)) ++discreteSampled;
        else if (idx >= static_cast<int>(kSlotFirstFetchTexture)) ++discreteFetch;
    }
    CHECK_EQ(discreteSampled, 12);
    CHECK_EQ(discreteFetch, 8);
}
