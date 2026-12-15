// SPDX-License-Identifier: MIT
#include <FEXCore/Utils/GuestCodeRead.h>

#include <cstring>

namespace FEXCore::GuestCodeRead {
#if defined(ARCHITECTURE_arm64)
#ifdef __arm64ec__
#pragma clang diagnostic ignored "-Winline-asm"
#endif
extern "C" {
// Positions inside Read, not functions.
extern const char FEXGuestCodeReadBegin[] __attribute__((visibility("hidden")));
extern const char FEXGuestCodeReadFault[] __attribute__((visibility("hidden")));
}

// No stack use and x30 untouched throughout, so that HandleFault only has to move the PC.
// Only registers that ARM64EC code may use freely.
FEX_DEFAULT_VISIBILITY FEX_NAKED bool Read(void* Dst, const void* Src, size_t Size) {
  __asm volatile(R"(
    .globl FEXGuestCodeReadBegin;
    .globl FEXGuestCodeReadFault;
    FEXGuestCodeReadBegin:
      subs x2, x2, #16;
      b.lo 2f;
    1:
      ldp x4, x5, [x1], #16;
      stp x4, x5, [x0], #16;
      subs x2, x2, #16;
      b.hs 1b;
    2:
      adds x2, x2, #16;
      b.eq 4f;
    3:
      ldrb w4, [x1], #1;
      strb w4, [x0], #1;
      subs x2, x2, #1;
      b.ne 3b;
    4:
      mov w0, #1;
      ret;
    FEXGuestCodeReadFault:
      mov w0, #0;
      ret;
    )" ::
                   : "memory");
}

bool HandleFault(uint64_t* PC) {
  if (*PC < reinterpret_cast<uint64_t>(FEXGuestCodeReadBegin) || *PC >= reinterpret_cast<uint64_t>(FEXGuestCodeReadFault)) {
    return false;
  }
  *PC = reinterpret_cast<uint64_t>(FEXGuestCodeReadFault);
  return true;
}
#else
bool Read(void* Dst, const void* Src, size_t Size) {
  memcpy(Dst, Src, Size);
  return true;
}

bool HandleFault(uint64_t* PC) {
  return false;
}
#endif
} // namespace FEXCore::GuestCodeRead
