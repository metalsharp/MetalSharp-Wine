#include "core/format/bptc_decode.h"

#include <cstring>

namespace wmgl {

namespace {

// The subset of each texel (bit i, or bits 2i and 2i+1) for the 64 two-subset
// and 64 three-subset partitions. BC6H uses the first 32 two-subset ones.
constexpr uint16_t kPartition2[64] = {
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80, 0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000,
    0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310, 0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C,
    0xAAAA, 0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC, 0x6996, 0xC33C, 0x9966, 0x0660,
    0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6, 0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22};
constexpr uint32_t kPartition3[64] = {
    0xAA685050, 0x6A5A5040, 0x5A5A4200, 0x5450A0A8, 0xA5A50000, 0xA0A05050, 0x5555A0A0, 0x5A5A5050, 0xAA550000, 0xAA555500, 0xAAAA5500,
    0x90909090, 0x94949494, 0xA4A4A4A4, 0xA9A59450, 0x2A0A4250, 0xA5945040, 0x0A425054, 0xA5A5A500, 0x55A0A0A0, 0xA8A85454, 0x6A6A4040,
    0xA4A45000, 0x1A1A0500, 0x0050A4A4, 0xAAA59090, 0x14696914, 0x69691400, 0xA08585A0, 0xAA821414, 0x50A4A450, 0x6A5A0200, 0xA9A58000,
    0x5090A0A8, 0xA8A09050, 0x24242424, 0x00AA5500, 0x24924924, 0x24499224, 0x50A50A50, 0x500AA550, 0xAAAA4444, 0x66660000, 0xA5A0A5A0,
    0x50A050A0, 0x69286928, 0x44AAAA44, 0x66666600, 0xAA444444, 0x54A854A8, 0x95809580, 0x96969600, 0xA85454A8, 0x80959580, 0xAA141414,
    0x96960000, 0xAAAA1414, 0xA05050A0, 0xA0A5A5A0, 0x96000000, 0x40804080, 0xA9A8A9A8, 0xAAAAAA44, 0x2A4A5254};
// The anchor texel (its index has one bit fewer) of the second subset of a
// two-subset partition, and of the second and third of a three-subset one.
// The first subset's is texel 0.
constexpr uint8_t kAnchor2[64] = {15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2,  8,  2,  2,  8,
                                  8,  15, 2,  8,  2,  2,  8,  8,  2,  2,  15, 15, 6,  8,  2,  8,  15, 15, 2,  8,  2,  2,
                                  2,  15, 15, 6,  6,  2,  6,  8,  15, 15, 2,  2,  15, 15, 15, 15, 15, 2,  2,  15};
constexpr uint8_t kAnchor3a[64] = {3,  3,  15, 15, 8,  3,  15, 15, 8,  8,  6,  6,  6,  5,  3,  3,  3,  3,  8,  15, 3, 3,
                                   6,  10, 5,  8,  8,  6,  8,  5,  15, 15, 8,  15, 3,  5,  6,  10, 8,  15, 15, 3,  15, 5,
                                   15, 15, 15, 15, 3,  15, 5,  5,  5,  8,  5,  10, 5,  10, 8,  13, 15, 12, 3,  3};
constexpr uint8_t kAnchor3b[64] = {15, 8,  8,  3,  15, 15, 3,  8,  15, 15, 15, 15, 15, 15, 15, 8,  15, 8,  15, 3,  15, 8,
                                   15, 8,  3,  15, 6,  10, 15, 15, 10, 8,  15, 3,  15, 10, 10, 8,  9,  10, 6,  15, 8,  15,
                                   3,  6,  6,  8,  15, 3,  15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 3,  15, 15, 8};

constexpr int kWeights2[4] = {0, 21, 43, 64};
constexpr int kWeights3[8] = {0, 9, 18, 27, 37, 46, 55, 64};
constexpr int kWeights4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};

const int* weightsFor(int bits) { return bits == 2 ? kWeights2 : bits == 3 ? kWeights3 : kWeights4; }

// The bits of one 128-bit block, read from the lowest up.
struct BitReader {
    uint64_t lo, hi;
    int at = 0;
    explicit BitReader(const uint8_t* block) {
        std::memcpy(&lo, block, 8);
        std::memcpy(&hi, block + 8, 8);
    }
    uint32_t get(int bits) {
        uint32_t v = 0;
        for (int i = 0; i < bits; ++i, ++at) v |= static_cast<uint32_t>(((at < 64 ? lo >> at : hi >> (at - 64)) & 1)) << i;
        return v;
    }
    uint32_t bit() { return get(1); }
};

int subsetOf(int subsets, int partition, int texel) {
    if (subsets == 2) return (kPartition2[partition] >> texel) & 1;
    if (subsets == 3) return (kPartition3[partition] >> (2 * texel)) & 3;
    return 0;
}

bool isAnchor(int subsets, int partition, int texel) {
    if (texel == 0) return true;
    if (subsets == 2) return texel == kAnchor2[partition];
    if (subsets == 3) return texel == kAnchor3a[partition] || texel == kAnchor3b[partition];
    return false;
}

// ------------------------------------------------------------------- BC7

struct Bc7Mode {
    int subsets, partitionBits, rotationBits, indexSelectBits, colorBits, alphaBits, endpointPBits, sharedPBits, indexBits, index2Bits;
};
constexpr Bc7Mode kBc7Modes[8] = {{3, 4, 0, 0, 4, 0, 1, 0, 3, 0}, {2, 6, 0, 0, 6, 0, 0, 1, 3, 0}, {3, 6, 0, 0, 5, 0, 0, 0, 2, 0},
                                  {2, 6, 0, 0, 7, 0, 1, 0, 2, 0}, {1, 0, 2, 1, 5, 6, 0, 0, 2, 3}, {1, 0, 2, 0, 7, 8, 0, 0, 2, 2},
                                  {1, 0, 0, 0, 7, 7, 1, 0, 4, 0}, {2, 6, 0, 0, 5, 5, 1, 0, 2, 0}};

void decodeBc7Block(const uint8_t* block, uint8_t out[16][4]) {
    BitReader in(block);
    int mode = 0;
    while (mode < 8 && !in.bit()) ++mode;
    if (mode == 8) {
        std::memset(out, 0, 64);
        return;
    }
    const Bc7Mode& m = kBc7Modes[mode];
    const int partition = static_cast<int>(in.get(m.partitionBits));
    const int rotation = static_cast<int>(in.get(m.rotationBits));
    const bool indexSelect = in.get(m.indexSelectBits) != 0;
    const int endpoints = m.subsets * 2;
    int e[6][4];
    for (int c = 0; c < 3; ++c)
        for (int i = 0; i < endpoints; ++i) e[i][c] = static_cast<int>(in.get(m.colorBits));
    for (int i = 0; i < endpoints; ++i) e[i][3] = m.alphaBits ? static_cast<int>(in.get(m.alphaBits)) : 255;
    int colorBits = m.colorBits, alphaBits = m.alphaBits;
    if (m.endpointPBits || m.sharedPBits) {
        int p[6];
        if (m.endpointPBits)
            for (int i = 0; i < endpoints; ++i) p[i] = static_cast<int>(in.bit());
        else
            for (int s = 0; s < m.subsets; ++s) p[2 * s] = p[2 * s + 1] = static_cast<int>(in.bit());
        for (int i = 0; i < endpoints; ++i) {
            for (int c = 0; c < 3; ++c) e[i][c] = e[i][c] << 1 | p[i];
            if (m.alphaBits) e[i][3] = e[i][3] << 1 | p[i];
        }
        ++colorBits;
        if (alphaBits) ++alphaBits;
    }
    // Widened to 8 bits by repeating the high bits.
    for (int i = 0; i < endpoints; ++i) {
        for (int c = 0; c < 3; ++c) {
            const int v = e[i][c] << (8 - colorBits);
            e[i][c] = v | v >> colorBits;
        }
        if (alphaBits) {
            const int v = e[i][3] << (8 - alphaBits);
            e[i][3] = v | v >> alphaBits;
        }
    }
    int index[16], index2[16] = {};
    for (int i = 0; i < 16; ++i) index[i] = static_cast<int>(in.get(m.indexBits - (isAnchor(m.subsets, partition, i) ? 1 : 0)));
    if (m.index2Bits)
        for (int i = 0; i < 16; ++i) index2[i] = static_cast<int>(in.get(m.index2Bits - (i == 0 ? 1 : 0)));
    const int* w1 = weightsFor(m.indexBits);
    const int* w2 = m.index2Bits ? weightsFor(m.index2Bits) : w1;
    for (int i = 0; i < 16; ++i) {
        const int s = subsetOf(m.subsets, partition, i);
        const int* e0 = e[2 * s];
        const int* e1 = e[2 * s + 1];
        // Two index sets: the first is the colour's, the second the alpha's,
        // unless the index-selection bit swaps them.
        int wc = w1[index[i]], wa = wc;
        if (m.index2Bits) {
            wa = w2[index2[i]];
            if (indexSelect) {
                const int t = wc;
                wc = wa;
                wa = t;
            }
        }
        int px[4];
        for (int c = 0; c < 3; ++c) px[c] = ((64 - wc) * e0[c] + wc * e1[c] + 32) >> 6;
        px[3] = ((64 - wa) * e0[3] + wa * e1[3] + 32) >> 6;
        if (rotation) {
            const int t = px[3];
            px[3] = px[rotation - 1];
            px[rotation - 1] = t;
        }
        for (int c = 0; c < 4; ++c) out[i][c] = static_cast<uint8_t>(px[c]);
    }
}

// ------------------------------------------------------------------ BC6H

int signExtend(int v, int bits) { return (v & (1 << (bits - 1))) ? v - (1 << bits) : v; }

// One step of a mode's field layout: `count` bits of the block into endpoint
// value `value` (0..3: the two endpoints of each region) of channel
// `channel`, from bit `shift` up, or down from it when `reversed`.
struct Bc6hField {
    uint8_t channel, value, count, shift;
    bool reversed;
};
#define F(ch, v, n, s) {ch, v, n, s, false}
#define FR(ch, v, n, s) {ch, v, n, s, true}
enum { R, G, B };
struct Bc6hMode {
    bool transformed;
    int regions, endpointBits, deltaBits[3];
    Bc6hField fields[26];
};
// In the order of the mode's number (1 to 14); kBc6hModeIndex maps the 2 or
// 5 mode bits to it.
constexpr Bc6hMode kBc6hModes[14] = {
    {true, 2, 10, {5, 5, 5},
     {F(G, 2, 1, 4), F(B, 2, 1, 4), F(B, 3, 1, 4), F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 5, 0), F(G, 3, 1, 4),
      F(G, 2, 4, 0), F(G, 1, 5, 0), F(B, 3, 1, 0), F(G, 3, 4, 0), F(B, 1, 5, 0), F(B, 3, 1, 1), F(B, 2, 4, 0), F(R, 2, 5, 0),
      F(B, 3, 1, 2), F(R, 3, 5, 0), F(B, 3, 1, 3)}},
    {true, 2, 7, {6, 6, 6},
     {F(G, 2, 1, 5), F(G, 3, 1, 4), F(G, 3, 1, 5), F(R, 0, 7, 0), F(B, 3, 1, 0), F(B, 3, 1, 1), F(B, 2, 1, 4), F(G, 0, 7, 0),
      F(B, 2, 1, 5), F(B, 3, 1, 2), F(G, 2, 1, 4), F(B, 0, 7, 0), F(B, 3, 1, 3), F(B, 3, 1, 5), F(B, 3, 1, 4), F(R, 1, 6, 0),
      F(G, 2, 4, 0), F(G, 1, 6, 0), F(G, 3, 4, 0), F(B, 1, 6, 0), F(B, 2, 4, 0), F(R, 2, 6, 0), F(R, 3, 6, 0)}},
    {true, 2, 11, {5, 4, 4},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 5, 0), F(R, 0, 1, 10), F(G, 2, 4, 0), F(G, 1, 4, 0), F(G, 0, 1, 10),
      F(B, 3, 1, 0), F(G, 3, 4, 0), F(B, 1, 4, 0), F(B, 0, 1, 10), F(B, 3, 1, 1), F(B, 2, 4, 0), F(R, 2, 5, 0), F(B, 3, 1, 2),
      F(R, 3, 5, 0), F(B, 3, 1, 3)}},
    {true, 2, 11, {4, 5, 4},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 4, 0), F(R, 0, 1, 10), F(G, 3, 1, 4), F(G, 2, 4, 0), F(G, 1, 5, 0),
      F(G, 0, 1, 10), F(G, 3, 4, 0), F(B, 1, 4, 0), F(B, 0, 1, 10), F(B, 3, 1, 1), F(B, 2, 4, 0), F(R, 2, 4, 0), F(B, 3, 1, 0),
      F(B, 3, 1, 2), F(R, 3, 4, 0), F(G, 2, 1, 4), F(B, 3, 1, 3)}},
    {true, 2, 11, {4, 4, 5},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 4, 0), F(R, 0, 1, 10), F(B, 2, 1, 4), F(G, 2, 4, 0), F(G, 1, 4, 0),
      F(G, 0, 1, 10), F(B, 3, 1, 0), F(G, 3, 4, 0), F(B, 1, 5, 0), F(B, 0, 1, 10), F(B, 2, 4, 0), F(R, 2, 4, 0), F(B, 3, 1, 1),
      F(B, 3, 1, 2), F(R, 3, 4, 0), F(B, 3, 1, 4), F(B, 3, 1, 3)}},
    {true, 2, 9, {5, 5, 5},
     {F(R, 0, 9, 0), F(B, 2, 1, 4), F(G, 0, 9, 0), F(G, 2, 1, 4), F(B, 0, 9, 0), F(B, 3, 1, 4), F(R, 1, 5, 0), F(G, 3, 1, 4),
      F(G, 2, 4, 0), F(G, 1, 5, 0), F(B, 3, 1, 0), F(G, 3, 4, 0), F(B, 1, 5, 0), F(B, 3, 1, 1), F(B, 2, 4, 0), F(R, 2, 5, 0),
      F(B, 3, 1, 2), F(R, 3, 5, 0), F(B, 3, 1, 3)}},
    {true, 2, 8, {6, 5, 5},
     {F(R, 0, 8, 0), F(G, 3, 1, 4), F(B, 2, 1, 4), F(G, 0, 8, 0), F(B, 3, 1, 2), F(G, 2, 1, 4), F(B, 0, 8, 0), F(B, 3, 1, 3),
      F(B, 3, 1, 4), F(R, 1, 6, 0), F(G, 2, 4, 0), F(G, 1, 5, 0), F(B, 3, 1, 0), F(G, 3, 4, 0), F(B, 1, 5, 0), F(B, 3, 1, 1),
      F(B, 2, 4, 0), F(R, 2, 6, 0), F(R, 3, 6, 0)}},
    {true, 2, 8, {5, 6, 5},
     {F(R, 0, 8, 0), F(B, 3, 1, 0), F(B, 2, 1, 4), F(G, 0, 8, 0), F(G, 2, 1, 5), F(G, 2, 1, 4), F(B, 0, 8, 0), F(G, 3, 1, 5),
      F(B, 3, 1, 4), F(R, 1, 5, 0), F(G, 3, 1, 4), F(G, 2, 4, 0), F(G, 1, 6, 0), F(G, 3, 4, 0), F(B, 1, 5, 0), F(B, 3, 1, 1),
      F(B, 2, 4, 0), F(R, 2, 5, 0), F(B, 3, 1, 2), F(R, 3, 5, 0), F(B, 3, 1, 3)}},
    {true, 2, 8, {5, 5, 6},
     {F(R, 0, 8, 0), F(B, 3, 1, 1), F(B, 2, 1, 4), F(G, 0, 8, 0), F(B, 2, 1, 5), F(G, 2, 1, 4), F(B, 0, 8, 0), F(B, 3, 1, 5),
      F(B, 3, 1, 4), F(R, 1, 5, 0), F(G, 3, 1, 4), F(G, 2, 4, 0), F(G, 1, 5, 0), F(B, 3, 1, 0), F(G, 3, 4, 0), F(B, 1, 6, 0),
      F(B, 2, 4, 0), F(R, 2, 5, 0), F(B, 3, 1, 2), F(R, 3, 5, 0), F(B, 3, 1, 3)}},
    {false, 2, 6, {6, 6, 6},
     {F(R, 0, 6, 0), F(G, 3, 1, 4), F(B, 3, 1, 0), F(B, 3, 1, 1), F(B, 2, 1, 4), F(G, 0, 6, 0), F(G, 2, 1, 5), F(B, 2, 1, 5),
      F(B, 3, 1, 2), F(G, 2, 1, 4), F(B, 0, 6, 0), F(G, 3, 1, 5), F(B, 3, 1, 3), F(B, 3, 1, 5), F(B, 3, 1, 4), F(R, 1, 6, 0),
      F(G, 2, 4, 0), F(G, 1, 6, 0), F(G, 3, 4, 0), F(B, 1, 6, 0), F(B, 2, 4, 0), F(R, 2, 6, 0), F(R, 3, 6, 0)}},
    {false, 1, 10, {10, 10, 10},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 10, 0), F(G, 1, 10, 0), F(B, 1, 10, 0)}},
    {true, 1, 11, {9, 9, 9},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 9, 0), F(R, 0, 1, 10), F(G, 1, 9, 0), F(G, 0, 1, 10), F(B, 1, 9, 0),
      F(B, 0, 1, 10)}},
    {true, 1, 12, {8, 8, 8},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 8, 0), FR(R, 0, 2, 11), F(G, 1, 8, 0), FR(G, 0, 2, 11), F(B, 1, 8, 0),
      FR(B, 0, 2, 11)}},
    {true, 1, 16, {4, 4, 4},
     {F(R, 0, 10, 0), F(G, 0, 10, 0), F(B, 0, 10, 0), F(R, 1, 4, 0), FR(R, 0, 6, 15), F(G, 1, 4, 0), FR(G, 0, 6, 15), F(B, 1, 4, 0),
      FR(B, 0, 6, 15)}},
};
#undef F
#undef FR

