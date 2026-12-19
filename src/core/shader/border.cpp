#include "core/shader/border.h"

#include "core/shader/compiler.h"

#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
#include <mutex>
#include <regex>
#include <set>
#include <string_view>
#include <unordered_set>

namespace wmgl::shader {
namespace {

// `call` (a sample_compare or gather_compare) with its reference argument,
// the one that holds `reference` (divided by q for a projective lookup),
// clamped to [0, 1]; empty if it is not found.
std::string clampedReference(const std::string& call, const std::string& reference) {
    size_t open = call.find("sample_compare(");
    if (open == std::string::npos) open = call.find("gather_compare(");
    if (open == std::string::npos) return {};
    open = call.find('(', open);
    // The top-level arguments: sampler, coordinates, [layer,] reference, ...
    std::vector<std::pair<size_t, size_t>> args;
    int depth = 0;
    size_t start = open + 1;
    for (size_t i = start; i < call.size(); ++i) {
        const char c = call[i];
        if (c == '(' || c == '[') ++depth;
        else if ((c == ')' || c == ']') && depth > 0) --depth;
        else if ((c == ',' || c == ')') && depth == 0) {
            args.push_back({start, i});
            if (c == ')') break;
            start = i + 1;
        }
    }
    for (size_t k = 2; k < args.size(); ++k) {
        const auto [from, to] = args[k];
        if (std::string(call, from, to - from).find(reference) == std::string::npos) continue;
        std::string out = call;
        out.insert(to, ")");
        out.insert(from, "saturate(");
        return out;
    }
    return {};
}

// The emulation's MSL helpers (one copy per variant function).
//
// A macro's arguments: r, the sampled or gathered value; t, s, the texture
// and sampler; c, the coordinates as GL gives them (an array's layer last);
// o, the texel offset (0: none); for samples lk (0: implicit level of
// detail, 1: explicit la, 2: implicit plus bias la, 3: gradients gx, gy)
// and d, the depth reference; for gathers k, the component.
//
// The value stays the hardware's while the filter footprint is inside the
// image along every CLAMP_TO_BORDER axis (unless filter has 32: then every
// lookup is filtered here, with the LOD bias). Otherwise nearest filtering gives
// the border colour, and linear filtering is done here from texel reads,
// with the border colour for texels outside the image (and the texture's
// other wrap modes); a gather takes the border colour for its texels outside
// the image.
constexpr const char* kLibrary = R"MSL(
// ---- WineMetalGL: clamp-to-border emulation (core/shader/border.h)
struct wmgl_bp {
    uint axes;     // bits 0-2: S, T, R wrap to the border; 4-6: mirrored once; 8-10: MIRROR_CLAMP_EXT
    uint filter;   // 1: magnification linear, 2: minification linear, 4: mipmaps nearest, 8: linear, 16: rectangle,
                   // 32: every lookup (LOD bias), not only those at the border,
                   // 64: minimum, 128: maximum of the texels (GL_ARB_texture_filter_minmax)
    uint wrap;     // 4 bits per axis: 0 border, 1 repeat, 2 mirrored repeat, 3 clamp to edge, 4 mirror clamp to edge,
                   // 5 mirror clamp to border
    uint cmp;      // compare function (GL_NEVER + n), 8: none
    float minLod, maxLod, lodBias;
};
inline int3 wmgl_off(int o) { return int3(o, 0, 0); }
inline int3 wmgl_off(int2 o) { return int3(o, 0); }
inline int3 wmgl_off(int3 o) { return o; }
inline float3 wmgl_f3(int) { return float3(0.0); }
inline float3 wmgl_f3(float v) { return float3(v, 0.0, 0.0); }
inline float3 wmgl_f3(float2 v) { return float3(v, 0.0); }
inline float3 wmgl_f3(float3 v) { return v; }
// Spatial coordinates, their count (w) and the layer.
template<typename T> inline float4 wmgl_uvw(texture2d<T>, float c) { return float4(c, 0.0, 0.0, 1.0); }
template<typename T> inline float4 wmgl_uvw(texture2d<T>, float2 c) { return float4(c, 0.0, 2.0); }
template<typename T> inline float4 wmgl_uvw(texture2d_array<T>, float2 c) { return float4(c.x, 0.0, 0.0, 1.0); }
template<typename T> inline float4 wmgl_uvw(texture2d_array<T>, float3 c) { return float4(c.xy, 0.0, 2.0); }
template<typename T> inline float4 wmgl_uvw(texture3d<T>, float3 c) { return float4(c, 3.0); }
inline float4 wmgl_uvw(depth2d<float>, float c) { return float4(c, 0.0, 0.0, 1.0); }
inline float4 wmgl_uvw(depth2d<float>, float2 c) { return float4(c, 0.0, 2.0); }
inline float4 wmgl_uvw(depth2d_array<float>, float2 c) { return float4(c.x, 0.0, 0.0, 1.0); }
inline float4 wmgl_uvw(depth2d_array<float>, float3 c) { return float4(c.xy, 0.0, 2.0); }
inline float wmgl_layer(float) { return 0.0; }
inline float wmgl_layer(float2 c) { return c.y; }
inline float wmgl_layer(float3 c) { return c.z; }
template<typename T> inline uint wmgl_layers(texture2d<T>) { return 1u; }
template<typename T> inline uint wmgl_layers(texture3d<T>) { return 1u; }
inline uint wmgl_layers(depth2d<float>) { return 1u; }
template<typename T> inline uint wmgl_layers(texture2d_array<T> t) { return t.get_array_size(); }
inline uint wmgl_layers(depth2d_array<float> t) { return t.get_array_size(); }
template<typename T, typename C> inline uint wmgl_layer_of(T t, C c) {
    return wmgl_layers(t) > 1u ? uint(clamp(floor(wmgl_layer(c) + 0.5), 0.0, float(wmgl_layers(t) - 1u))) : 0u;
}
template<typename T> inline float3 wmgl_size(texture2d<T> t, uint l) { return float3(t.get_width(l), t.get_height(l), 1.0); }
template<typename T> inline float3 wmgl_size(texture2d_array<T> t, uint l) { return float3(t.get_width(l), t.get_height(l), 1.0); }
template<typename T> inline float3 wmgl_size(texture3d<T> t, uint l) {
    return float3(t.get_width(l), t.get_height(l), t.get_depth(l));
}
inline float3 wmgl_size(depth2d<float> t, uint l) { return float3(t.get_width(l), t.get_height(l), 1.0); }
inline float3 wmgl_size(depth2d_array<float> t, uint l) { return float3(t.get_width(l), t.get_height(l), 1.0); }
template<typename T> inline vec<T, 4> wmgl_read(texture2d<T> t, int3 i, uint, uint l) { return t.read(uint2(i.xy), l); }
template<typename T> inline vec<T, 4> wmgl_read(texture2d_array<T> t, int3 i, uint a, uint l) { return t.read(uint2(i.xy), a, l); }
template<typename T> inline vec<T, 4> wmgl_read(texture3d<T> t, int3 i, uint, uint l) { return t.read(uint3(i), l); }
inline float wmgl_read(depth2d<float> t, int3 i, uint, uint l) { return t.read(uint2(i.xy), l); }
inline float wmgl_read(depth2d_array<float> t, int3 i, uint a, uint l) { return t.read(uint2(i.xy), a, l); }
#if WMGL_BORDER_FRAGMENT
template<typename T> inline float wmgl_auto_lod(texture2d<T> t, sampler s, float4 c) { return t.calculate_unclamped_lod(s, c.xy); }
template<typename T> inline float wmgl_auto_lod(texture2d_array<T> t, sampler s, float4 c) { return t.calculate_unclamped_lod(s, c.xy); }
template<typename T> inline float wmgl_auto_lod(texture3d<T> t, sampler s, float4 c) { return t.calculate_unclamped_lod(s, c.xyz); }
inline float wmgl_auto_lod(depth2d<float> t, sampler s, float4 c) { return t.calculate_unclamped_lod(s, c.xy); }
inline float wmgl_auto_lod(depth2d_array<float> t, sampler s, float4 c) { return t.calculate_unclamped_lod(s, c.xy); }
#else
template<typename T> inline float wmgl_auto_lod(T, sampler, float4) { return 0.0; }
#endif
inline bool wmgl_integer(int) { return true; }
inline bool wmgl_integer(uint) { return true; }
inline bool wmgl_integer(float) { return false; }
inline float wmgl_compare(uint f, float ref, float texel) {
    switch (f) {
    case 0u: return 0.0;
    case 1u: return ref < texel ? 1.0 : 0.0;
    case 2u: return ref == texel ? 1.0 : 0.0;
    case 3u: return ref <= texel ? 1.0 : 0.0;
    case 4u: return ref > texel ? 1.0 : 0.0;
    case 5u: return ref != texel ? 1.0 : 0.0;
    case 6u: return ref >= texel ? 1.0 : 0.0;
    default: return 1.0;
    }
}
// A texel index after the axis' wrap mode; -1 outside a border axis.
inline int wmgl_wrap(int i, int size, uint mode) {
    switch (mode) {
    case 1u: return ((i % size) + size) % size;
    case 2u: { const int m = ((i % (2 * size)) + 2 * size) % (2 * size); return m < size ? m : 2 * size - 1 - m; }
    case 3u: return clamp(i, 0, size - 1);
    case 4u: return clamp(i < 0 ? -1 - i : i, 0, size - 1);
    case 5u: { const int m = i < 0 ? -1 - i : i; return m < size ? m : -1; }
    default: return i >= 0 && i < size ? i : -1;
    }
}
// MIRROR_CLAMP_EXT clamps the coordinate itself to [-1, 1]: linear filtering
// is at most half border there, and nearest filtering keeps the edge texel.
inline float4 wmgl_clamped(float4 c, float3 size, uint axes, bool linear) {
    if ((axes & 0x700u) == 0u) return c;
    for (uint a = 0u; a < uint(c.w); ++a)
        if (axes & (256u << a)) {
            const float limit = linear ? 1.0 : 1.0 - 0.5 / size[a];
            c[a] = clamp(c[a], -limit, limit);
        }
    return c;
}
// The fraction of the filter footprint inside the image along the border axes.
inline float wmgl_inside(float4 c, int3 o, float3 size, uint axes, bool linear, bool rect) {
    float w = 1.0;
    for (uint a = 0u; a < uint(c.w); ++a) {
        if (!(axes & (1u << a))) continue;
        float x = (rect ? c[a] : c[a] * size[a]) + float(o[a]);
        const float low = axes & (16u << a) ? -size[a] : 0.0;
        if (linear) {
            x -= 0.5;
            const float i0 = floor(x), f = x - i0;
            w *= (i0 >= low && i0 < size[a] ? 1.0 - f : 0.0) + (i0 + 1.0 >= low && i0 + 1.0 < size[a] ? f : 0.0);
        } else {
            const float i = floor(x);
            w *= i >= low && i < size[a] ? 1.0 : 0.0;
        }
    }
    return w;
}
// Linear filtering at one level from texel reads (taps outside a border axis
// take `border`). Compare: each texel compared with ref first.
template<typename T, typename V> inline V wmgl_linear(T t, float4 c, int3 o, uint layer, uint l, constant wmgl_bp& p, V border,
                                                    float ref) {
    const bool rect = (p.filter & 16u) != 0u;
    const float3 size = wmgl_size(t, l);
    const uint dims = uint(c.w);
    float3 x = (rect ? c.xyz : c.xyz * size) + float3(o) - 0.5;
    const float3 base = floor(x), a = x - base;
    const uint reduce = p.filter & 192u;
    V sum = V(0);
    bool first = true;
    for (uint corner = 0u; corner < (1u << dims); ++corner) {
        int3 i = int3(base);
        float weight = 1.0;
        bool inside = true;
        for (uint axis = 0u; axis < dims; ++axis) {
            const bool high = (corner >> axis) & 1u;
            i[axis] += high ? 1 : 0;
            weight *= high ? a[axis] : 1.0 - a[axis];
            const int wrapped = wmgl_wrap(i[axis], int(size[axis]), (p.wrap >> (4u * axis)) & 15u);
            inside = inside && wrapped >= 0;
            i[axis] = max(wrapped, 0);
        }
        if (dims < 2u) i.y = 0;
        if (dims < 3u) i.z = 0;
        V texel = border;
        if (inside) texel = V(wmgl_read(t, i, layer, l));
        if (reduce == 0u) sum += weight * texel;
        else if (weight > 0.0) sum = first ? texel : reduce == 64u ? min(sum, texel) : max(sum, texel), first = false;
    }
    return sum;
}
// Two levels' (or filters') results: blended, or their minimum or maximum.
template<typename V> inline V wmgl_levels(V a, V b, float f, constant wmgl_bp& p) {
    const uint reduce = p.filter & 192u;
    if (reduce == 0u || f <= 0.0) return mix(a, b, f);
    return reduce == 64u ? min(a, b) : max(a, b);
}
template<typename T> inline float wmgl_linear_compare(T t, float4 c, int3 o, uint layer, uint l, constant wmgl_bp& p,
                                                      float border, float ref) {
    const bool rect = (p.filter & 16u) != 0u;
    const float3 size = wmgl_size(t, l);
    const uint dims = uint(c.w);
    float3 x = (rect ? c.xyz : c.xyz * size) + float3(o) - 0.5;
    const float3 base = floor(x), a = x - base;
    float sum = 0.0;
    for (uint corner = 0u; corner < (1u << dims); ++corner) {
        int3 i = int3(base);
        float weight = 1.0;
        bool inside = true;
        for (uint axis = 0u; axis < dims; ++axis) {
            const bool high = (corner >> axis) & 1u;
            i[axis] += high ? 1 : 0;
            weight *= high ? a[axis] : 1.0 - a[axis];
            const int wrapped = wmgl_wrap(i[axis], int(size[axis]), (p.wrap >> (4u * axis)) & 15u);
            inside = inside && wrapped >= 0;
            i[axis] = max(wrapped, 0);
        }
        if (dims < 2u) i.y = 0;
        sum += weight * wmgl_compare(p.cmp, ref, inside ? float(wmgl_read(t, i, layer, l)) : border);
    }
    return sum;
}
// Nearest filtering at one level from a texel read (outside a border axis:
// `border`).
template<typename T, typename V> inline V wmgl_nearest(T t, float4 c, int3 o, uint layer, uint l, constant wmgl_bp& p,
                                                     V border) {
    const bool rect = (p.filter & 16u) != 0u;
    const float3 size = wmgl_size(t, l);
    const uint dims = uint(c.w);
    int3 i = int3(floor((rect ? c.xyz : c.xyz * size) + float3(o)));
    for (uint axis = 0u; axis < dims; ++axis) {
        const int wrapped = wmgl_wrap(i[axis], int(size[axis]), (p.wrap >> (4u * axis)) & 15u);
        if (wrapped < 0) return border;
        i[axis] = wrapped;
    }
    if (dims < 2u) i.y = 0;
    if (dims < 3u) i.z = 0;
    return V(wmgl_read(t, i, layer, l));
}
// Levels and filter (GL 4.6 section 8.14).
struct wmgl_lod_choice { uint l0, l1; float f; bool linear; };
template<typename T> inline wmgl_lod_choice wmgl_choose(T t, sampler s, float4 c, int lk, float la, float3 gx, float3 gy,
                                                      constant wmgl_bp& p) {
    const bool rect = (p.filter & 16u) != 0u;
    float lod = la;
    if (lk == 3) {
        const float3 size = rect ? float3(1.0) : wmgl_size(t, 0u);
        lod = log2(max(length(gx * size), length(gy * size)));
    } else if (lk != 1) {
        lod = wmgl_auto_lod(t, s, c) + (lk == 2 ? la : 0.0);
    }
    lod = clamp(lod + p.lodBias, p.minLod, p.maxLod);
    const uint top = rect ? 0u : t.get_num_mip_levels() - 1u;
    wmgl_lod_choice r = {0u, 0u, 0.0, false};
    if (lod <= 0.0) {
        r.linear = (p.filter & 1u) != 0u;
    } else {
        r.linear = (p.filter & 2u) != 0u;
        if (p.filter & 4u) {
            r.l0 = r.l1 = lod <= 0.5 ? 0u : min(uint(ceil(lod + 0.5)) - 1u, top);
        } else if (p.filter & 8u) {
            r.l0 = min(uint(floor(lod)), top);
            r.l1 = min(r.l0 + 1u, top);
            r.f = r.l0 == r.l1 ? 0.0 : fract(lod);
        }
    }
    return r;
}
template<typename T, typename C, typename B>
inline vec<B, 4> wmgl_border_sample(vec<B, 4> r, T t, sampler s, C cc, int3 o, int lk, float la, float3 gx, float3 gy, float,
                                    constant wmgl_bp& p, vec<B, 4> border) {
    float4 c = wmgl_uvw(t, cc);
    const bool rect = (p.filter & 16u) != 0u;
    const wmgl_lod_choice q = wmgl_choose(t, s, c, lk, la, gx, gy, p);
    c = wmgl_clamped(c, wmgl_size(t, q.l0), p.axes, q.linear);
    float w = wmgl_inside(c, o, wmgl_size(t, q.l0), p.axes, q.linear, rect);
    if (q.f > 0.0) w = mix(w, wmgl_inside(c, o, wmgl_size(t, q.l1), p.axes, q.linear, rect), q.f);
    const bool always = (p.filter & 32u) != 0u;
    if (w >= 1.0 && !always) return r;
    const uint layer = wmgl_layer_of(t, cc);
    if (always && (wmgl_integer(B(0)) || (!q.linear && q.f == 0.0)))  // one level, nearest
        return wmgl_nearest(t, c, o, layer, q.l0, p, border);
    if (!q.linear && q.f == 0.0) return border;
    if (wmgl_integer(B(0))) return w > 0.5 ? r : border;  // integer textures are never filtered
    if (!q.linear)  // NEAREST_MIPMAP_LINEAR: the nearest texels of two levels, blended
        return vec<B, 4>(wmgl_levels(wmgl_nearest(t, c, o, layer, q.l0, p, float4(border)),
                                     wmgl_nearest(t, c, o, layer, q.l1, p, float4(border)), q.f, p));
    float4 v = float4(wmgl_linear(t, c, o, layer, q.l0, p, float4(border), 0.0));
    if (q.f > 0.0) v = wmgl_levels(v, float4(wmgl_linear(t, c, o, layer, q.l1, p, float4(border), 0.0)), q.f, p);
    return vec<B, 4>(v);
}
// Shadow lookups: the comparison of the border's depth.
template<typename T, typename C>
inline float wmgl_border_sample(float r, T t, sampler s, C cc, int3 o, int lk, float la, float3 gx, float3 gy, float ref,
                                constant wmgl_bp& p, float4 border) {
    float4 c = wmgl_uvw(t, cc);
    const bool rect = (p.filter & 16u) != 0u;
    const wmgl_lod_choice q = wmgl_choose(t, s, c, lk, la, gx, gy, p);
    c = wmgl_clamped(c, wmgl_size(t, q.l0), p.axes, q.linear);
    float w = wmgl_inside(c, o, wmgl_size(t, q.l0), p.axes, q.linear, rect);
    if (q.f > 0.0) w = mix(w, wmgl_inside(c, o, wmgl_size(t, q.l1), p.axes, q.linear, rect), q.f);
    const bool always = (p.filter & 32u) != 0u;
    if (w >= 1.0 && !always) return r;
    const uint layer = wmgl_layer_of(t, cc);
    if (always && !q.linear && q.f == 0.0) return wmgl_compare(p.cmp, ref, wmgl_nearest(t, c, o, layer, q.l0, p, border.x));
    if (!q.linear && q.f == 0.0) return wmgl_compare(p.cmp, ref, border.x);
    if (!q.linear)
        return mix(wmgl_compare(p.cmp, ref, wmgl_nearest(t, c, o, layer, q.l0, p, border.x)),
                   wmgl_compare(p.cmp, ref, wmgl_nearest(t, c, o, layer, q.l1, p, border.x)), q.f);
    float v = wmgl_linear_compare(t, c, o, layer, q.l0, p, border.x, ref);
    if (q.f > 0.0) v = mix(v, wmgl_linear_compare(t, c, o, layer, q.l1, p, border.x, ref), q.f);
    return v;
}
// Gathers (level 0): the four texels i0j1, i1j1, i1j0, i0j0.
inline bool4 wmgl_gather_outside(float4 c, int3 o, float3 size, uint axes, bool rect) {
    c = wmgl_clamped(c, size, axes, true);
    const float2 x = (rect ? c.xy : c.xy * size.xy) + float2(o.xy) - 0.5;
    const float2 i0 = floor(x), i1 = i0 + 1.0;
    const float2 low = float2(axes & 16u ? -size.x : 0.0, axes & 32u ? -size.y : 0.0);
    const bool ox0 = (axes & 1u) && (i0.x < low.x || i0.x >= size.x), ox1 = (axes & 1u) && (i1.x < low.x || i1.x >= size.x);
    const bool oy0 = (axes & 2u) && (i0.y < low.y || i0.y >= size.y), oy1 = (axes & 2u) && (i1.y < low.y || i1.y >= size.y);
    return bool4(ox0 || oy1, ox1 || oy1, ox1 || oy0, ox0 || oy0);
}
template<typename T, typename C, typename B>
inline vec<B, 4> wmgl_border_gather(vec<B, 4> r, T t, C cc, int3 o, int k, float, constant wmgl_bp& p, vec<B, 4> border) {
    const bool4 out = wmgl_gather_outside(wmgl_uvw(t, cc), o, wmgl_size(t, 0u), p.axes, (p.filter & 16u) != 0u);
    return select(r, vec<B, 4>(border[clamp(k, 0, 3)]), out);
}
template<typename T, typename C>
inline float4 wmgl_border_gather(float4 r, T t, C cc, int3 o, int, float ref, constant wmgl_bp& p, float4 border, bool) {
    const bool4 out = wmgl_gather_outside(wmgl_uvw(t, cc), o, wmgl_size(t, 0u), p.axes, (p.filter & 16u) != 0u);
    return select(r, float4(wmgl_compare(p.cmp, ref, border.x)), out);
}
// ---- end of clamp-to-border emulation
)MSL";

const char* kSampleArgs = "(r, t, s, c, o, lk, la, gx, gy, d)";

std::string hexBits(uint32_t bits) {
    char text[16];
    std::snprintf(text, sizeof(text), "0x%08xu", bits);
    return text;
}

}  // namespace

