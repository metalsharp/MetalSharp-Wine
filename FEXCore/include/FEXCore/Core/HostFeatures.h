// SPDX-License-Identifier: MIT
#pragma once

#include <FEXCore/fextl/vector.h>
#include <cstdint>

namespace FEXCore {

/**
 * @brief Backend features that change how codegen is generated from IR
 *
 * Specifically things that affect the IR->Codegen process
 * Not the x86->IR process
 */
struct HostFeatures {
  // Changes code generation slightly.
  enum class HostTypeEnum : uint32_t {
    Unknown,
    Linux,
    Wow64,
    Arm64ec,
  };

  // Where the JIT reads the current processor number for RDTSCP, RDPID and CPUID.
  enum class CPUIndexSourceEnum : uint32_t {
    // None: Linux asks the kernel through getcpu. On Windows (Wine) the JIT calls GetCurrentProcessorNumber, which is
    // too slow to advertise RDTSCP and RDPID in CPUID, but keeps programs that execute them anyway from faulting.
    None,
    // Windows keeps the processor number in TPIDRRO_EL0.
    TPIDRRO,
    // macOS keeps it in the low 12 bits of TPIDR_EL0, the value pthread_cpu_number_np returns.
    // This is not documented by Apple, so it is only used after a startup check of the convention.
    TPIDR_Low12,
  };

  [[nodiscard]]
  bool SupportsCPUIndex() const {
    return CPUIndexSource != CPUIndexSourceEnum::None;
  }

  // Whether or not the host supports any kind of SVE implementation.
  [[nodiscard]]
  bool SupportsSVE() const {
    return SupportsSVE128 || SupportsSVE256;
  }

  [[nodiscard]]
  uint32_t DCacheSize() const {
    return 4 << DCacheLineLog2;
  }

  struct CacheHash {
    uint64_t HostFeaturesHash;
    HostTypeEnum HostType;
  };

  [[nodiscard]]
  CacheHash HashForCaching() const {
    static_assert(offsetof(HostFeatures, HostType) == 8);

    CacheHash Result {};
    memcpy(&Result.HostFeaturesHash, this, sizeof(uint64_t));
    Result.HostType = HostType;

    return Result;
  }

  // Affects codegen and is basically machine description.
  uint32_t DCacheLineLog2              : 4 {};
  uint32_t SupportsCacheMaintenanceOps : 1 {};
  uint32_t SupportsAES                 : 1 {};
  uint32_t SupportsCRC                 : 1 {};
  uint32_t SupportsCLZERO              : 1 {};
  uint32_t SupportsAtomics             : 1 {};
  uint32_t SupportsRCPC                : 1 {};
  uint32_t SupportsTSOImm9             : 1 {};
  uint32_t SupportsRAND                : 1 {};
  uint32_t SupportsAVX                 : 1 {};
  uint32_t SupportsSVE128              : 1 {};
  uint32_t SupportsSVE256              : 1 {};
  uint32_t SupportsSHA                 : 1 {};
  uint32_t SupportsPMULL_128Bit        : 1 {};
  uint32_t SupportsCSSC                : 1 {};
  uint32_t SupportsFCMA                : 1 {};
  uint32_t SupportsFlagM               : 1 {};
  uint32_t SupportsFlagM2              : 1 {};
  uint32_t SupportsRPRES               : 1 {};
  uint32_t SupportsPreserveAllABI      : 1 {};
  uint32_t SupportsAES256              : 1 {};
  uint32_t SupportsSVEBitPerm          : 1 {};
  CPUIndexSourceEnum CPUIndexSource   : 2 {};
  uint32_t SupportsFRINTTS             : 1 {};
  uint32_t SupportsECV                 : 1 {};
  uint32_t SupportsWFXT                : 1 {};
  uint32_t Supports3DNow               : 1 {};
  uint32_t SupportsSSE4a               : 1 {};
  uint32_t SupportsMOPS                : 1 {};
  uint32_t SupportsI8MM                : 1 {};
  uint32_t SupportsDotProd             : 1 {};
  uint32_t PreferZVAForVZero           : 1 {};
  uint32_t SupportsAFP                 : 1 {};
  uint32_t SupportsFloatExceptions     : 1 {};
  // Apple's x86 parity/adjust flag extension (APFLG): flag-setting instructions also compute x86 PF and AF into
  // NZCV bits 26 and 27, and FEX keeps PF/AF there instead of in REG_PF/REG_AF. Independent of SupportsAFP: a
  // core with FEAT_AFP uses both.
  uint32_t SupportsAPFLG : 1 {};
  // ARM64EC lazy FEAT_AFP codegen (blocks guard FPCR.NEP|AH on demand).
  uint32_t LazyAFP : 1 {};
  // The frontend handles a synchronous fault from the JIT without faulting first (Pointers.SynchronousExceptionHandler).
  uint32_t SupportsFaultFreeSynchronousFaults : 1 {};
  // Flag if this is InstCountCI
  uint32_t IsInstCountCI : 1 {};  // [36]
  uint32_t SupportsSHA3        : 1 {};  // [37]
  uint32_t SupportsHardwareTSO : 1 {};  // [38]
  uint32_t pad                 : 20 {}; // [63:44]

  // This affects codegen, but it isn't machine state
  HostTypeEnum HostType {};

  // MIDR information
  // Also used for determining number of CPU cores for CPUID
  fextl::vector<uint32_t> CPUMIDRs;

  // The Linux PID of this process. Useful for punching through perf-top information.
  uint32_t ProcessPID {};
  uint32_t pad2 {};

  // Wine on hosts that can't map the low 4GB (macOS without the remapping entitlement) moves
  // KUSER_SHARED_DATA away from 0x7ffe0000. Constant-address guest loads from that page are
  // rebased by this delta at JIT time; other accesses are emulated by Wine's fault handler.
  uint64_t KUSERSharedDataDelta {};
};
} // namespace FEXCore
