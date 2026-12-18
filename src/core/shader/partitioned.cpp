#include "core/shader/partitioned.h"

namespace wmgl::shader {
namespace {

struct Family {
    const char* scalar;
    const char* vector;  // the vector types' prefix
};

constexpr Family kFloat{"float", "vec"}, kInt{"int", "ivec"}, kUint{"uint", "uvec"}, kBool{"bool", "bvec"};

std::string typeName(const Family& family, int size) {
    return size == 1 ? std::string(family.scalar) : family.vector + std::to_string(size);
}

// `value`'s bits as unsigned integers, equal for equal values: zeros of
// either sign are equal, and a NaN equals itself.
std::string keyOf(const Family& family, int size) {
    const std::string type = typeName(family, size), key = typeName(kUint, size);
    if (std::string(family.scalar) == "float") {
        const std::string nonzero = size == 1 ? "value != 0.0" : "notEqual(value, " + type + "(0.0))";
        return "floatBitsToUint(value) * " + key + "(" + nonzero + ")";
    }
    return key + "(value)";
}

// `operation` of `a` and `b`.
std::string combined(const std::string& operation, const Family& family, int size) {
    const std::string type = typeName(family, size);
    if (std::string(family.scalar) == "bool") {  // and, or, xor of booleans: component by component
        const std::string bits = typeName(kUint, size);
        const char* symbol = operation == "And" ? " & " : operation == "Or" ? " | " : " ^ ";
        return type + "(" + bits + "(result)" + symbol + bits + "(other))";
    }
    if (operation == "Add") return "result + other";
    if (operation == "Mul") return "result * other";
    if (operation == "Min") return "min(result, other)";
    if (operation == "Max") return "max(result, other)";
    return operation == "And" ? "result & other" : operation == "Or" ? "result | other" : "result ^ other";
}

// The result of an exclusive scan's first invocation.
std::string identity(const std::string& operation, const Family& family, int size) {
    const std::string type = typeName(family, size), scalar = family.scalar;
    std::string value = "0";
    if (operation == "Mul") value = "1";
    if (operation == "And") value = scalar == "bool" ? "true" : scalar == "int" ? "-1" : "0xffffffffu";
    if (operation == "Min") value = scalar == "float" ? "uintBitsToFloat(0x7f800000u)" : scalar == "int" ? "0x7fffffff" : "0xffffffffu";
    if (operation == "Max") value = scalar == "float" ? "uintBitsToFloat(0xff800000u)" : scalar == "int" ? "int(0x80000000u)" : "0u";
    return type + "(" + value + ")";
}

}  // namespace

std::string partitionedFunctions(const std::string& source) {
    std::string out;
    auto uses = [&](const std::string& name) { return source.find(name) != std::string::npos; };
    if (uses("subgroupPartitionNV")) {
        for (const Family& family : {kFloat, kInt, kUint, kBool})
            for (int size = 1; size <= 4; ++size) {
                const std::string key = typeName(kUint, size);
                out += "uvec4 wmgl_subgroupPartition(" + typeName(family, size) + " value) { " + key + " key = " +
                       keyOf(family, size) + "; uvec4 active_ = subgroupBallot(true), ballot = uvec4(0u); " +
                       "for (uint lane = 0u; lane < gl_SubgroupSize; ++lane) if (subgroupShuffle(key, lane) == key) " +
                       "ballot[lane / 32u] |= 1u << (lane % 32u); return ballot & active_; } ";
            }
        out += "\n#define subgroupPartitionNV wmgl_subgroupPartition\n";
    }
    for (const char* kind : {"", "Inclusive", "Exclusive"})
        for (const char* operation : {"Add", "Mul", "Min", "Max", "And", "Or", "Xor"}) {
            const std::string name = std::string("subgroupPartitioned") + kind + operation + "NV";
            if (!uses(name)) continue;
            const std::string op = operation;
            const bool logical = op == "And" || op == "Or" || op == "Xor";
            const std::string local = std::string("wmgl_subgroupPartitioned") + kind + operation;
            for (const Family& family : {logical ? kBool : kFloat, kInt, kUint})
                for (int size = 1; size <= 4; ++size) {
                    const std::string type = typeName(family, size);
                    const std::string last = std::string(kind) == "Inclusive"   ? " && lane <= gl_SubgroupInvocationID"
                                             : std::string(kind) == "Exclusive" ? " && lane < gl_SubgroupInvocationID"
                                                                                : "";
                    out += type + " " + local + "(" + type + " value, uvec4 ballot) { " + type + " result = " +
                           identity(op, family, size) + "; bool any_ = false; " +
                           "for (uint lane = 0u; lane < gl_SubgroupSize; ++lane) { " + type +
                           " other = subgroupShuffle(value, lane); " +
                           "if ((ballot[lane / 32u] >> (lane % 32u) & 1u) != 0u" + last + ") { result = any_ ? " +
                           combined(op, family, size) + " : other; any_ = true; } } return result; } ";
                }
            out += "\n#define " + name + " " + local + "\n";
        }
    return out;
}

}  // namespace wmgl::shader