void BorderMsl::renameMetalFunctionObjects() {
    // metal_functional's class templates and metal_type_traits's class, alias,
    // and variable templates (ambiguous with file-scope functions/structs under
    // "using namespace metal;").
    static const std::unordered_set<std::string_view> kNames = {
        // metal_functional
        "plus", "minus", "multiplies", "divides", "modulus", "negate", "equal_to", "not_equal_to", "greater", "less",
        "greater_equal", "less_equal", "logical_and", "logical_or", "logical_not", "bit_and", "bit_or", "bit_xor",
        "bit_not",
        // metal_type_traits
        "add_const", "add_const_t", "add_pointer", "add_pointer_t", "bool_constant", "common_type", "common_type_t",
        "conditional", "conditional_t", "conjunction", "conjunction_v", "decay", "decay_t", "disjunction",
        "disjunction_v", "enable_if", "enable_if_t", "false_type", "integral_constant", "is_abstract", "is_abstract_v",
        "is_arithmetic", "is_arithmetic_v", "is_array", "is_array_v", "is_class", "is_class_v", "is_const",
        "is_const_v", "is_constructible", "is_constructible_v", "is_convertible", "is_convertible_v",
        "is_default_constructible", "is_default_constructible_v", "is_device_coherent", "is_device_coherent_v",
        "is_enum", "is_enum_v", "is_floating_point", "is_floating_point_v", "is_function", "is_function_v",
        "is_integral", "is_integral_v", "is_lvalue_reference", "is_lvalue_reference_v", "is_metal_buffer",
        "is_metal_buffer_pointee", "is_metal_buffer_pointee_v", "is_metal_buffer_v", "is_nothrow_constructible",
        "is_nothrow_constructible_v", "is_pointer", "is_pointer_v", "is_same", "is_same_v", "is_scalar", "is_scalar_v",
        "is_signed", "is_signed_v", "is_unsigned", "is_unsigned_v", "is_vector", "is_vector_v", "is_volatile",
        "is_volatile_v", "make_scalar", "make_scalar_t", "make_signed", "make_signed_t", "make_unsigned",
        "make_unsigned_t", "negation", "negation_v", "remove_addrspace", "remove_addrspace_t", "remove_coherent",
        "remove_coherent_t", "remove_const", "remove_const_t", "remove_cv", "remove_cv_t", "remove_extent",
        "remove_extent_t", "remove_pointer", "remove_pointer_t", "remove_qualifiers", "remove_qualifiers_t",
        "remove_reference", "remove_reference_t", "remove_volatile", "remove_volatile_t", "true_type", "type_identity",
        "type_identity_t", "underlying_type", "underlying_type_t", "vec_elements", "vec_elements_v", "void_t",
    };
    auto rename = [](std::string& alias) {
        // glslang names functions with their signature ("plus(").
        const std::string_view base = std::string_view(alias).substr(0, alias.find('('));
        if (kNames.count(base)) alias = std::string(base) + "0";
    };
    ir.for_each_typed_id<spirv_cross::SPIRFunction>([&](uint32_t self, spirv_cross::SPIRFunction&) {
        if (spirv_cross::Meta* meta = ir.find_meta(self)) rename(meta->decoration.alias);
    });
    ir.for_each_typed_id<spirv_cross::SPIRType>([&](uint32_t self, spirv_cross::SPIRType&) {
        if (spirv_cross::Meta* meta = ir.find_meta(self)) rename(meta->decoration.alias);
    });
}