// The mode (0-based into kBc6hModes) of the block's low bits, or -1 for a
// reserved one; `bits` is how many of them the mode takes.
int bc6hModeOf(uint32_t low5, int& bits) {
    if ((low5 & 2) == 0) {
        bits = 2;
        return static_cast<int>(low5 & 1);
    }
    bits = 5;
    switch (low5) {
    case 0x02: return 2;
    case 0x06: return 3;
    case 0x0A: return 4;
    case 0x0E: return 5;
    case 0x12: return 6;
    case 0x16: return 7;
    case 0x1A: return 8;
    case 0x1E: return 9;
    case 0x03: return 10;
    case 0x07: return 11;
    case 0x0B: return 12;
    case 0x0F: return 13;
    default: return -1;
    }
}

int bc6hUnquantize(int v, int bits, bool isSigned) {
    if (!isSigned) {
        if (bits >= 15) return v;
        if (v == 0) return 0;
        if (v == (1 << bits) - 1) return 0xFFFF;
        return ((v << 15) + 0x4000) >> (bits - 1);
    }
    if (bits >= 16) return v;
    const bool negative = v < 0;
    if (negative) v = -v;
    int u;
    if (v == 0) u = 0;
    else if (v >= (1 << (bits - 1)) - 1) u = 0x7FFF;
    else u = ((v << 15) + 0x4000) >> (bits - 1);
    return negative ? -u : u;
}

