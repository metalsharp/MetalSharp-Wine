#include "core/format/bc_transcode.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace wmgl {

namespace {

// Integer division rounded to nearest (non-negative operands).
int divRound(int num, int den) { return (2 * num + den) / (2 * den); }

// ------------------------------------------------------------------ S3TC

// A BC1 colour block's four RGBA8 palette entries, as decodeS3tc's values
// rounded: the endpoints 5:6:5, the two between them a third apart (four
// colours) or one halfway and transparent black (three).
void bc1Palette(const uint8_t* in, bool fourColors, uint8_t palette[4][4]) {
    const int c0 = in[0] | in[1] << 8, c1 = in[2] | in[3] << 8;
    const int e[2][3] = {{(c0 >> 11) & 31, (c0 >> 5) & 63, c0 & 31}, {(c1 >> 11) & 31, (c1 >> 5) & 63, c1 & 31}};
    const int max[3] = {31, 63, 31};
    const bool four = fourColors || c0 > c1;
    for (int k = 0; k < 3; ++k) {
        const int a = e[0][k], b = e[1][k], m = max[k];
        palette[0][k] = static_cast<uint8_t>(divRound(a * 255, m));
        palette[1][k] = static_cast<uint8_t>(divRound(b * 255, m));
        if (four) {
            palette[2][k] = static_cast<uint8_t>(divRound((2 * a + b) * 255, 3 * m));
            palette[3][k] = static_cast<uint8_t>(divRound((a + 2 * b) * 255, 3 * m));
        } else {
            palette[2][k] = static_cast<uint8_t>(divRound((a + b) * 255, 2 * m));
            palette[3][k] = 0;
        }
    }
    palette[0][3] = palette[1][3] = palette[2][3] = 255;
    palette[3][3] = four ? 255 : 0;
}

// A BC4 block's eight values (unorm 0..255, or snorm -127..127 in int8).
void bc4Palette(const uint8_t* in, bool snorm, int palette[8]) {
    const int r0 = snorm ? std::max(-127, static_cast<int>(static_cast<int8_t>(in[0]))) : in[0];
    const int r1 = snorm ? std::max(-127, static_cast<int>(static_cast<int8_t>(in[1]))) : in[1];
    palette[0] = r0;
    palette[1] = r1;
    auto mix = [](int a, int b, int wa, int wb, int den) {
        return static_cast<int>(std::lround(static_cast<double>(wa * a + wb * b) / den));
    };
    if (r0 > r1) {
        for (int k = 1; k <= 6; ++k) palette[k + 1] = mix(r0, r1, 7 - k, k, 7);
    } else {
        for (int k = 1; k <= 4; ++k) palette[k + 1] = mix(r0, r1, 5 - k, k, 5);
        palette[6] = snorm ? -127 : 0;
        palette[7] = snorm ? 127 : 255;
    }
}

uint64_t bc4Indices(const uint8_t* in) {
    uint64_t bits = 0;
    for (int b = 0; b < 6; ++b) bits |= static_cast<uint64_t>(in[2 + b]) << (8 * b);
    return bits;
}

// ------------------------------------------------------------------ ASTC

// An ASTC block as two 64-bit halves (bit 0 is the lowest of byte 0).
struct AstcBlock {
    uint64_t lo = 0, hi = 0;
    void put(int at, uint32_t value, int bits) {
        const uint64_t v = value;
        if (at >= 64) {
            hi |= v << (at - 64);
        } else {
            lo |= v << at;
            if (at + bits > 64) hi |= v >> (64 - at);
        }
    }
    // The weight stream runs down from bit 127: stream bit i is block bit 127 - i.
    void putReversed(int at, uint32_t value, int bits) {
        put(128 - at - bits, __builtin_bitreverse32(value) >> (32 - bits), bits);
    }
    void write(uint8_t* out) const {
        std::memcpy(out, &lo, 8);  // little-endian hosts (arm64, x86_64)
        std::memcpy(out + 8, &hi, 8);
    }
};

// Block mode of a 4x4 weight grid (the layout W = B + 4, H = A + 2, with
// B = 0 and A = 2) with weight range `range` (R: 3 for 3 levels, 4 for 4, 7
// for 8, all with H = 0) and, with `dual`, two weight planes.
uint32_t blockMode(int range, bool dual) {
    const uint32_t r0 = range & 1, r1 = (range >> 1) & 1, r2 = (range >> 2) & 1;
    return r1 | r2 << 1 | r0 << 4 | 2u << 5 | (dual ? 1u << 10 : 0u);
}

// The 8-bit encoding T of five trits (ASTC's integer sequence encoding):
// the smallest T decoding to them, so a short last group leaves its unused
// high bits 0.
const std::array<uint8_t, 243>& tritEncodings() {
    static const std::array<uint8_t, 243> table = [] {
        std::array<uint8_t, 243> out{};
        std::array<bool, 243> seen{};
        for (int t = 255; t >= 0; --t) {
            auto bit = [&](int i) { return (t >> i) & 1; };
            int c, t3, t4;
            if (((t >> 2) & 7) == 7) {
                c = ((t >> 5) & 7) << 2 | (t & 3);
                t4 = 2;
                t3 = 2;
            } else {
                c = t & 31;
                if (((t >> 5) & 3) == 3) {
                    t4 = 2;
                    t3 = bit(7);
                } else {
                    t4 = bit(7);
                    t3 = (t >> 5) & 3;
                }
            }
            int t0, t1, t2;
            const int c0 = c & 1, c1 = (c >> 1) & 1, c2 = (c >> 2) & 1, c3 = (c >> 3) & 1, c4 = (c >> 4) & 1;
            if ((c & 3) == 3) {
                t2 = 2;
                t1 = c4;
                t0 = c3 << 1 | (c2 & ~c3 & 1);
            } else if (((c >> 2) & 3) == 3) {
                t2 = 2;
                t1 = 2;
                t0 = c & 3;
            } else {
                t2 = c4;
                t1 = (c >> 2) & 3;
                t0 = c1 << 1 | (c0 & ~c1 & 1);
            }
            if (t0 > 2 || t1 > 2 || t3 > 2) continue;
            const int index = t0 + 3 * (t1 + 3 * (t2 + 3 * (t3 + 3 * t4)));
            out[index] = static_cast<uint8_t>(t);  // descending: the smallest T wins
            seen[index] = true;
        }
        return out;
    }();
    return table;
}

// Writes `count` trits as the weight stream: ceil(8 * count / 5) bits.
int putTritWeights(AstcBlock& block, const int* trits, int count) {
    const auto& table = tritEncodings();
    int at = 0;
    for (int first = 0; first < count; first += 5) {
        int group[5] = {};
        const int n = std::min(5, count - first);
        for (int i = 0; i < n; ++i) group[i] = trits[first + i];
        const uint8_t t = table[group[0] + 3 * (group[1] + 3 * (group[2] + 3 * (group[3] + 3 * group[4])))];
        const int bits = (8 * n + 4) / 5;
        block.putReversed(at, t, bits);
        at += bits;
    }
    return at;
}

uint8_t expand5(int v) { return static_cast<uint8_t>(v << 3 | v >> 2); }
uint8_t expand6(int v) { return static_cast<uint8_t>(v << 2 | v >> 4); }

// The 7-bit endpoint value whose unquantized value (bit replication) is
// nearest `v`.
int quantize7(int v) {
    static const std::array<uint8_t, 256> table = [] {
        std::array<uint8_t, 256> out{};
        for (int value = 0; value < 256; ++value) {
            int best = 0, bestError = 1 << 20;
            for (int q = 0; q < 128; ++q) {
                const int error = std::abs((q << 1 | q >> 6) - value);
                if (error < bestError) {
                    bestError = error;
                    best = q;
                }
            }
            out[static_cast<size_t>(value)] = static_cast<uint8_t>(best);
        }
        return out;
    }();
    return table[static_cast<size_t>(v)];
}

// Colour endpoints e0 and e1 (RGB, 0..255). ASTC decodes a direct-colour
// block whose second endpoint sums lower than its first with the endpoints
// swapped and blue contracted, so such endpoints are swapped here and the
// caller inverts its weights.
bool needsSwap(const int e0[3], const int e1[3]) { return e1[0] + e1[1] + e1[2] < e0[0] + e0[1] + e0[2]; }

// Four-colour BC1, or three-colour without its fourth entry: RGB direct
// (CEM 8), 8-bit endpoints, weights in 4 (2 bits) or 3 (trits) levels.
void astcLine(const int e0in[3], const int e1in[3], const int (&weights)[16], int levels, uint8_t* out) {
    int e0[3], e1[3], w[16];
    std::copy(e0in, e0in + 3, e0);
    std::copy(e1in, e1in + 3, e1);
    std::copy(weights, weights + 16, w);
    if (needsSwap(e0, e1)) {
        std::swap(e0, e1);
        for (int& v : w) v = levels - 1 - v;
    }
    AstcBlock block;
    const int range = levels == 3 ? 3 : levels == 4 ? 4 : 7;
    block.put(0, blockMode(range, false), 11);
    block.put(13, 8, 4);  // CEM 8: LDR RGB direct
    for (int c = 0; c < 3; ++c) {
        block.put(17 + 16 * c, static_cast<uint32_t>(e0[c]), 8);
        block.put(17 + 16 * c + 8, static_cast<uint32_t>(e1[c]), 8);
    }
    if (levels == 3) {
        putTritWeights(block, w, 16);
    } else {
        const int bits = levels == 4 ? 2 : 3;
        for (int i = 0; i < 16; ++i) block.putReversed(bits * i, static_cast<uint32_t>(w[i]), bits);
    }
    block.write(out);
}

// Three-colour BC1 with transparent texels: RGBA direct (CEM 12), two weight
// planes (colour, and alpha: CCS 3), trits, 7-bit endpoints (what fits).
void astcPunchthrough(const int e0in[3], const int e1in[3], const int (&colorWeights)[16], const int (&alphaWeights)[16],
                      uint8_t* out) {
    int q0[4], q1[4];
    for (int c = 0; c < 3; ++c) {
        q0[c] = quantize7(e0in[c]);
        q1[c] = quantize7(e1in[c]);
    }
    q0[3] = 127;  // alpha 255 at weight 0
    q1[3] = 0;    // alpha 0 at weight 2
    int u0[3], u1[3];
    for (int c = 0; c < 3; ++c) {
        u0[c] = q0[c] << 1 | q0[c] >> 6;
        u1[c] = q1[c] << 1 | q1[c] >> 6;
    }
    int trits[32];
    const bool swap = needsSwap(u0, u1);
    if (swap) std::swap(q0, q1);
    for (int i = 0; i < 16; ++i) {
        trits[2 * i] = swap ? 2 - colorWeights[i] : colorWeights[i];
        trits[2 * i + 1] = swap ? 2 - alphaWeights[i] : alphaWeights[i];
    }
    AstcBlock block;
    block.put(0, blockMode(3, true), 11);
    block.put(13, 12, 4);  // CEM 12: LDR RGBA direct
    for (int c = 0; c < 4; ++c) {
        block.put(17 + 14 * c, static_cast<uint32_t>(q0[c]), 7);
        block.put(17 + 14 * c + 7, static_cast<uint32_t>(q1[c]), 7);
    }
    const int weightBits = putTritWeights(block, trits, 32);
    block.put(128 - weightBits - 2, 3, 2);  // the second plane is alpha
    block.write(out);
}

// ASTC endpoint values stored as a trit and `bits` low bits (48 levels with
// 4 bits, 192 with 6): what each code decodes to, and the code nearest each
// 8-bit value.
struct TritQuant {
    int bits = 0;
    uint8_t value[3][64] = {};
    uint8_t trit[256] = {}, low[256] = {};
    TritQuant(int bitCount, int c) : bits(bitCount) {
        for (int d = 0; d < 3; ++d)
            for (int m = 0; m < 1 << bits; ++m) {
                auto bit = [&](int i) { return (m >> i) & 1; };
                const int a = bit(0) ? 0x1FF : 0;
                const int b = bits == 4 ? bit(3) << 8 | bit(2) << 7 | bit(1) << 6 | bit(3) << 2 | bit(2) << 1 | bit(1)
                                        : bit(5) << 8 | bit(4) << 7 | bit(3) << 6 | bit(2) << 5 | bit(1) << 4 | bit(5);
                const int t = (d * c + b) ^ a;
                value[d][m] = static_cast<uint8_t>((a & 0x80) | (t >> 2));
            }
        for (int v = 0; v < 256; ++v) {
            int best = 1 << 20;
            for (int d = 0; d < 3; ++d)
                for (int m = 0; m < 1 << bits; ++m)
                    if (const int error = std::abs(value[d][m] - v); error < best) {
                        best = error;
                        trit[v] = static_cast<uint8_t>(d);
                        low[v] = static_cast<uint8_t>(m);
                    }
        }
    }
    int nearest(int v) const { return value[trit[v]][low[v]]; }
};

// Writes eight endpoint values (each the 8-bit value a TritQuant code decodes
// to) from bit 17: per value its low bits, with the bits of the group of
// five's trit encoding between them.
void putTritEndpoints(AstcBlock& block, const TritQuant& quant, const int values[8]) {
    const auto& table = tritEncodings();
    static const int kChunk[5] = {2, 2, 1, 2, 1}, kShift[5] = {0, 2, 4, 5, 7};
    int at = 17;
    for (int first = 0; first < 8; first += 5) {
        const int n = std::min(5, 8 - first);
        int trits[5] = {};
        for (int i = 0; i < n; ++i) trits[i] = quant.trit[values[first + i]];
        const uint32_t t = table[trits[0] + 3 * (trits[1] + 3 * (trits[2] + 3 * (trits[3] + 3 * trits[4])))];
        for (int i = 0; i < n; ++i) {
            block.put(at, quant.low[values[first + i]], quant.bits);
            at += quant.bits;
            block.put(at, (t >> kShift[i]) & ((1u << kChunk[i]) - 1), kChunk[i]);
            at += kChunk[i];
        }
    }
}

// What ASTC decodes between 8-bit endpoints a and b at weight w of 64.
int astcMix(int a, int b, int w) { return ((a * 257 * (64 - w) + b * 257 * w + 32) >> 6) >> 8; }

const int kWeights4[4] = {0, 21, 43, 64};
const int kWeights8[8] = {0, 9, 18, 27, 37, 46, 55, 64};

// The weight of `levels` (4 or 8, evenly spaced but for a step at their
// middle) whose alpha between `a` and `b` is nearest `value`, and that alpha.
// Branchless: fitAlpha's loops over a block's values become vector code.
inline int nearestWeight(int value, int a, int scale, int levels) {
    return std::clamp(((value - a) * scale + 32768) >> 16, 0, levels - 1);
}
inline int weightAlpha(int w, int a, int b, int levels) {
    return astcMix(a, b, (levels == 4 ? 21 : 9) * w + (w >= levels / 2 ? 1 : 0));
}

// Alpha endpoints (values `quant` holds) and a weight of `levels` for each
// of a block's 16 alpha `values` (those it lacks, or does not use, with 0 in
// `used`, the others -1), with the smallest worst difference found, which is
// returned. `ends` are the block's own endpoints, where it has them.
int fitAlpha(const int values[16], const int used[16], int levels, const TritQuant& quant, const int* ends, int& lo, int& hi,
             int weightOf[16]) {
    int min = 255, max = 0;
    for (int v = 0; v < 16; ++v) {
        min = std::min(min, used[v] ? values[v] : 255);
        max = std::max(max, used[v] ? values[v] : 0);
    }
    const int range = max - min;
    int best = 1 << 20;
    auto scaleOf = [&](int a, int b) { return b > a ? ((levels - 1) << 16) / (b - a) : 0; };
    // The block's own ends (its values lie between them by its own steps,
    // used or not), then the range of its values, and that with its ends
    // drawn in: fewer levels than the block had then miss each value by less.
    for (int i = ends ? -1 : 0; i < 3 && best > 1; ++i) {
        const int a = quant.nearest(i < 0 ? std::min(ends[0], ends[1]) : min + i * range / 16);
        const int b = quant.nearest(i < 0 ? std::max(ends[0], ends[1]) : max - i * range / 16);
        const int scale = scaleOf(a, b);
        int worst = 0;
        for (int v = 0; v < 16; ++v)
            worst = std::max(worst, std::abs(weightAlpha(nearestWeight(values[v], a, scale, levels), a, b, levels) - values[v]) & used[v]);
        if (worst < best) {
            best = worst;
            lo = a;
            hi = b;
        }
    }
    const int scale = scaleOf(lo, hi);
    for (int v = 0; v < 16; ++v) weightOf[v] = nearestWeight(values[v], lo, scale, levels);
    return best;
}

// An RGBA direct (CEM 12) block of endpoints e0 and e1 (values `quant`
// holds; any 8-bit value with none) and 16 weights of `levels`, or with
// `alphaWeights` two planes of them (colour, and alpha: CCS 3).
void astcRgba(const int e0in[4], const int e1in[4], const int colorWeights[16], const int* alphaWeights, int levels,
              const TritQuant* quant, uint8_t* out) {
    int e0[4], e1[4];
    std::copy(e0in, e0in + 4, e0);
    std::copy(e1in, e1in + 4, e1);
    const bool swap = needsSwap(e0, e1);
    if (swap) std::swap(e0, e1);
    AstcBlock block;
    block.put(0, blockMode(levels == 4 ? 4 : 7, alphaWeights != nullptr), 11);
    block.put(13, 12, 4);
    int values[8];
    for (int c = 0; c < 4; ++c) {
        values[2 * c] = e0[c];
        values[2 * c + 1] = e1[c];
    }
    if (quant) putTritEndpoints(block, *quant, values);
    else
        for (int i = 0; i < 8; ++i) block.put(17 + 8 * i, static_cast<uint32_t>(values[i]), 8);
    const int bits = levels == 4 ? 2 : 3;
    int at = 0;
    for (int i = 0; i < 16; ++i) {
        block.putReversed(at, static_cast<uint32_t>(swap ? levels - 1 - colorWeights[i] : colorWeights[i]), bits);
        at += bits;
        if (!alphaWeights) continue;
        block.putReversed(at, static_cast<uint32_t>(swap ? levels - 1 - alphaWeights[i] : alphaWeights[i]), bits);
        at += bits;
    }
    if (alphaWeights) block.put(128 - at - 2, 3, 2);
    block.write(out);
}

}  // namespace

