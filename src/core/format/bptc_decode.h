// BPTC (BC6H, BC7) blocks decoded to texels, for a GPU without BC texture
// compression (iPhones before the A17 Pro). The values are the ones the
// format defines, which a GPU with BC samples.
//
// Pure C++ (no Metal), so the host tests check it.
#pragma once

#include <cstdint>

#include "core/format/formats.h"

namespace wmgl {

// BC7 blocks of a width x height x depth image to RGBA8 texels, row-major.
// A block of no mode (first byte 0) is transparent black.
void decodeBc7Bytes(const uint8_t* blocks, int width, int height, int depth, uint8_t* rgba8);

// BC6H blocks (BC6H_RGBFloat: signed, BC6H_RGBUfloat) to RGBA16F texels, 8
// bytes each with alpha 1. A block of a reserved mode is black.
void decodeBc6hHalves(Storage storage, const uint8_t* blocks, int width, int height, int depth, uint16_t* rgba16f);

}  // namespace wmgl