std::string BorderMsl::to_texture_op(const spirv_cross::Instruction& i, bool sparse, bool* forward,
                                     spirv_cross::SmallVector<uint32_t>& inherited_expressions) {
    std::string expr = CompilerMSL::to_texture_op(i, sparse, forward, inherited_expressions);
    const uint32_t* ops = stream(i);
    // Apple GPUs take gradientcube's gradients wrongly on some faces (+Z with
    // an x gradient samples level 0): textureGrad on cube maps samples the
    // level of the gradients projected onto the face instead (GL 4.6 section
    // 8.13, isotropically).
    if (const size_t g = expr.find("gradientcube(");
        g != std::string::npos && static_cast<spv::Op>(i.op) == spv::OpImageSampleExplicitLod && i.length >= 7) {
        const uint32_t mask = ops[4];
        if ((mask & spv::ImageOperandsGradMask) && !(mask & (spv::ImageOperandsBiasMask | spv::ImageOperandsLodMask))) {
            const std::string args = to_expression(ops[5]) + ", " + to_expression(ops[6]) + ")";
            if (expr.compare(g + 13, args.size(), args) == 0) {
                const std::string p = to_enclosed_expression(ops[3]) + ".xyz";
                expr.replace(g, 13 + args.size(),
                             "level(wmgl_cube_lod(" + p + ", " + args.substr(0, args.size() - 1) + ", float(" +
                                 to_expression(ops[2]) + ".get_width())))");
            }
        }
    }
    if (sparse) return expr;
    bool gather = false, dref = false, proj = false;
    switch (static_cast<spv::Op>(i.op)) {
    case spv::OpImageSampleImplicitLod: case spv::OpImageSampleExplicitLod: break;
    case spv::OpImageSampleDrefImplicitLod: case spv::OpImageSampleDrefExplicitLod: dref = true; break;
    case spv::OpImageSampleProjImplicitLod: case spv::OpImageSampleProjExplicitLod: proj = true; break;
    case spv::OpImageSampleProjDrefImplicitLod: case spv::OpImageSampleProjDrefExplicitLod: proj = dref = true; break;
    case spv::OpImageGather: gather = true; break;
    case spv::OpImageDrefGather: gather = dref = true; break;
    default: return expr;
    }
    const uint32_t img = ops[2], coord = ops[3];
    const spirv_cross::SPIRVariable* var = maybe_get_backing_variable(img);
    if (!var) return expr;
    auto slot = textureSlots.find(var->self);
    if (slot == textureSlots.end() && var->basevariable) slot = textureSlots.find(var->basevariable);
    if (slot == textureSlots.end()) return expr;
    const spirv_cross::SPIRType& type = expression_type(img);
    const spv::Dim dim = type.image.dim;
    if (type.image.ms || (dim != spv::Dim1D && dim != spv::Dim2D && dim != spv::Dim3D && dim != spv::DimRect)) return expr;
    uint32_t at = 4, drefId = 0, componentId = 0;
    if (dref) drefId = ops[at++];
    else if (gather) componentId = ops[at++];
    const uint32_t mask = at < i.length ? ops[at++] : 0;
    uint32_t bias = 0, lod = 0, gradX = 0, gradY = 0, offset = 0;
    if (mask & spv::ImageOperandsBiasMask) bias = ops[at++];
    if (mask & spv::ImageOperandsLodMask) lod = ops[at++];
    if (mask & spv::ImageOperandsGradMask) {
        gradX = ops[at++];
        gradY = ops[at++];
    }
    if (mask & spv::ImageOperandsConstOffsetMask) offset = ops[at++];
    if (mask & spv::ImageOperandsOffsetMask) offset = ops[at++];
    if (mask & spv::ImageOperandsConstOffsetsMask) return expr;  // textureGatherOffsets: not emulated
    // The coordinates the image takes (an array's layer last): a depth
    // comparison's coordinates may carry the reference too.
    static const char* const kComponents[] = {"x", "y", "z", "w"};
    static const char* const kPrefix[] = {"", ".x", ".xy", ".xyz", ".xyzw"};
    const uint32_t size = expression_type(coord).vecsize;
    const uint32_t n = (dim == spv::Dim1D ? 1 : dim == spv::Dim3D ? 3 : 2) + (type.image.arrayed ? 1 : 0);
    std::string c = to_enclosed_expression(coord), q;
    if (proj) {
        if (size <= n || type.image.arrayed) return expr;
        q = c + "." + kComponents[size - 1];
        c = "(" + c + kPrefix[n] + " / " + q + ")";
    } else if (size > n) {
        c += kPrefix[n];
    }
    const std::string slotText = std::to_string(slot->second);
    if (drefId)
        if (const std::string clamped = clampedReference(expr, to_expression(drefId)); !clamped.empty())
            expr = "wmgl_bcr_" + slotText + "(" + expr + ", " + clamped + ")";
    const std::string tex = to_expression(img), sampler = to_sampler_expression(img);
    const std::string off = offset ? to_expression(offset) : "0";
    // A projective comparison divides the reference by q too.
    const std::string ref = !drefId ? "0.0" : proj ? "(" + to_enclosed_expression(drefId) + " / " + q + ")" : to_expression(drefId);
    if (gather)
        return "wmgl_bcg_" + slotText + "(" + expr + ", " + tex + ", " + sampler + ", " + c + ", " + off + ", " +
               (componentId ? to_expression(componentId) : "0") + ", " + ref + ")";
    const char* kind = lod ? "1" : bias ? "2" : gradX ? "3" : "0";
    const std::string la = lod ? to_expression(lod) : bias ? to_expression(bias) : "0.0";
    const std::string gx = gradX ? to_expression(gradX) : "0", gy = gradY ? to_expression(gradY) : "0";
    return "wmgl_bcs_" + slotText + "(" + expr + ", " + tex + ", " + sampler + ", " + c + ", " + off + ", " + kind + ", " + la +
           ", " + gx + ", " + gy + ", " + ref + ")";
}

