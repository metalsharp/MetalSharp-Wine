// SPDX-License-Identifier: MIT
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <csignal>

namespace FEXCore {
namespace Core {
  struct InternalThreadState;

  enum SignalNumber {
#ifndef _WIN32
    FAULT_SIGSEGV = SIGSEGV,
    FAULT_SIGTRAP = SIGTRAP,
    FAULT_SIGILL = SIGILL,
    FAULT_SIGFPE = SIGFPE,
#else
    FAULT_SIGSEGV = 11,
    FAULT_SIGTRAP = 5,
    FAULT_SIGILL = 4,
    FAULT_SIGFPE = 8,
#endif
  };
} // namespace Core

namespace Detail {
template<unsigned Bits>
constexpr int32_t SignExtendLeafOffset(uint32_t Value) {
  static_assert(Bits > 0 && Bits < 32);
  constexpr uint32_t SignBit = 1U << (Bits - 1U);
  return static_cast<int32_t>((Value ^ SignBit) - SignBit);
}

// Allowed destination registers for pure-integer ARM64EC Direct leaves:
//   - x0..x3 (argument/return scratch)
//   - x8..x12, x15 (ARM64EC caller-saved integer scratch; excludes x13/x14 which hold
//     DirectCallECLeaf fault-replay state, x16/x17 which hold IP0/CallRetSP, x18 TEB,
//     and x19..x30 callee-saved/SRA/LR)
//   - r31 only when encoded as XZR (never SP)
constexpr bool IsAllowedDirectLeafWriteReg(uint32_t Reg, bool Reg31IsXZR) {
  if (Reg == 31U) {
    return Reg31IsXZR;
  }
  return Reg <= 3U || (Reg >= 8U && Reg <= 12U) || Reg == 15U;
}

constexpr bool VerifyArm64ECPureLeafNonBranchInsn(uint32_t Insn) {
  // Reject any FP / SIMD / SVE encoding immediately.
  const uint32_t Op0 = (Insn >> 25U) & 0xFU;
  if ((Op0 & 0x7U) == 0x7U || Op0 == 0x2U) {
    return false;
  }

  // Safe hint / barrier instructions (no register writes, no SP access, no calls/traps).
  if (Insn == 0xD503201FU ||                 // nop
      (Insn & 0xFFFFF0FFU) == 0xD503305FU || // clrex
      (Insn & 0xFFFFF0FFU) == 0xD503309FU || // dsb
      (Insn & 0xFFFFF0FFU) == 0xD50330BFU || // dmb
      (Insn & 0xFFFFF0FFU) == 0xD50330DFU) { // isb
    return true;
  }

  // PC-relative addressing: ADR / ADRP
  if ((Insn & 0x1F000000U) == 0x10000000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Add/Subtract (immediate): Rn==31 is SP; Rd==31 is SP unless S==1 (ADDS/SUBS -> XZR).
  if ((Insn & 0x1F800000U) == 0x11000000U) {
    const uint32_t Rn = (Insn >> 5U) & 0x1FU;
    const uint32_t Rd = Insn & 0x1FU;
    const bool SetsFlags = ((Insn >> 29U) & 1U) != 0;
    return Rn != 31U && IsAllowedDirectLeafWriteReg(Rd, SetsFlags);
  }

  // Logical (immediate): Rn==31 is XZR; Rd==31 is SP unless opc==3 (ANDS -> XZR).
  if ((Insn & 0x1F800000U) == 0x12000000U) {
    const uint32_t Opc = (Insn >> 29U) & 3U;
    const uint32_t Rd = Insn & 0x1FU;
    return IsAllowedDirectLeafWriteReg(Rd, Opc == 3U);
  }

  // Move wide (immediate): MOVN/MOVZ/MOVK (opc != 1).
  if ((Insn & 0x1F800000U) == 0x12800000U) {
    const uint32_t Opc = (Insn >> 29U) & 3U;
    return Opc != 1U && IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Bitfield: SBFM / BFM / UBFM (opc != 3).
  if ((Insn & 0x1F800000U) == 0x13000000U) {
    const uint32_t Opc = (Insn >> 29U) & 3U;
    return Opc != 3U && IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Extract: EXTR.
  if ((Insn & 0x1F800000U) == 0x13800000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Logical (shifted register): AND/BIC/ORR/ORN/EOR/EON/ANDS/BICS.
  if ((Insn & 0x1F000000U) == 0x0A000000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Add/Subtract (shifted register): Rn/Rm/Rd==31 are XZR.
  if ((Insn & 0x1F200000U) == 0x0B000000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Add/Subtract (extended register): Rn==31 is SP; Rd==31 is SP unless S==1.
  if ((Insn & 0x1F200000U) == 0x0B200000U) {
    const uint32_t Rn = (Insn >> 5U) & 0x1FU;
    const uint32_t Rd = Insn & 0x1FU;
    const bool SetsFlags = ((Insn >> 29U) & 1U) != 0;
    return Rn != 31U && IsAllowedDirectLeafWriteReg(Rd, SetsFlags);
  }

  // Add/Subtract with carry: ADC/ADCS/SBC/SBCS.
  if ((Insn & 0x1FE0FC00U) == 0x1A000000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Conditional compare (register / immediate): writes NZCV only.
  if ((Insn & 0x1FE00C10U) == 0x1A400000U || (Insn & 0x1FE00C10U) == 0x1A400800U) {
    return true;
  }

  // Conditional select: CSEL/CSINC/CSINV/CSNEG (includes CSET/CINC).
  if ((Insn & 0x1FE00800U) == 0x1A800000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Data-processing (2-source): UDIV/SDIV/LSLV/LSRV/ASRV/RORV.
  if ((Insn & 0x5FE00000U) == 0x1AC00000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Data-processing (1-source): RBIT/REV/CLZ/CLS.
  if ((Insn & 0x5FE00000U) == 0x5AC00000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // Data-processing (3-source): MADD/MSUB/SMADDL/UMADDL/SMULH/UMULH.
  if ((Insn & 0x1F000000U) == 0x1B000000U) {
    return IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // GPR Load/Store register (unsigned immediate), V==0 (bit 26 must be 0).
  if ((Insn & 0x3F000000U) == 0x39000000U) {
    const uint32_t Rn = (Insn >> 5U) & 0x1FU;
    if (Rn == 31U) {
      return false;
    }
    const uint32_t Size = (Insn >> 30U) & 3U;
    const uint32_t Opc = (Insn >> 22U) & 3U;
    const bool IsStoreOrPrfm = (Opc == 0U) || (Size == 3U && Opc == 2U);
    return IsStoreOrPrfm || IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  // GPR Load/Store register (unscaled / pre / post / reg-offset / LSE atomic), V==0 (bit 26 must be 0).
  if ((Insn & 0x3F000000U) == 0x38000000U) {
    const uint32_t Rn = (Insn >> 5U) & 0x1FU;
    if (Rn == 31U) {
      return false;
    }
    const uint32_t Rt = Insn & 0x1FU;
    const uint32_t Opc = (Insn >> 22U) & 3U;
    const uint32_t Sub = (Insn >> 10U) & 3U;
    if (((Insn >> 21U) & 1U) != 0) {
      if (Sub == 2U) {
        const uint32_t Size = (Insn >> 30U) & 3U;
        const bool IsStoreOrPrfm = (Opc == 0U) || (Size == 3U && Opc == 2U);
        return IsStoreOrPrfm || IsAllowedDirectLeafWriteReg(Rt, true);
      }
      if (Sub == 0U) {
        return IsAllowedDirectLeafWriteReg(Rt, true); // LSE atomic
      }
      return false;
    }
    if (Sub == 2U) {
      return false; // unprivileged LDTR/STTR
    }
    if ((Sub == 1U || Sub == 3U) && !IsAllowedDirectLeafWriteReg(Rn, false)) {
      return false; // pre/post-index writeback to Rn
    }
    const uint32_t Size = (Insn >> 30U) & 3U;
    const bool IsStoreOrPrfm = (Opc == 0U) || (Size == 3U && Opc == 2U);
    return IsStoreOrPrfm || IsAllowedDirectLeafWriteReg(Rt, true);
  }

  // GPR Load/Store exclusive / load-acquire / store-release / LSE CAS (bit 26 == 0).
  if ((Insn & 0x3F000000U) == 0x08000000U) {
    const uint32_t Rn = (Insn >> 5U) & 0x1FU;
    if (Rn == 31U) {
      return false;
    }
    const uint32_t Rt = Insn & 0x1FU;
    const uint32_t Rs = (Insn >> 16U) & 0x1FU;
    if ((Insn & 0x3FA07C00U) == 0x08A07C00U) {
      return IsAllowedDirectLeafWriteReg(Rs, true); // LSE CAS/CASA/CASL/CASAL
    }
    const bool O2 = ((Insn >> 23U) & 1U) != 0;
    const bool L = ((Insn >> 22U) & 1U) != 0;
    const bool O1 = ((Insn >> 21U) & 1U) != 0;
    const bool O0 = ((Insn >> 15U) & 1U) != 0;
    if (O1) {
      return false;
    }
    if (!O2) {
      return L ? IsAllowedDirectLeafWriteReg(Rt, true) : IsAllowedDirectLeafWriteReg(Rs, true);
    }
    if (O0) {
      return !L || IsAllowedDirectLeafWriteReg(Rt, true); // LDAR / STLR
    }
    return false;
  }

  // GPR Load/Store pair (LDP/STP/LDNP/STNP), V==0.
  if ((Insn & 0x3E000000U) == 0x28000000U) {
    const uint32_t Rn = (Insn >> 5U) & 0x1FU;
    if (Rn == 31U) {
      return false;
    }
    const uint32_t Mode = (Insn >> 23U) & 3U;
    if ((Mode == 1U || Mode == 3U) && !IsAllowedDirectLeafWriteReg(Rn, false)) {
      return false;
    }
    const bool IsLoad = ((Insn >> 22U) & 1U) != 0;
    if (IsLoad) {
      const uint32_t Rt = Insn & 0x1FU;
      const uint32_t Rt2 = (Insn >> 10U) & 0x1FU;
      return IsAllowedDirectLeafWriteReg(Rt, true) && IsAllowedDirectLeafWriteReg(Rt2, true);
    }
    return true;
  }

  // GPR Load register (literal), V==0 (bit 26 must be 0).
  if ((Insn & 0x3F000000U) == 0x18000000U) {
    const uint32_t Opc = (Insn >> 30U) & 3U;
    return Opc == 3U || IsAllowedDirectLeafWriteReg(Insn & 0x1FU, true);
  }

  return false;
}
} // namespace Detail

// Bounded runtime ARM64 pure-leaf instruction verifier for DirectCallECLeaf0Arg/1Arg.
// Returns verified byte length (multiple of 4) on success, or 0 if any instruction
// violates pure-GPR leaf invariants (FP/SIMD/SVE, SP access, calls/traps, out-of-range
// branches, disallowed register writes, or missing canonical `ret` within MaxInsns).
inline size_t VerifyArm64ECPureLeaf(const uint32_t* Insns, size_t MaxInsns = 64) {
  if (!Insns || MaxInsns == 0) {
    return 0;
  }

  size_t MaxReachableIdx = 0;
  bool SawRet = false;

  for (size_t Idx = 0; Idx < MaxInsns; ++Idx) {
    const uint32_t Insn = Insns[Idx];
    bool IsUncondTerminator = false;

    if (Insn == 0xD65F03C0U) {
      SawRet = true;
      IsUncondTerminator = true;
    } else if ((Insn & 0xFC000000U) == 0x14000000U) {
      const int32_t Off = Detail::SignExtendLeafOffset<26>(Insn & 0x03FFFFFFU);
      const int64_t Target = static_cast<int64_t>(Idx) + Off;
      if (Target < 0 || Target >= static_cast<int64_t>(MaxInsns)) {
        return 0;
      }
      MaxReachableIdx = std::max(MaxReachableIdx, static_cast<size_t>(Target));
      IsUncondTerminator = true;
    } else if ((Insn & 0xFF000010U) == 0x54000000U || (Insn & 0x7E000000U) == 0x34000000U) {
      const int32_t Off = Detail::SignExtendLeafOffset<19>((Insn >> 5U) & 0x7FFFFU);
      const int64_t Target = static_cast<int64_t>(Idx) + Off;
      if (Target < 0 || Target >= static_cast<int64_t>(MaxInsns)) {
        return 0;
      }
      MaxReachableIdx = std::max(MaxReachableIdx, static_cast<size_t>(Target));
    } else if ((Insn & 0x7E000000U) == 0x36000000U) {
      const int32_t Off = Detail::SignExtendLeafOffset<14>((Insn >> 5U) & 0x3FFFU);
      const int64_t Target = static_cast<int64_t>(Idx) + Off;
      if (Target < 0 || Target >= static_cast<int64_t>(MaxInsns)) {
        return 0;
      }
      MaxReachableIdx = std::max(MaxReachableIdx, static_cast<size_t>(Target));
    } else if (!Detail::VerifyArm64ECPureLeafNonBranchInsn(Insn)) {
      return 0;
    }

    if (IsUncondTerminator && Idx >= MaxReachableIdx) {
      return SawRet ? ((Idx + 1) * sizeof(uint32_t)) : 0;
    }
  }

  return 0;
}

struct Arm64ECFastLeafAddresses {
  uint64_t DirectCallECLeaf0Arg {};
  uint64_t DirectCallECLeaf1Arg {};
  uint64_t DirectCallECLeafAfterCall {};
  uint64_t FastLeafQPC {};
  uint64_t FastLeafQPCFaultPC {};
  uint64_t FastLeafEnterCS {};
  uint64_t FastLeafEnterCSFaultPC {};
  uint64_t FastLeafLeaveCS {};
  uint64_t FastLeafLeaveCSFaultPC {};
  uint64_t FastLeafLeaveCSWriteFaultPC {};
  uint64_t LeafFallbackEC {};
};

template<typename DirectLeafLookupFn>
inline bool TryReplayArm64ECFastLeafFault(const Arm64ECFastLeafAddresses& Addrs, uint64_t& Pc, uint64_t Lr, uint64_t& X0, uint64_t& X9,
                                          uint64_t& X17, uint64_t X13, uint64_t X14, uint64_t SavedCallRetSP, bool InSimulation,
                                          DirectLeafLookupFn&& IsPcInRegisteredDirectLeaf) {
  if (!Addrs.LeafFallbackEC) {
    return false;
  }

  if (Pc == Addrs.FastLeafQPCFaultPC || Pc == Addrs.FastLeafEnterCSFaultPC || Pc == Addrs.FastLeafLeaveCSFaultPC ||
      Pc == Addrs.FastLeafLeaveCSWriteFaultPC) {
    Pc = Addrs.LeafFallbackEC;
    return true;
  }

  if (InSimulation && Addrs.DirectCallECLeafAfterCall && Lr == Addrs.DirectCallECLeafAfterCall && X14 != 0 &&
      IsPcInRegisteredDirectLeaf(Pc, X14)) {
    X0 = X13;
    X9 = X14;
    X17 = SavedCallRetSP;
    Pc = Addrs.LeafFallbackEC;
    return true;
  }

  return false;
}

// Replay a fault on the single `str x11, [x0]` instruction of an inlined JIT FastLeaf_QPC site.
// Inline QPC emits a GuestOpcodes marker mapping that exact 4-byte store instruction to
// FastQPCNativeECAddr (which is native ARM64EC code, never a JIT-translated x86 RIP). At that
// instruction x0, x23 (guest RSP with NextRIP at [x23]), x17 (CallRetSP), x8 (RAX), and sp
// (EmulatorStackBase) are all untouched, so redirecting to LeafFallbackEC with x9 = FastQPCNativeECAddr
// replays cleanly into real #RtlQueryPerformanceCounter with exact Windows SEH/VEH semantics.
inline bool TryReplayArm64ECInlineQPCFault(const Arm64ECFastLeafAddresses& Addrs, uint64_t& Pc, uint64_t& X9,
                                           uint64_t RestoredGuestRIP, uint64_t FastQPCNativeECAddr, bool InSimulation,
                                           bool IsInCodeBuffer) {
  if (!InSimulation || !IsInCodeBuffer || !Addrs.LeafFallbackEC || !FastQPCNativeECAddr) {
    return false;
  }
  if (RestoredGuestRIP != FastQPCNativeECAddr) {
    return false;
  }
  X9 = FastQPCNativeECAddr;
  Pc = Addrs.LeafFallbackEC;
  return true;
}

struct SignalDelegatorConfig {
  using SRAIndexMapping = std::array<uint8_t, 16>;

  // Dispatcher information
  uint64_t DispatcherBegin;
  uint64_t DispatcherEnd;

  // Dispatcher entrypoint.
  uint64_t AbsoluteLoopTopAddress {};
  uint64_t AbsoluteLoopTopAddressFillSRA {};

  // Signal return pointers.
  uint64_t SignalHandlerReturnAddress {};
  uint64_t SignalHandlerReturnAddressRT {};

  // Pause handlers.
  uint64_t PauseReturnInstruction {};
  uint64_t ThreadPauseHandlerAddressSpillSRA {};
  uint64_t ThreadPauseHandlerAddress {};

  // Stop handlers.
  uint64_t ThreadStopHandlerAddressSpillSRA;
  uint64_t ThreadStopHandlerAddress {};

  // SRA information.
  uint16_t SRAGPRCount;
  uint16_t SRAFPRCount;

  // SRA index mapping.
  SRAIndexMapping SRAGPRMapping;
  SRAIndexMapping SRAFPRMapping;

  // ARM64EC fast-leaf stub entry & fault-replay markers (populated on ARM64EC).
  Arm64ECFastLeafAddresses Arm64ECFastLeaves {};
};

class SignalDelegator {
public:
  virtual ~SignalDelegator() = default;

  void SetConfig(const SignalDelegatorConfig& Config) {
    this->Config = Config;
  }

  const SignalDelegatorConfig& GetConfig() const {
    return Config;
  }

  virtual uintptr_t GetThunkCallbackRET() const {
    return 0;
  }

protected:
  SignalDelegatorConfig Config;
};
} // namespace FEXCore