void decodeS3tcBytes(Storage storage, const uint8_t* blocks, int width, int height, int depth, uint8_t* rgba8) {
    const bool bc1 = storage == Storage::BC1_RGBA || storage == Storage::BC1_RGBA_sRGB;
    const bool bc2 = storage == Storage::BC2_RGBA || storage == Storage::BC2_RGBA_sRGB;
    const int bw = (width + 3) / 4, bh = (height + 3) / 4;
    for (int z = 0; z < depth; ++z)
        for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx) {
                uint8_t palette[4][4];
                const uint8_t* color = bc1 ? blocks : blocks + 8;
                bc1Palette(color, !bc1, palette);
                const uint32_t indices = color[4] | color[5] << 8 | color[6] << 16 | static_cast<uint32_t>(color[7]) << 24;
                int alpha[8] = {};
                uint64_t alphaIndices = 0;
                if (!bc1 && !bc2) {
                    bc4Palette(blocks, false, alpha);
                    alphaIndices = bc4Indices(blocks);
                }
                for (int y = 0; y < 4; ++y) {
                    const int dy = by * 4 + y;
                    if (dy >= height) break;
                    for (int x = 0; x < 4; ++x) {
                        const int dx = bx * 4 + x;
                        if (dx >= width) break;
                        const int i = y * 4 + x;
                        uint8_t* to = rgba8 + ((static_cast<size_t>(z) * height + dy) * width + dx) * 4;
                        std::memcpy(to, palette[(indices >> (2 * i)) & 3], 4);
                        if (bc2) to[3] = static_cast<uint8_t>(((blocks[i / 2] >> (4 * (i % 2))) & 15) * 17);
                        else if (!bc1) to[3] = static_cast<uint8_t>(alpha[(alphaIndices >> (3 * i)) & 7]);
                    }
                }
                blocks += bc1 ? 8 : 16;
            }
}