uint16_t bc6hFinish(int v, bool isSigned) {
    if (!isSigned) return static_cast<uint16_t>((v * 31) >> 6);
    // A negative value too small to keep is +0, as GPUs decode it.
    const int magnitude = ((v < 0 ? -v : v) * 31) >> 5;
    return static_cast<uint16_t>(v < 0 && magnitude ? magnitude | 0x8000 : magnitude);
}

void decodeBc6hBlock(const uint8_t* block, bool isSigned, uint16_t out[16][4]) {
    BitReader in(block);
    int modeBits;
    const int modeIndex = bc6hModeOf(block[0] & 31, modeBits);
    if (modeIndex < 0) {
        for (int i = 0; i < 16; ++i) {
            out[i][0] = out[i][1] = out[i][2] = 0;
            out[i][3] = 0x3C00;
        }
        return;
    }
    const Bc6hMode& m = kBc6hModes[modeIndex];
    in.get(modeBits);
    int e[4][3] = {};
    for (const Bc6hField& f : m.fields) {
        if (!f.count) break;
        for (int i = 0; i < f.count; ++i) {
            const int at = f.reversed ? f.shift - i : f.shift + i;
            e[f.value][f.channel] |= static_cast<int>(in.bit()) << at;
        }
    }
    const int partition = m.regions == 2 ? static_cast<int>(in.get(5)) : 0;
    const int count = m.regions * 2;
    // The first endpoint is whole; the others are whole too, or signed
    // differences from it.
    for (int c = 0; c < 3; ++c) {
        if (isSigned) e[0][c] = signExtend(e[0][c], m.endpointBits);
        for (int i = 1; i < count; ++i) {
            if (m.transformed) {
                e[i][c] = (e[0][c] + signExtend(e[i][c], m.deltaBits[c])) & ((1 << m.endpointBits) - 1);
                if (isSigned) e[i][c] = signExtend(e[i][c], m.endpointBits);
            } else if (isSigned) {
                e[i][c] = signExtend(e[i][c], m.deltaBits[c]);
            }
        }
        for (int i = 0; i < count; ++i) e[i][c] = bc6hUnquantize(e[i][c], m.endpointBits, isSigned);
    }
    const int indexBits = m.regions == 2 ? 3 : 4;
    const int* weights = weightsFor(indexBits);
    for (int i = 0; i < 16; ++i) {
        const int w = weights[in.get(indexBits - (isAnchor(m.regions, partition, i) ? 1 : 0))];
        const int s = subsetOf(m.regions, partition, i);
        for (int c = 0; c < 3; ++c) out[i][c] = bc6hFinish((e[2 * s][c] * (64 - w) + e[2 * s + 1][c] * w + 32) >> 6, isSigned);
        out[i][3] = 0x3C00;
    }
}

