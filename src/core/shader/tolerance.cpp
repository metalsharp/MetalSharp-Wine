#include "core/shader/tolerance.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <regex>
#include <set>
#include <vector>

namespace wmgl::shader {

namespace {

// `source` with comments and preprocessor lines blanked (newlines kept), so
// positions and line numbers stay those of the source.
std::string codeOnly(const std::string& source) {
    std::string out = source;
    const size_t n = out.size();
    bool lineStart = true;
    for (size_t i = 0; i < n;) {
        if (out[i] == '/' && i + 1 < n && out[i + 1] == '/') {
            while (i < n && out[i] != '\n') out[i++] = ' ';
        } else if (out[i] == '/' && i + 1 < n && out[i + 1] == '*') {
            while (i < n && !(out[i] == '*' && i + 1 < n && out[i + 1] == '/')) {
                if (out[i] != '\n') out[i] = ' ';
                ++i;
            }
            if (i < n) out[i++] = ' ';
            if (i < n) out[i++] = ' ';
        } else if (lineStart && out[i] == '#') {
            // A directive, with its continuation lines.
            while (i < n && out[i] != '\n') {
                if (out[i] == '\\' && i + 1 < n && out[i + 1] == '\n') {
                    out[i] = ' ';
                    i += 2;
                    continue;
                }
                out[i++] = ' ';
            }
        } else {
            if (out[i] == '\n') lineStart = true;
            else if (!std::isspace(static_cast<unsigned char>(out[i]))) lineStart = false;
            ++i;
        }
    }
    return out;
}

bool word(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

// Whether a line of `source` is a #version directive.
bool hasVersionDirective(const std::string& source) {
    size_t at = 0;
    while (at < source.size()) {
        size_t i = at;
        while (i < source.size() && (source[i] == ' ' || source[i] == '\t')) ++i;
        if (i < source.size() && source[i] == '#') {
            ++i;
            while (i < source.size() && (source[i] == ' ' || source[i] == '\t')) ++i;
            if (source.compare(i, 7, "version") == 0) return true;
        }
        const size_t end = source.find('\n', at);
        if (end == std::string::npos) break;
        at = end + 1;
    }
    return false;
}

struct Function {
    std::string name;
    size_t begin, bodyBegin, end;  // [begin, end): the definition; the body's '{' at bodyBegin
};

// The function definitions at global scope of `code` (codeOnly's output).
std::vector<Function> functions(const std::string& code) {
    std::vector<Function> out;
    size_t statement = 0;  // where the declaration at hand starts
    int depth = 0;
    for (size_t i = 0; i < code.size(); ++i) {
        const char c = code[i];
        if (c == '{') {
            if (depth++ != 0) continue;
            // A function body follows the ')' of a parameter list.
            size_t before = i;
            while (before > statement && std::isspace(static_cast<unsigned char>(code[before - 1]))) --before;
            if (before == statement || code[before - 1] != ')') continue;
            int parens = 0;
            size_t open = before;
            while (open > statement) {
                --open;
                if (code[open] == ')') ++parens;
                else if (code[open] == '(' && --parens == 0) break;
            }
            size_t nameEnd = open;
            while (nameEnd > statement && std::isspace(static_cast<unsigned char>(code[nameEnd - 1]))) --nameEnd;
            size_t nameBegin = nameEnd;
            while (nameBegin > statement && word(code[nameBegin - 1])) --nameBegin;
            if (nameBegin == nameEnd) continue;
            size_t begin = statement;
            while (begin < nameBegin && std::isspace(static_cast<unsigned char>(code[begin]))) ++begin;
            // "layout(...) uniform Block {" and the like are not functions: a
            // function's name follows its return type.
            if (begin == nameBegin) continue;
            out.push_back({code.substr(nameBegin, nameEnd - nameBegin), begin, i, 0});
        } else if (c == '}') {
            if (--depth != 0) continue;
            if (!out.empty() && out.back().end == 0) out.back().end = i + 1;
            statement = i + 1;
        } else if (c == ';' && depth == 0) {
            statement = i + 1;
        }
    }
    while (!out.empty() && out.back().end == 0) out.pop_back();
    return out;
}

// The names followed by '(' in code[begin, end).
void calls(const std::string& code, size_t begin, size_t end, std::set<std::string>& out) {
    for (size_t i = begin; i < end;) {
        if (!word(code[i]) || (i > begin && word(code[i - 1]))) {
            ++i;
            continue;
        }
        size_t j = i;
        while (j < end && word(code[j])) ++j;
        size_t k = j;
        while (k < end && std::isspace(static_cast<unsigned char>(code[k]))) ++k;
        if (k < end && code[k] == '(') out.insert(code.substr(i, j - i));
        i = j;
    }
}

size_t lineStart(const std::string& text, int line) {
    size_t at = 0;
    for (int l = 1; l < line; ++l) {
        at = text.find('\n', at);
        if (at == std::string::npos) return at;
        ++at;
    }
    return at;
}

}  // namespace

std::string withoutUnreachableFunctions(const std::string& source, int errorLine) {
    // #line would move the error's line, and a subroutine is called through
    // a uniform, not by name.
    if (source.find("#line") != std::string::npos || source.find("subroutine") != std::string::npos) return source;
    const std::string code = codeOnly(source);
    const std::vector<Function> all = functions(code);
    const size_t at = lineStart(code, errorLine);
    if (at == std::string::npos) return source;
    const Function* faulty = nullptr;
    for (const Function& f : all)
        if (at >= f.bodyBegin && at < f.end) faulty = &f;
    if (!faulty) return source;
    // What main() reaches, by name (overloads together), and what the text
    // outside every function names (initializers; macros are not seen here,
    // so a shader with function-like macros keeps everything).
    if (source.find("#define") != std::string::npos) {
        static const std::regex functionLike("#[ \t]*define[ \t]+\\w+\\(");
        if (std::regex_search(source, functionLike)) return source;
    }
    std::set<std::string> reached, pending;
    size_t last = 0;
    for (const Function& f : all) {
        calls(code, last, f.begin, pending);
        last = f.end;
    }
    calls(code, last, code.size(), pending);
    pending.insert("main");
    while (!pending.empty()) {
        const std::string name = *pending.begin();
        pending.erase(pending.begin());
        if (!reached.insert(name).second) continue;
        for (const Function& f : all)
            if (f.name == name) {
                std::set<std::string> inner;
                calls(code, f.bodyBegin, f.end, inner);
                for (const std::string& callee : inner)
                    if (!reached.count(callee)) pending.insert(callee);
            }
    }
    if (reached.count(faulty->name)) return source;
    std::string out = source;
    for (const Function& f : all)
        if (!reached.count(f.name))
            for (size_t i = f.begin; i < f.end; ++i)
                if (out[i] != '\n') out[i] = ' ';
    return out;
}

std::string withoutBlockMemberRedeclaration(const std::string& source, int errorLine, const std::string& name) {
    if (source.find("#line") != std::string::npos) return source;
    const std::string code = codeOnly(source);
    const size_t begin = lineStart(code, errorLine);
    if (begin == std::string::npos) return source;
    size_t end = code.find('\n', begin);
    if (end == std::string::npos) end = code.size();
    const std::string line = code.substr(begin, end - begin);
    // "uniform T a, name, b;" on one line.
    std::smatch m;
    static const std::regex declaration("^\\s*uniform\\s+(\\w+)\\s+([\\w\\s,]+);\\s*$");
    if (!std::regex_match(line, m, declaration)) return source;
    const std::string type = m[1];
    // An unnamed uniform block before it with "T name;".
    const std::regex block("uniform\\s+\\w+\\s*\\{[^}]*\\b" + type + "\\s+" + name + "\\s*;[^}]*\\}\\s*;");
    const std::string before = code.substr(0, begin);
    if (!std::regex_search(before, block)) return source;
    std::vector<std::string> kept;
    bool found = false;
    const std::string list = m[2];
    for (size_t i = 0; i <= list.size();) {
        size_t comma = list.find(',', i);
        if (comma == std::string::npos) comma = list.size();
        std::string declarator = list.substr(i, comma - i);
        declarator.erase(0, declarator.find_first_not_of(" \t"));
        declarator.erase(declarator.find_last_not_of(" \t") + 1);
        if (declarator == name) found = true;
        else if (!declarator.empty()) kept.push_back(declarator);
        i = comma + 1;
    }
    if (!found) return source;
    std::string replacement;
    if (!kept.empty()) {
        replacement = "uniform " + type + " ";
        for (size_t i = 0; i < kept.size(); ++i) replacement += (i ? ", " : "") + kept[i];
        replacement += ";";
    }
    return source.substr(0, begin) + replacement + source.substr(end);
}

std::string withVariableTexelOffsets(const std::string& source, int errorLine) {
    if (source.find("#line") != std::string::npos) return source;
    const std::string code = codeOnly(source);
    const size_t begin = lineStart(code, errorLine);
    if (begin == std::string::npos) return source;
    size_t end = code.find('\n', begin);
    if (end == std::string::npos) end = code.size();
    std::string out = source;
    bool changed = false;
    // Right to left, so earlier positions stay valid.
    static const char* const kNames[] = {"textureLodOffset", "texelFetchOffset", "textureOffset"};
    for (size_t at = end; at-- > begin;) {
        for (const char* name : kNames) {
            const size_t length = std::strlen(name);
            if (code.compare(at, length, name) != 0 || (at > 0 && word(code[at - 1]))) continue;
            size_t open = at + length;
            while (open < end && code[open] == ' ') ++open;
            if (open >= end || code[open] != '(') continue;
            // The arguments, split at the commas of this call.
            std::vector<std::string> arguments(1);
            int depth = 0;
            size_t close = open;
            for (size_t i = open; i < end; ++i) {
                const char c = code[i];
                if (c == '(' || c == '[') {
                    if (depth++ == 0) continue;
                } else if (c == ')' || c == ']') {
                    if (--depth == 0) { close = i; break; }
                } else if (c == ',' && depth == 1) {
                    arguments.emplace_back();
                    continue;
                }
                arguments.back() += c;
            }
            if (close == open) continue;
            std::string call;
            const std::string n = name;
            if (n == "textureLodOffset" && arguments.size() == 4)
                call = "textureLod(" + arguments[0] + ", (" + arguments[1] + ") + vec2(" + arguments[3] + ") / vec2(textureSize(" +
                       arguments[0] + ", int(" + arguments[2] + "))), " + arguments[2] + ")";
            else if (n == "texelFetchOffset" && arguments.size() == 4)
                call = "texelFetch(" + arguments[0] + ", (" + arguments[1] + ") + (" + arguments[3] + "), " + arguments[2] + ")";
            else if (n == "textureOffset" && (arguments.size() == 3 || arguments.size() == 4))
                call = "texture(" + arguments[0] + ", (" + arguments[1] + ") + vec2(" + arguments[2] + ") / vec2(textureSize(" +
                       arguments[0] + ", 0))" + (arguments.size() == 4 ? ", " + arguments[3] : "") + ")";
            if (call.empty()) continue;
            out.replace(at, close + 1 - at, call);
            changed = true;
            break;
        }
    }
    return changed ? out : source;
}

std::string withOutputsSetInMain(const std::string& source, int errorLine) {
    const std::string code = codeOnly(source);
    const std::vector<Function> all = functions(code);
    // The line with the error, where #line does not move it.
    size_t at = std::string::npos, atEnd = 0;
    if (source.find("#line") == std::string::npos) at = lineStart(code, errorLine);
    if (at != std::string::npos) atEnd = std::min(code.find('\n', at), code.size());
    // Where #if groups begin (+1) and end (-1): what is inside one may not be
    // compiled, so its outputs are set only once the compiler names them.
    std::vector<std::pair<size_t, int>> groups;
    static const std::regex conditional("(?:^|\\n)[ \\t]*#[ \\t]*(if|endif)");
    for (std::sregex_iterator m(source.begin(), source.end(), conditional), none; m != none; ++m)
        groups.emplace_back(static_cast<size_t>(m->position(1)), (*m)[1] == "if" ? 1 : -1);
    const auto grouped = [&](size_t position) {
        int depth = 0;
        for (const auto& [where, change] : groups)
            if (where < position) depth += change;
        return depth > 0;
    };

    std::string out = source, assignments;
    const auto nests = [](char c) { return c == '(' || c == '[' || c == '{' ? 1 : c == ')' || c == ']' || c == '}' ? -1 : 0; };
    // The initializers of the declaration code[begin, end), such as
    // "out vec4 a[2] = vec4[2](x, y), b = z", go to `assignments`.
    const auto convert = [&](size_t begin, size_t end) {
        bool output = false;
        std::string name;  // the last word outside brackets: before '=', the variable's
        int depth = 0;
        for (size_t i = begin; i < end;) {
            if (depth == 0 && word(code[i])) {
                size_t j = i;
                while (j < end && word(code[j])) ++j;
                name = code.substr(i, j - i);
                output |= name == "out" || name == "varying";
                i = j;
                continue;
            }
            if (depth == 0 && code[i] == '=') {
                if (!output) return;
                size_t stop = i + 1;
                for (int inner = 0; stop < end && !(code[stop] == ',' && inner == 0); ++stop) inner += nests(code[stop]);
                std::string value = code.substr(i + 1, stop - i - 1);
                std::replace(value.begin(), value.end(), '\n', ' ');
                assignments += " " + name + " =" + value + ";";
                for (; i < stop; ++i)
                    if (out[i] != '\n') out[i] = ' ';
                continue;
            }
            depth += nests(code[i++]);
        }
    };
    size_t begin = 0;
    int depth = 0;
    auto function = all.begin();
    for (size_t i = 0; i < code.size(); ++i) {
        if (function != all.end() && i == function->begin) {
            i = function->end - 1;
            begin = function->end;
            ++function;
            continue;
        }
        depth += nests(code[i]);
        if (code[i] != ';' || depth != 0) continue;
        const size_t first = std::min(code.find_first_not_of(" \t\r\n", begin), i);
        if (!grouped(first) || (at != std::string::npos && first < atEnd && i >= at)) convert(first, i);
        begin = i + 1;
    }
    if (assignments.empty()) return source;
    bool placed = false;
    for (auto f = all.rbegin(); f != all.rend(); ++f) {
        if (f->name != "main") continue;
        out.insert(f->bodyBegin + 1, assignments);
        placed = true;
    }
    return placed ? out : source;
}

std::string withoutExtraneousSemicolons(const std::string& source) {
    const std::string code = codeOnly(source);
    const std::vector<Function> all = functions(code);
    std::string out = source;
    bool changed = false, hasToken = false;
    int depth = 0;
    auto function = all.begin();
    for (size_t i = 0; i < code.size(); ++i) {
        if (function != all.end() && i == function->begin) {
            i = function->end - 1;
            hasToken = false;
            ++function;
            continue;
        }
        const char c = code[i];
        if (c == '{' || c == '(' || c == '[') {
            if (depth == 0) hasToken = true;
            ++depth;
        } else if (c == '}' || c == ')' || c == ']') {
            if (depth > 0) --depth;
        } else if (c == ';' && depth == 0) {
            if (!hasToken) {
                out[i] = ' ';
                changed = true;
            }
            hasToken = false;
        } else if (depth == 0 && !std::isspace(static_cast<unsigned char>(c))) {
            hasToken = true;
        }
    }
    return changed ? out : source;
}

CompileResult compileTolerant(Stage stage, const std::string& source, std::string& repaired) {
    repaired.clear();
    const CompileResult first = compile(stage, source);
    if (first.ok) return first;
    // WINEMETALGL_STRICT_GLSL=1: the specification's errors, all of them.
    static const bool strict = [] {
        const char* v = std::getenv("WINEMETALGL_STRICT_GLSL");
        return v && v[0] == '1';
    }();
    if (strict) return first;
    // GLSL 1.10 has no implicit int-to-float conversion ("x * 10"); 1.20 added
    // it, and desktop drivers allow it in shaders without a #version. Such a
    // shader is compiled as 1.20, its lines kept by #line.
    if (first.log.find("(or there is no acceptable conversion)") != std::string::npos && !hasVersionDirective(source)) {
        const std::string raised = "#version 120\n#line 0\n" + source;
        CompileResult result = compile(stage, raised);
        if (!result.ok) return first;
        result.log = "WARNING: 0:0: '#version' : no #version and an implicit conversion GLSL 1.10 does not have; "
                     "compiled as GLSL 1.20\n" + result.log;
        repaired = raised;
        return result;
    }
    static const std::regex error(
        "ERROR: (\\d+:(\\d+)): '([\\w ]+)' : +(undeclared identifier|redefinition|no matching overloaded function "
        "found|argument must be compile-time constant|cannot initialize this type of qualifier|"
        "not supported for this version or the enabled extensions)");
    std::string current = source, notes;
    CompileResult result = first;
    // One fault at a time: each try reports its first error.
    for (int tries = 0; tries < 16 && !result.ok; ++tries) {
        std::smatch m;
        if (!std::regex_search(result.log, m, error)) return first;
        // The line, and with the number of its string ("#line 1 2"), as logs name it.
        const int line = std::stoi(m[2]);
        const std::string position = m[1], name = m[3], kind = m[4];
        std::string next = current;
        if (kind == "not supported for this version or the enabled extensions") {
            if (name != "extraneous semicolon") return first;
            next = withoutExtraneousSemicolons(current);
            // The semicolon may come from a macro, and a block whose keyword
            // or name does ("uniform NAME(Foo) { ... };") looks like a
            // function, whose semicolon would go: then macros are expanded.
            if (next == current || !compile(stage, next).ok) {
                const std::string expanded = preprocess(stage, current);
                const std::string stripped = withoutExtraneousSemicolons(expanded);
                if (stripped != expanded) next = stripped;
            }
            if (next != current)
                notes += "WARNING: " + position +
                         ": 'extraneous semicolon' : empty declaration at global scope; ignored\n";
            else
                return first;
        }
        if (kind == "redefinition") {
            next = withoutBlockMemberRedeclaration(current, line, name);
            if (next != current)
                notes += "WARNING: " + position + ": '" + name +
                         "' : declared again as a uniform; the declaration in the uniform block is used\n";
        }
        if (kind == "cannot initialize this type of qualifier" && name == "out") {
            next = withOutputsSetInMain(current, line);
            if (next != current)
                notes += "WARNING: " + position +
                         ": 'out' : initializer on a shader output; the output is set at the start of main()\n";
        }
        if (kind == "argument must be compile-time constant" && name == "texel offset") {
            next = withVariableTexelOffsets(current, line);
            if (next != current)
                notes += "WARNING: " + position +
                         ": 'texel offset' : not a constant expression; the offset is applied to the coordinates\n";
        }
        if (next == current) {
            next = withoutUnreachableFunctions(current, line);
            if (next != current)
                notes += "WARNING: " + position + ": '" + name + "' : " + kind +
                         " in a function that is never called; the functions main() does not reach are left out\n";
        }
        if (next == current) return first;
        current = next;
        result = compile(stage, current);
    }
    if (!result.ok) return first;
    result.log = notes + result.log;
    repaired = current;
    return result;
}

}  // namespace wmgl::shader
