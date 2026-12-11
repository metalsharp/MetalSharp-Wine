// GL_ARB_shading_language_include: path names and the expansion of
// #include directives against the named strings of a share group.
//
// Includes are expanded in the source text before anything else reads it
// (the driver's GLSL rewrites see the included code too). A directive that
// cannot be resolved stays as it is: glslang reports it where it is in an
// active part of the shader, and skips it inside an #if that is not taken,
// as a preprocessor would.
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace wmgl::shader {

// A path of the extension (its section "Path names"): tokens of the GLSL
// 1.50 character set without double quotes, angle brackets or whitespace
// but spaces, separated by '/', none empty (no "//", no trailing '/').
bool validIncludePath(std::string_view path);

// A valid path that starts with '/'.
bool validAbsoluteIncludePath(std::string_view path);

// `path` with "." and ".." resolved ("/a/./b/../c" is "/a/c"; ".." at the
// root stays there), relative to `directory` (absolute, canonical) when it
// does not start with '/'. Empty when `path` is not valid.
std::string canonicalIncludePath(std::string_view path, std::string_view directory = "/");

// The source with its #include directives (outside comments) replaced by
// the named strings they name, in turn expanded. `lookup` gives the string
// at a canonical path, or nothing. Relative paths are searched in
// `searchPaths` (absolute, canonical); a "..." include in an included
// string first in that string's directory. An include of a string already
// being included (a cycle, which only include guards would end) expands to
// nothing. `expanded` is set when anything was.
std::string expandIncludes(const std::string& source, const std::vector<std::string>& searchPaths,
                           const std::function<std::optional<std::string>(const std::string&)>& lookup,
                           bool* expanded = nullptr);

}  // namespace wmgl::shader