// Calls `decodeAndStore(block, z, y0, x0)` for each 4x4 block of the image,
// with the texel its first one is.
template <typename Block>
void forEachBlock(const uint8_t* blocks, int width, int height, int depth, Block&& decodeAndStore) {
    const int bw = (width + 3) / 4, bh = (height + 3) / 4;
    for (int z = 0; z < depth; ++z)
        for (int by = 0; by < bh; ++by)
            for (int bx = 0; bx < bw; ++bx, blocks += 16) decodeAndStore(blocks, z, by * 4, bx * 4);
}

}  // namespace

void decodeBc7Bytes(const uint8_t* blocks, int width, int height, int depth, uint8_t* rgba8) {
    forEachBlock(blocks, width, height, depth, [&](const uint8_t* block, int z, int y0, int x0) {
        uint8_t texels[16][4];
        decodeBc7Block(block, texels);
        for (int y = 0; y < 4 && y0 + y < height; ++y)
            for (int x = 0; x < 4 && x0 + x < width; ++x)
                std::memcpy(rgba8 + ((static_cast<size_t>(z) * height + y0 + y) * width + x0 + x) * 4, texels[y * 4 + x], 4);
    });
}

void decodeBc6hHalves(Storage storage, const uint8_t* blocks, int width, int height, int depth, uint16_t* rgba16f) {
    const bool isSigned = storage == Storage::BC6H_RGBFloat;
    forEachBlock(blocks, width, height, depth, [&](const uint8_t* block, int z, int y0, int x0) {
        uint16_t texels[16][4];
        decodeBc6hBlock(block, isSigned, texels);
        for (int y = 0; y < 4 && y0 + y < height; ++y)
            for (int x = 0; x < 4 && x0 + x < width; ++x)
                std::memcpy(rgba16f + ((static_cast<size_t>(z) * height + y0 + y) * width + x0 + x) * 4, texels[y * 4 + x], 8);
    });
}

}  // namespace wmgl