uint64_t BorderMsl::sharedMemoryBytes() {
    using spirv_cross::SPIRType;
    const std::function<uint64_t(const SPIRType&, bool)> bytes = [&](const SPIRType& type, bool packed) -> uint64_t {
        uint64_t elements = 1;
        for (size_t i = 0; i < type.array.size(); ++i) elements *= type.array_size_literal[i] ? std::max(1u, type.array[i]) : 1;
        if (type.basetype == SPIRType::Struct) {
            uint64_t sum = 0;
            for (const spirv_cross::TypeID& member : type.member_types) sum += (bytes(get<SPIRType>(member), false) + 31) / 32 * 32;
            return elements * sum;
        }
        const uint64_t scalar = std::max<uint64_t>(4, type.width / 8);
        const uint64_t rows = type.vecsize == 3 && !packed ? 4 : type.vecsize;
        return elements * rows * std::max(1u, type.columns) * scalar;
    };
    uint64_t plain = 0, withPacking = 0;
    ir.for_each_typed_id<spirv_cross::SPIRVariable>([&](uint32_t, spirv_cross::SPIRVariable& var) {
        if (var.storage != spv::StorageClassWorkgroup) return;
        const SPIRType& type = get<SPIRType>(get<SPIRType>(var.basetype).parent_type ? get<SPIRType>(var.basetype).parent_type
                                                                                       : var.basetype);
        const bool packable = type.basetype != SPIRType::Struct && !type.array.empty() && type.vecsize == 3 &&
                              type.columns == 1 && type.width == 32;
        plain += (bytes(type, false) + 31) / 32 * 32;
        withPacking += (bytes(type, packable) + 31) / 32 * 32;
    });
    return plain > 32768 ? withPacking : plain;
}

