// SPDX-License-Identifier: MIT
#pragma once
#include <FEXCore/Utils/CompilerDefs.h>

#include <cstddef>
#include <cstdint>

namespace FEXCore::GuestCodeRead {
// Copies guest code for the translator. Another thread can take the page away at any moment, also between the check that
// it is executable and the read: programs that decrypt their code as it runs lock pages while other threads run them.
// Returns false if the code can't be read (any more); Dst then holds part of it or nothing.
//
// The fault itself is turned into that result by the frontend, with HandleFault. Where a frontend doesn't do so, an
// unreadable page faults like a plain read would.
[[nodiscard]] FEX_DEFAULT_VISIBILITY bool Read(void* Dst, const void* Src, size_t Size);

// If PC is the read above, moves it to where Read returns false and returns true.
[[nodiscard]] FEX_DEFAULT_VISIBILITY bool HandleFault(uint64_t* PC);
} // namespace FEXCore::GuestCodeRead
