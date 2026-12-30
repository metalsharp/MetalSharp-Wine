// What desktop drivers let through in GLSL that the specification does not,
// and shader packs ship with. A shader that fails to compile is tried again
// without the text at fault when dropping it changes nothing the shader does.
#pragma once

#include <string>

#include "core/shader/compiler.h"

namespace wmgl::shader {

// Compiles `source` as compile() does. When that fails on one of the faults
// below, the shader is compiled without it, and `repaired` is the source that
// compiled (for the link); the log then says what was left out, as warnings.
//
// - An error inside a function nothing calls: the functions main() cannot
//   reach are left out. Arc reads uniforms it does not declare in such
//   functions, which the drivers it was written on never look at.
// - "uniform mat4 a, b;" where an unnamed uniform block before it has a
//   member b of the same type: the second declaration of b is left out.
//   Iris 1.11.7 hands RenderPearl's terrain shaders over that way.
// - textureOffset, textureLodOffset or texelFetchOffset of a 2D sampler with
//   an offset that is not a constant expression (a function's parameter, in
//   Arc's final pass): the lookup is made at the coordinates the offset
//   gives, which is the same texel.
// - A shader without #version that converts an int to a float implicitly
//   ("a * 10"): it is compiled as GLSL 1.20, which added those conversions
//   (GLSL 1.20 section 4.1.10). A shader that declares #version 110 is not.
// - "out vec4 v = vec4(0.0);": an initializer on a shader output. The output
//   is given the value at the start of main(), as on the drivers that take
//   it. The Witcher 2's macOS port declares every output so.
// - An extraneous semicolon at global scope before GLSL 4.60 (standalone ";",
//   after a function body, or "};;" from a macro expansion): empty global
//   declarations were added in GLSL 4.60, and desktop drivers accept them in
//   earlier versions too.
CompileResult compileTolerant(Stage stage, const std::string& source, std::string& repaired);

// WINEMETALGL_STRICT_GLSL=1 turns all of it off. OpenGL ES contexts never
// tolerate any of it.
//
// The pieces, for tests. Each returns `source` unchanged when it does not apply.
std::string withoutUnreachableFunctions(const std::string& source, int errorLine);
std::string withVariableTexelOffsets(const std::string& source, int errorLine);
std::string withoutBlockMemberRedeclaration(const std::string& source, int errorLine, const std::string& name);
// The outputs outside #if groups together, and the one at errorLine in one.
std::string withOutputsSetInMain(const std::string& source, int errorLine);
std::string withoutExtraneousSemicolons(const std::string& source);

}  // namespace wmgl::shader
