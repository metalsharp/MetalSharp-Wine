// Storage -> MTLPixelFormat, and Metal texture helpers.
#pragma once

#import <Metal/Metal.h>

#include "core/format/formats.h"

namespace wmgl {

// The Metal format `storage` is kept in: a BC format the GPU cannot sample
// (storedDecoded) is kept in its bcDecodedStorage.
MTLPixelFormat mtlPixelFormat(Storage storage);
// Whether images of `storage` are kept in another storage (decodedStorage)
// because the GPU has no BC texture compression.
bool storedDecoded(Storage storage);
// The storage images of `storage` are kept in: bcDecodedStorage on a GPU
// without BC, `storage` itself otherwise.
Storage decodedStorage(Storage storage);
// Swizzle channels for sampling a texture of this format with GL swizzle `gl`
// (GL_RED.. GL_ONE, applied after the format's own emulation swizzle).
MTLTextureSwizzleChannels composeSwizzle(const FormatInfo& format, const GLenum gl[4]);

}  // namespace wmgl