bool sharedVariablesToBuffer(std::string& msl, uint64_t groupBytes, uint32_t slot) {
    const size_t mainAt = msl.find("kernel void main0(");
    if (mainAt == std::string::npos) return false;
    // The shared variables: threadgroup declarations at the top of main0.
    static const std::regex declaration("\\n    threadgroup ([^;=\\n]+?) (\\w+)((?:\\[\\w+\\])*);");
    struct Variable { std::string type, name, dims; };
    std::vector<Variable> variables;
    std::string body = msl.substr(mainAt), rewritten;
    size_t last = 0;
    for (std::sregex_iterator it(body.begin(), body.end(), declaration), end; it != end; ++it) {
        const std::smatch& m = *it;
        variables.push_back({m[1], m[2], m[3]});
        rewritten += body.substr(last, static_cast<size_t>(m.position()) - last);
        const Variable& v = variables.back();
        rewritten += "\n    device " + v.type + (v.dims.empty() ? "& " + v.name : " (&" + v.name + ")" + v.dims) + " = wmgl_shared." + v.name + ";";
        last = static_cast<size_t>(m.position() + m.length());
    }
    if (variables.empty()) return false;
    rewritten += body.substr(last);
    // main0 takes the buffer and its work group's place in the dispatch.
    const size_t open = rewritten.find("\n{\n");
    if (open == std::string::npos || open == 0 || rewritten[open - 1] != ')') return false;
    std::string group = "wmgl_SharedGroup";
    static const std::regex groupArgument("(\\w+) \\[\\[threadgroup_position_in_grid\\]\\]");
    std::smatch found;
    const std::string signature = rewritten.substr(0, open);
    std::string arguments = ", device uint* wmgl_SharedBuffer [[buffer(" + std::to_string(slot) + ")]]";
    if (std::regex_search(signature, found, groupArgument)) group = found[1];
    else arguments += ", uint3 wmgl_SharedGroup [[threadgroup_position_in_grid]]";
    const std::string bytes = std::to_string(groupBytes);
    const std::string locate =
        "    const ulong wmgl_shared_group = (ulong(" + group + ".z) * wmgl_SharedBuffer[1] + " + group +
        ".y) * wmgl_SharedBuffer[0] + " + group + ".x;\n"
        "    device wmgl_SharedVariables& wmgl_shared = *(device wmgl_SharedVariables*)((device uchar*)wmgl_SharedBuffer + " +
        std::to_string(kSharedMemoryHeader) + " + wmgl_shared_group * " + bytes + "ul);\n";
    rewritten.insert(open + 3, locate);
    rewritten.insert(open - 1, arguments);
    std::string block = "struct wmgl_SharedVariables\n{\n";
    for (const Variable& v : variables) block += "    " + v.type + " " + v.name + v.dims + ";\n";
    block += "};\nstatic_assert(sizeof(wmgl_SharedVariables) <= " + bytes + ", \"shared variables\");\n\n";
    // The functions that take the variables, and the atomics on them, name
    // the address space; SPIRV-Cross's own templates (before the first
    // function or structure that does) keep theirs.
    std::string head = msl.substr(0, mainAt);
    size_t from = 0;
    if (const size_t array = head.find("struct spvUnsafeArray"); array != std::string::npos)
        if (const size_t close = head.find("\n};\n", array); close != std::string::npos) from = close;
    static const std::regex space("\\bthreadgroup (?=[\\w(])");
    head = head.substr(0, from) + std::regex_replace(head.substr(from), space, "device ");
    rewritten = std::regex_replace(rewritten, space, "device ");
    msl = head + block + rewritten;
    // barrier() orders the shared variables' accesses: device memory now.
    static const std::regex barrier("threadgroup_barrier\\(mem_flags::mem_threadgroup\\)");
    msl = std::regex_replace(msl, barrier, "threadgroup_barrier(mem_flags::mem_device)");
    return true;
}

