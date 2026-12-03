// BC (S3TC, RGTC) blocks for a GPU without BC texture compression (iPhones
// before the A17 Pro): decoded to bytes, or BC1-3 transcoded to ASTC 4x4,
// which those GPUs sample natively at a quarter of the decoded size.
//
// Pure C++ (no Metal), so the host tests check it.
#pragma once

#include <cstddef>
#include <cstdint>

#include "core/format/formats.h"

namespace wmgl {

// S3TC (BC1-3) blocks of a width x height x depth image to RGBA8 texels,
// row-major, the values decodeS3tc gives rounded to 8 bits.
void decodeS3tcBytes(Storage storage, const uint8_t* blocks, int width, int height, int depth, uint8_t* rgba8);

// RGTC (BC4, BC5) blocks to R8 or RG8 texels (int8 for the signed formats),
// the values decodeRgtc gives rounded to 8 bits.
void decodeRgtcBytes(Storage storage, const uint8_t* blocks, int width, int height, int depth, uint8_t* texels);

// `count` BC1 blocks to as many ASTC 4x4 LDR blocks (16 bytes each), decoded
// within 2 of 255 of the BC1 blocks: their endpoints kept at 8 bits, their
// indices as ASTC weights. A three-colour block's fourth entry is
// transparent: alpha 0 on a second weight plane, with a colour of the block
// rather than black (endpoints at 7 bits). The RGB formats decode that entry
// as opaque black, which ASTC cannot hold beside the block's line of
// colours: see bc1HasBlackTexels.
void transcodeBc1ToAstc(const uint8_t* bc1, size_t count, uint8_t* astc);

// Whether any of `count` BC1 blocks is a three-colour block using its fourth
// entry: black in the RGB formats, which then cannot be kept as ASTC.
bool bc1HasBlackTexels(const uint8_t* bc1, size_t count);

// `count` BC2 or BC3 blocks to as many ASTC 4x4 blocks, which hold them only
// nearly: a block of one alpha as BC1 is held; a block of one colour with 8
// alpha levels between its ends; any other with 4 alpha levels, where BC3
// has 8 and BC2 16, and coarser colour endpoints. Returns the largest
// difference (of 255) of any channel of any texel from the blocks' own.
int transcodeBc23ToAstc(Storage storage, const uint8_t* blocks, size_t count, uint8_t* astc);

}  // namespace wmgl