void decodeRgtcBytes(Storage storage, const uint8_t* blocks, int width, int height, int depth, uint8_t* texels) {
    const bool snorm = storage == Storage::BC4_RSnorm || storage == Storage::BC5_RGSnorm;
    const int channels = storage == Storage::BC5_RGUnorm || storage == Storage::BC5_RGSnorm ? 2 : 1;
    const int bw = (width + 3) / 4, bh = (height + 3) / 4;
    for (int z = 0; z < depth; ++z)
        for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx)
                for (int c = 0; c < channels; ++c) {
                    int palette[8];
                    bc4Palette(blocks, snorm, palette);
                    const uint64_t indices = bc4Indices(blocks);
                    blocks += 8;
                    for (int y = 0; y < 4; ++y) {
                        const int dy = by * 4 + y;
                        if (dy >= height) break;
                        for (int x = 0; x < 4; ++x) {
                            const int dx = bx * 4 + x;
                            if (dx >= width) break;
                            const int v = palette[(indices >> (3 * (y * 4 + x))) & 7];
                            texels[((static_cast<size_t>(z) * height + dy) * width + dx) * channels + c] =
                                static_cast<uint8_t>(snorm ? static_cast<uint8_t>(static_cast<int8_t>(v)) : v);
                        }
                    }
                }
}