void addDefaultBorderMacros(std::string& msl) {
    if (msl.find("wmgl_normalize(") != std::string::npos) {
        // GLSL's normalize(). Normalizing a zero vector is undefined in GLSL
        // and NaN with Metal's fast::normalize (0 * rsqrt(0)); shaders written
        // against desktop drivers get away with it: Soft Voxels Lite's sky
        // light, pow(normalize(vec3(0.0)), ...) scaled by zero, came out NaN
        // and its sky black. A zero vector stays zero here.
        static const char* const kNormalize =
            "\ntemplate<typename T>\n"
            "static inline __attribute__((always_inline)) T wmgl_normalize(T v)\n"
            "{\n"
            "    const auto d = dot(v, v);\n"
            "    return d > 0 ? T(v * rsqrt(d)) : T(0);\n"
            "}\n";
        const std::string anchor = "using namespace metal;\n";
        const size_t at = msl.find(anchor);
        msl.insert(at == std::string::npos ? 0 : at + anchor.size(), kNormalize);
    }
    if (msl.find("spvBindlessTexture<") != std::string::npos) {
        // GL_ARB_bindless_texture (spirv_passes.h lowerBindlessHandles): the
        // handle heap holds a texture and a sampler resource ID per handle.
        static const char* const kBindless =
            "\ntemplate<typename T> struct spvBindlessEntry { T texture; sampler smp; };\n"
            "template<typename T, typename H>\n"
            "static inline __attribute__((always_inline)) T spvBindlessTexture(const device H& heap, uint index)\n"
            "{\n"
            "    return reinterpret_cast<const device spvBindlessEntry<T>*>(&heap)[index].texture;\n"
            "}\n"
            "template<typename H>\n"
            "static inline __attribute__((always_inline)) sampler spvBindlessSampler(const device H& heap, uint index)\n"
            "{\n"
            "    return reinterpret_cast<const device spvBindlessEntry<texture2d<float>>*>(&heap)[index].smp;\n"
            "}\n";
        const std::string anchor = "using namespace metal;\n";
        const size_t at = msl.find(anchor);
        msl.insert(at == std::string::npos ? 0 : at + anchor.size(), kBindless);
    }
    if (msl.find("wmgl_cube_lod(") != std::string::npos) {
        // The level of cube-map gradients (BorderMsl::to_texture_op): the
        // derivatives of the face coordinates (sc / |ma|, tc / |ma|).
        static const char* const kCubeLod =
            "\nstatic inline float wmgl_cube_lod(float3 p, float3 dx, float3 dy, float size) {\n"
            "    const float3 a = abs(p);\n"
            "    const bool xm = a.x >= a.y && a.x >= a.z, ym = !xm && a.y >= a.z;\n"
            "    const float3 q = xm ? p.zyx : ym ? p.xzy : p;\n"
            "    const float3 qx = xm ? dx.zyx : ym ? dx.xzy : dx, qy = xm ? dy.zyx : ym ? dy.xzy : dy;\n"
            "    const float2 ux = (qx.xy * q.z - q.xy * qx.z) / (q.z * q.z), uy = (qy.xy * q.z - q.xy * qy.z) / (q.z * q.z);\n"
            "    return log2(max(length(ux), length(uy)) * 0.5 * size);\n"
            "}\n";
        const std::string anchor = "using namespace metal;\n";
        const size_t at = msl.find(anchor);
        msl.insert(at == std::string::npos ? 0 : at + anchor.size(), kCubeLod);
    }
    std::set<std::string> names;
    for (const char* prefix : {"wmgl_bcs_", "wmgl_bcg_", "wmgl_bcr_"})
        for (size_t at = msl.find(prefix); at != std::string::npos; at = msl.find(prefix, at + 1)) {
            size_t end = at + std::strlen(prefix);
            while (end < msl.size() && msl[end] >= '0' && msl[end] <= '9') ++end;
            if (end < msl.size() && msl[end] == '(') names.insert(msl.substr(at, end - at));
        }
    if (names.empty()) return;
    std::string defines = "\n// Clamp-to-border emulation off (core/shader/border.h).\n";
    for (const std::string& name : names) defines += "#define " + name + "(r, ...) (r)\n";
    const std::string anchor = "using namespace metal;\n";
    const size_t at = msl.find(anchor);
    if (at == std::string::npos) msl.insert(0, defines);
    else msl.insert(at + anchor.size(), defines);
}

