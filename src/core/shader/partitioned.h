// GL_NV_shader_subgroup_partitioned over GL_KHR_shader_subgroup (issue #157).
//
// A partition is a set of a subgroup's invocations, given by a ballot. Metal
// reduces over a whole SIMD-group only, so each invocation reads every
// lane's value and combines those of its partition. (Letting the partitions
// take turns in a loop, each reducing inside an if, does not work: Metal's
// compiler moves the reduction behind the loop, where every lane runs it.)
#pragma once

#include <string>

namespace wmgl::shader {

// GLSL definitions of the extension's functions `source` names, with macros
// of their names (glslang's own are for SPIR-V's partitioned operations).
std::string partitionedFunctions(const std::string& source);

}  // namespace wmgl::shader