bool bc1HasBlackTexels(const uint8_t* bc1, size_t count) {
    for (size_t n = 0; n < count; ++n, bc1 += 8) {
        if ((bc1[0] | bc1[1] << 8) > (bc1[2] | bc1[3] << 8)) continue;  // four colours
        const uint32_t indices = bc1[4] | bc1[5] << 8 | bc1[6] << 16 | static_cast<uint32_t>(bc1[7]) << 24;
        if (indices & (indices >> 1) & 0x55555555u) return true;  // an index 3
    }
    return false;
}

void transcodeBc1ToAstc(const uint8_t* bc1, size_t count, uint8_t* astc) {
    for (size_t n = 0; n < count; ++n, bc1 += 8, astc += 16) {
        const int c0 = bc1[0] | bc1[1] << 8, c1 = bc1[2] | bc1[3] << 8;
        const int e0[3] = {expand5((c0 >> 11) & 31), expand6((c0 >> 5) & 63), expand5(c0 & 31)};
        const int e1[3] = {expand5((c1 >> 11) & 31), expand6((c1 >> 5) & 63), expand5(c1 & 31)};
        const uint32_t indices = bc1[4] | bc1[5] << 8 | bc1[6] << 16 | static_cast<uint32_t>(bc1[7]) << 24;
        int index[16];
        bool transparent = false;
        for (int i = 0; i < 16; ++i) {
            index[i] = (indices >> (2 * i)) & 3;
            transparent |= index[i] == 3;
        }
        if (c0 > c1) {
            // Four colours: e0, e1, then 1/3 and 2/3 of the way (weights 21 and 43 of 64).
            static const int kWeight[4] = {0, 3, 1, 2};
            int weights[16];
            for (int i = 0; i < 16; ++i) weights[i] = kWeight[index[i]];
            astcLine(e0, e1, weights, 4, astc);
            continue;
        }
        // Three colours: e0, e1, halfway, and transparent black.
        static const int kTrit[4] = {0, 2, 1, 0};
        int colorWeights[16], alphaWeights[16];
        for (int i = 0; i < 16; ++i) {
            colorWeights[i] = kTrit[index[i]];
            alphaWeights[i] = index[i] == 3 ? 2 : 0;
        }
        if (!transparent) astcLine(e0, e1, colorWeights, 3, astc);
        else astcPunchthrough(e0, e1, colorWeights, alphaWeights, astc);
    }
}