std::string borderDefinitions(const std::vector<BorderSlot>& slots, bool fragment) {
    std::string out = fragment ? "#define WMGL_BORDER_FRAGMENT 1\n" : "#define WMGL_BORDER_FRAGMENT 0\n";
    for (const BorderSlot& s : slots) {
        const std::string n = std::to_string(s.texture);
        const uint32_t filter = (s.magLinear ? 1u : 0u) | (s.minLinear ? 2u : 0u) | (s.mip == 1 ? 4u : s.mip == 2 ? 8u : 0u) |
                                (s.rect ? 16u : 0u) | (s.always ? 32u : 0u) | (s.reduction == 1 ? 64u : s.reduction == 2 ? 128u : 0u);
        char params[192];
        std::snprintf(params, sizeof(params), "{%uu, %uu, %uu, %uu, %.9g, %.9g, %.9g}", s.axes, filter, s.wrap,
                      s.compare ? s.compare - 0x0200u : 8u, s.minLod, s.maxLod, s.lodBias);
        const std::string p(params);
        const std::string type = s.kind == 'i' ? "int4" : s.kind == 'u' ? "uint4" : "float4";
        const std::string element = s.kind == 'i' ? "int" : s.kind == 'u' ? "uint" : "float";
        std::string border = type + "(";
        for (int k = 0; k < 4; ++k)
            border += (k ? ", " : "") + std::string("as_type<") + element + ">(" + hexBits(s.border[k]) + ")";
        border += ")";
        if (s.clampReference) out += "#define wmgl_bcr_" + n + "(r, rc) (rc)\n";
        if (!s.emulate) continue;
        const std::string d = s.clampReference ? "saturate(d)" : "d";
        out += "constant wmgl_bp wmgl_bp_" + n + " = " + p + ";\n";
        out += "#define wmgl_bcs_" + n + kSampleArgs + " wmgl_border_sample(r, t, s, c, wmgl_off(o), lk, la, wmgl_f3(gx), "
               "wmgl_f3(gy), " + d + ", wmgl_bp_" + n + ", " + border + ")\n";
        out += "#define wmgl_bcg_" + n + "(r, t, s, c, o, k, d) wmgl_border_gather(r, t, c, wmgl_off(o), k, " + d + ", wmgl_bp_" +
               n + ", " + border + (s.compare ? ", true" : "") + ")\n";
    }
    return out;
}

