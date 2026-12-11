#include "core/shader/include.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace wmgl::shader {

namespace {

// The GLSL 1.50 character set (section 3.1) without '"', '<', '>' and the
// whitespace other than space.
bool pathCharacter(char c) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return true;
    return c != '\0' && std::strchr("_.+-/*%[](){}^|&~=!:;,?# ", c) != nullptr;
}

std::string directoryOf(const std::string& canonical) {
    const size_t slash = canonical.rfind('/');
    return slash == 0 || slash == std::string::npos ? std::string("/") : canonical.substr(0, slash);
}

struct Expander {
    const std::vector<std::string>& searchPaths;
    const std::function<std::optional<std::string>(const std::string&)>& lookup;
    std::vector<std::string> stack;  // canonical paths being included
    bool expanded = false;

    // The named string an #include of `path` (between `delimiter`s) finds,
    // from a string in `directory` ("": the shader's own strings).
    std::optional<std::pair<std::string, std::string>> resolve(const std::string& path, char delimiter,
                                                               const std::string& directory) {
        std::vector<std::string> candidates;
        if (!path.empty() && path[0] == '/') {
            candidates.push_back(canonicalIncludePath(path));
        } else {
            if (delimiter == '"' && !directory.empty()) candidates.push_back(canonicalIncludePath(path, directory));
            for (const std::string& at : searchPaths) candidates.push_back(canonicalIncludePath(path, at));
        }
        for (const std::string& c : candidates) {
            if (c.empty()) continue;
            if (std::optional<std::string> s = lookup(c)) return std::make_pair(c, std::move(*s));
        }
        return std::nullopt;
    }

    std::string expand(const std::string& source, const std::string& directory) {
        std::string out;
        out.reserve(source.size());
        bool block = false;  // in a /* */ comment at the start of the line
        size_t line = 1;
        for (size_t at = 0; at <= source.size();) {
            size_t end = source.find('\n', at);
            if (end == std::string::npos) end = source.size();
            const std::string text = source.substr(at, end - at);
            bool replaced = false;
            if (!block) {
                size_t i = text.find_first_not_of(" \t\r");
                if (i != std::string::npos && text[i] == '#') {
                    i = text.find_first_not_of(" \t", i + 1);
                    if (i != std::string::npos && text.compare(i, 7, "include") == 0 &&
                        (i + 7 == text.size() || !(std::isalnum(static_cast<unsigned char>(text[i + 7])) || text[i + 7] == '_'))) {
                        i = text.find_first_not_of(" \t", i + 7);
                        if (i != std::string::npos && (text[i] == '"' || text[i] == '<')) {
                            const char close = text[i] == '"' ? '"' : '>';
                            const size_t last = text.find(close, i + 1);
                            if (last != std::string::npos) {
                                const std::string path = text.substr(i + 1, last - i - 1);
                                if (auto found = resolve(path, text[i], directory)) {
                                    replaced = true;
                                    expanded = true;
                                    if (std::find(stack.begin(), stack.end(), found->first) == stack.end() && stack.size() < 64) {
                                        stack.push_back(found->first);
                                        std::string content = expand(found->second, directoryOf(found->first));
                                        stack.pop_back();
                                        out += "#line 1\n" + content;
                                        if (content.empty() || content.back() != '\n') out += '\n';
                                        out += "#line " + std::to_string(line + 1);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            if (!replaced) out += text;
            // The comment state after this line.
            for (size_t i = 0; i < text.size(); ++i) {
                if (block) {
                    if (text[i] == '*' && i + 1 < text.size() && text[i + 1] == '/') block = false, ++i;
                } else if (text[i] == '/' && i + 1 < text.size()) {
                    if (text[i + 1] == '/') break;
                    if (text[i + 1] == '*') block = true, ++i;
                }
            }
            if (end == source.size()) break;
            out += '\n';
            at = end + 1;
            ++line;
        }
        return out;
    }
};

}  // namespace

bool validIncludePath(std::string_view path) {
    if (path.empty() || path.back() == '/' || path.find("//") != std::string_view::npos) return false;
    return std::all_of(path.begin(), path.end(), pathCharacter);
}

bool validAbsoluteIncludePath(std::string_view path) { return !path.empty() && path[0] == '/' && validIncludePath(path); }

std::string canonicalIncludePath(std::string_view path, std::string_view directory) {
    if (!validIncludePath(path)) return {};
    std::string full = path[0] == '/' ? std::string(path) : std::string(directory) + "/" + std::string(path);
    std::vector<std::string> tokens;
    size_t at = 0;
    while (at < full.size()) {
        size_t end = full.find('/', at);
        if (end == std::string::npos) end = full.size();
        const std::string token = full.substr(at, end - at);
        if (token == "..") {
            if (!tokens.empty()) tokens.pop_back();
        } else if (!token.empty() && token != ".") {
            tokens.push_back(token);
        }
        at = end + 1;
    }
    std::string out;
    for (const std::string& t : tokens) out += "/" + t;
    return out.empty() ? std::string("/") : out;
}

std::string expandIncludes(const std::string& source, const std::vector<std::string>& searchPaths,
                           const std::function<std::optional<std::string>(const std::string&)>& lookup, bool* expanded) {
    // Without a directive, nothing to do (most shaders).
    if (source.find("include") == std::string::npos) {
        if (expanded) *expanded = false;
        return source;
    }
    Expander e{searchPaths, lookup, {}, false};
    std::string out = e.expand(source, "");
    if (expanded) *expanded = e.expanded;
    return e.expanded ? out : source;
}

}  // namespace wmgl::shader