int transcodeBc23ToAstc(Storage storage, const uint8_t* blocks, size_t count, uint8_t* astc) {
    static const TritQuant quant48(4, 22), quant192(6, 5);
    const bool bc2 = storage == Storage::BC2_RGBA || storage == Storage::BC2_RGBA_sRGB;
    int worst = 0;
    for (size_t n = 0; n < count; ++n, blocks += 16, astc += 16) {
        const uint8_t* color = blocks + 8;
        uint8_t palette[4][4];
        bc1Palette(color, true, palette);
        const uint32_t indices = color[4] | color[5] << 8 | color[6] << 16 | static_cast<uint32_t>(color[7]) << 24;
        // The block's alpha values, and which of them each texel has.
        int values[16] = {}, alphaIndex[16], ends[2] = {};
        if (bc2) {
            for (int v = 0; v < 16; ++v) values[v] = v * 17;
            for (int i = 0; i < 16; ++i) alphaIndex[i] = (blocks[i / 2] >> (4 * (i % 2))) & 15;
        } else {
            bc4Palette(blocks, false, values);
            ends[0] = values[0];
            ends[1] = values[1];
            const uint64_t alphaIndices = bc4Indices(blocks);
            for (int i = 0; i < 16; ++i) alphaIndex[i] = static_cast<int>((alphaIndices >> (3 * i)) & 7);
        }
        int used[16] = {};
        static const int kWeight[4] = {0, 3, 1, 2};
        int index[16], colorWeights[16];
        bool oneColor = true, oneAlpha = true;
        for (int i = 0; i < 16; ++i) {
            index[i] = (indices >> (2 * i)) & 3;
            colorWeights[i] = kWeight[index[i]];
            oneColor &= !std::memcmp(palette[index[i]], palette[index[0]], 3);
            oneAlpha &= values[alphaIndex[i]] == values[alphaIndex[0]];
            used[alphaIndex[i]] = -1;
        }
        int e0[4], e1[4];
        // How far the colours ASTC decodes between e0 and e1 are from the block's.
        auto colorDifference = [&] {
            int d = 0;
            for (int k = 0; k < 4; ++k)
                for (int c = 0; c < 3; ++c)
                    d = std::max(d, std::abs(astcMix(e0[c], e1[c], kWeights4[kWeight[k]]) - palette[k][c]));
            return d;
        };
        if (oneAlpha) {
            // One alpha: a plane of the colour weights, the endpoints at 8 bits.
            for (int c = 0; c < 3; ++c) {
                e0[c] = palette[0][c];
                e1[c] = palette[1][c];
            }
            e0[3] = e1[3] = values[alphaIndex[0]];
            astcRgba(e0, e1, colorWeights, nullptr, 4, nullptr, astc);
            continue;  // as exact as BC1 as ASTC
        }
        int alphaWeights[16], weightOf[16];
        auto fit = [&](int levels, const TritQuant& quant) {
            const int d = fitAlpha(values, used, levels, quant, bc2 ? nullptr : ends, e0[3], e1[3], weightOf);
            for (int i = 0; i < 16; ++i) alphaWeights[i] = weightOf[alphaIndex[i]];
            return d;
        };
        if (oneColor) {
            // One colour: a plane of 8 alpha levels, the endpoints at 192.
            for (int c = 0; c < 3; ++c) e0[c] = e1[c] = quant192.nearest(palette[index[0]][c]);
            worst = std::max({worst, fit(8, quant192),
                              std::abs(e0[0] - palette[index[0]][0]), std::abs(e0[1] - palette[index[0]][1]),
                              std::abs(e0[2] - palette[index[0]][2])});
            astcRgba(e0, e1, alphaWeights, nullptr, 8, &quant192, astc);
            continue;
        }
        // Both vary: two planes of 4 levels, the endpoints at 48.
        for (int c = 0; c < 3; ++c) {
            e0[c] = quant48.nearest(palette[0][c]);
            e1[c] = quant48.nearest(palette[1][c]);
        }
        worst = std::max({worst, fit(4, quant48), colorDifference()});
        astcRgba(e0, e1, colorWeights, alphaWeights, 4, &quant48, astc);
    }
    return worst;
}

}  // namespace wmgl
