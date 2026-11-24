// SPDX-License-Identifier: MIT
#pragma once
#include <cstddef>
#include <cstdint>

enum class FEXUnixLibFunctions : uint32_t {
  SetHardwareTSOControl,
  SetKernelUnalignedAtomicControl,
  Madvise,
  SetVMAName,
  GetSHMStatsVMA,
  DeleteSHMStatsFile,
  MapFile,
  GetPID,
  EnableMapJit,
  JITWriteProtect,
  ProbeCPUIndexInTPIDR,
  EnableAPFLG,
  SetAPFLGControl,
  MAX,
};

// Structures for passing arguments to unix library handlers.
// This must match between wow64, arm64ec, and Linux.
struct FEXUnixLib_SetHardwareTSOControlArgs {
  bool Enable;
};
static_assert(sizeof(FEXUnixLib_SetHardwareTSOControlArgs) == 1);

struct FEXUnixLib_SetAPFLGControlArgs {
  bool Enable;
};
static_assert(sizeof(FEXUnixLib_SetAPFLGControlArgs) == 1);

// These match the prctl flag values for PR_ARM64_SET_UNALIGN_ATOMIC
static constexpr uint64_t FEX_UNALIGN_ATOMIC_EMULATE = 1ULL << 0;
static constexpr uint64_t FEX_UNALIGN_ATOMIC_BACKPATCH = 1ULL << 1;
static constexpr uint64_t FEX_UNALIGN_ATOMIC_STRICT_SPLIT_LOCKS = 1ULL << 2;

struct FEXUnixLib_SetKernelUnalignedAtomicControl {
  uint64_t Flags;
};
static_assert(sizeof(FEXUnixLib_SetKernelUnalignedAtomicControl) == 8);

struct FEXUnixLib_Madvise {
  const void* Addr;
  size_t Size;
  int32_t Advise;
  uint32_t pad;
};
static_assert(sizeof(FEXUnixLib_Madvise) == 24);

struct FEXUnixLib_SetVMAName {
  const void* Addr;
  size_t Size;
  const char* Name;
};
static_assert(sizeof(FEXUnixLib_SetVMAName) == 24);

struct FEXUnixLib_GetSHMStatsVMA {
  void* SHMBase;
  uint32_t MapSize;
  uint32_t MaxSize;
};
static_assert(sizeof(FEXUnixLib_GetSHMStatsVMA) == 16);

struct FEXUnixLib_MapFile {
  int32_t FD;
  uint64_t MapSize;
  void* Result;
};
static_assert(sizeof(FEXUnixLib_MapFile) == 24);

static constexpr uint32_t FEX_UNIXLIB_QUERY_MAGIC = 0x46455851U; // "FEXQ"

struct FEXUnixLib_GetPID {
  uint32_t Result;
};
static_assert(sizeof(FEXUnixLib_GetPID) == 4);

// Backwards-compatible capability query passed through GetPID: older companion
// .so libraries only write the 4-byte Result (PID) and leave MaxFunction == 0.
struct FEXUnixLib_GetPIDQuery {
  uint32_t Result;
  uint32_t MaxFunction;
};
static_assert(sizeof(FEXUnixLib_GetPIDQuery) == 8);
static_assert(offsetof(FEXUnixLib_GetPIDQuery, Result) == offsetof(FEXUnixLib_GetPID, Result));

struct FEXUnixLib_JITWriteProtect {
  bool Enable;
};
static_assert(sizeof(FEXUnixLib_JITWriteProtect) == 1);

// Checks, on macOS, that the low 12 bits of TPIDR_EL0 hold the processor number pthread_cpu_number_np returns.
struct FEXUnixLib_ProbeCPUIndexInTPIDR {
  // In: the number of processors Wine reports.
  uint32_t NumCPUs;
};
static_assert(sizeof(FEXUnixLib_ProbeCPUIndexInTPIDR) == 4);