std::string mslWithBorders(const std::string& msl, const std::string& definitions) {
    std::string out = msl;
    // Drop the default definitions of the macros the variant defines.
    for (size_t at = definitions.find("#define wmgl_bc"); at != std::string::npos;
         at = definitions.find("#define wmgl_bc", at + 1)) {
        const size_t open = definitions.find('(', at);
        const std::string name = definitions.substr(at + 8, open - at - 8);
        const std::string line = "#define " + name + "(r, ...) (r)\n";
        if (const size_t found = out.find(line); found != std::string::npos) out.erase(found, line.size());
    }
    const std::string anchor = "using namespace metal;\n";
    const size_t at = out.find(anchor);
    const std::string text = std::string(kLibrary).insert(0, definitions.substr(0, definitions.find('\n') + 1)) +
                             definitions.substr(definitions.find('\n') + 1);
    if (at == std::string::npos) out.insert(0, text);
    else out.insert(at + anchor.size(), text);
    return out;
}

namespace {
std::mutex variantsMutex;
std::map<std::string, uint16_t> variantIds;
std::vector<std::string> variants;
}  // namespace

uint16_t borderVariantId(const std::string& definitions) {
    std::lock_guard<std::mutex> lock(variantsMutex);
    if (auto it = variantIds.find(definitions); it != variantIds.end()) return it->second;
    if (variants.size() >= 0xfffe) return 0;  // past 65534 distinct borders: emulation off
    variants.push_back(definitions);
    const uint16_t id = static_cast<uint16_t>(variants.size());
    variantIds.emplace(definitions, id);
    return id;
}

uint16_t borderVariantIdFor(const std::vector<BorderSlot>& slots, bool fragment) {
    // The slots' fields, packed (BorderSlot has padding), and the stage.
    std::string key(1, fragment ? 'f' : 'v');
    key.reserve(1 + slots.size() * 64);
    const auto put = [&key](const auto& field) { key.append(reinterpret_cast<const char*>(&field), sizeof(field)); };
    for (const BorderSlot& s : slots) {
        put(s.texture), put(s.kind), put(s.axes), put(s.wrap), put(s.magLinear), put(s.minLinear), put(s.mip), put(s.rect), put(s.reduction);
        put(s.minLod), put(s.maxLod), put(s.lodBias), put(s.compare), put(s.always), put(s.border), put(s.emulate);
        put(s.clampReference);
    }
    static std::mutex mutex;
    static std::unordered_map<std::string, uint16_t> ids;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (auto it = ids.find(key); it != ids.end()) return it->second;
    }
    const uint16_t id = borderVariantId(borderDefinitions(slots, fragment));
    std::lock_guard<std::mutex> lock(mutex);
    if (ids.size() < 0x10000) ids.emplace(std::move(key), id);
    return id;
}

std::string borderVariantDefinitions(uint16_t id) {
    std::lock_guard<std::mutex> lock(variantsMutex);
    return id && id <= variants.size() ? variants[id - 1] : std::string();
}

}  // namespace wmgl::shader
