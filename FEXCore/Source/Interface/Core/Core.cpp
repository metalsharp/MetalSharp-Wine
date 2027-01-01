// SPDX-License-Identifier: MIT
/*
$info$
category: glue ~ Logic that binds various parts together
meta: glue|driver ~ Emulation mainloop related glue logic
tags: glue|driver
desc: Glues Frontend, OpDispatcher and IR Opts & Compilation, LookupCache, Dispatcher and provides the Execution loop entrypoint
$end_info$
*/

#include <cstdint>
#include <cstring>
#ifdef ZYDIS_DISASSEMBLER
#include <Zydis/Zydis.h>
#endif
#include "Interface/Core/ArchHelpers/Arm64Emitter.h"
#include "Interface/Core/LookupCache.h"
#include "Interface/Core/CPUBackend.h"
#include "Interface/Core/CPUID.h"
#include "Interface/Core/Frontend.h"
#include "Interface/Core/OpcodeDispatcher.h"
#include "Interface/Core/JIT/JITClass.h"
#include "Interface/Core/Dispatcher/Dispatcher.h"
#include "Interface/Core/X86Tables/X86Tables.h"
#include <Interface/GDBJIT/GDBJIT.h>
#include "Interface/IR/IR.h"
#include "Interface/IR/IREmitter.h"
#include "Interface/IR/Passes/RegisterAllocationPass.h"
#include "Interface/IR/Passes.h"
#include "Interface/IR/PassManager.h"
#include "Interface/IR/RegisterAllocationData.h"
#include "Utils/Allocator.h"
#include "Utils/Allocator/HostAllocator.h"
#include "Utils/crc32.h"
#include <FEXCore/Utils/SpinWaitLock.h>
#include "Utils/variable_length_integer.h"

#ifndef _WIN32
#include <sys/mman.h>
#endif

#include <FEXCore/Config/Config.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/Thunks.h>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/HLE/SourcecodeResolver.h>
#include <FEXCore/Utils/Allocator.h>
#include <FEXCore/Utils/Event.h>
#include <FEXCore/Utils/File.h>
#include <FEXCore/Utils/GuestCodeRead.h>
#include <FEXCore/Utils/LogManager.h>
#include "FEXCore/Utils/SignalScopeGuards.h"
#include <FEXCore/Utils/Threads.h>
#include <FEXCore/Utils/Profiler.h>
#include <FEXCore/Utils/SHMStats.h>
#include <FEXCore/fextl/fmt.h>
#include <FEXCore/fextl/memory.h>
#include <FEXCore/fextl/set.h>
#include <FEXCore/fextl/sstream.h>
#include <FEXCore/fextl/vector.h>
#include <FEXHeaderUtils/Syscalls.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <fcntl.h>
#include <functional>
#include <mutex>
#include <queue>
#include <shared_mutex>
#include <signal.h>
#include <stdio.h>
#include <string_view>
#include <sys/stat.h>
#include <type_traits>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <xxhash.h>

namespace FEXCore::Context {
ContextImpl::ContextImpl(const FEXCore::HostFeatures& Features)
  : HostFeatures {Features}
  , CPUID {this}
  , CodeCache {*this} {
  if (!Config.Is64BitMode()) {
    // When operating in 32-bit mode, the virtual memory we care about is only the lower 32-bits.
    Config.VirtualMemSize = 1ULL << 32;
  }

  if (Config.BlockJITNaming() || Config.GlobalJITNaming() || Config.LibraryJITNaming()) {
    // Only initialize symbols file if enabled. Ensures we don't pollute /tmp with empty files.
    Symbols.InitFile(Features.ProcessPID);
  }

  uint64_t FrequencyCounter = FEXCore::GetCycleCounterFrequency();
  if (FrequencyCounter && FrequencyCounter < FEXCore::Context::TSC_SCALE_MAXIMUM && Config.SmallTSCScale()) {
    // Scale TSC until it is at the minimum required.
    while (FrequencyCounter < FEXCore::Context::TSC_SCALE_MAXIMUM) {
      FrequencyCounter <<= 1;
      ++Config.TSCScale;
    }
  }

  // Track atomic TSO emulation configuration.
  SupportsHardwareTSO = HostFeatures.SupportsHardwareTSO;
  UpdateAtomicTSOEmulationConfig();

#ifndef _WIN32
  // Check if the kernel supports getrandom().
  uint64_t Probe {};
  HostRNGAvailable = FHU::Syscalls::getrandom(&Probe, sizeof(Probe), 0) == sizeof(Probe);
#else
  HostRNGAvailable = true;
#endif

#ifdef ARCHITECTURE_arm64ec
  HostFeatures.LazyAFP = HostFeatures.SupportsAFP;
#else
  if (!HostFeatures.SupportsAFP) {
    HostFeatures.LazyAFP = false;
  }
#endif
}

static inline void HashMix(uint64_t& H, uint64_t V) {
  H ^= V;
  H *= 0xff51afd7ed558ccdULL;
  H ^= H >> 32;
}

// Returns false if the code can't be read (any more).
static bool HashGuestRange(uint64_t& H, uint64_t Entry, uint64_t Size) {
  HashMix(H, Entry);
  HashMix(H, Size);
  const auto* P = reinterpret_cast<const uint8_t*>(Entry);
  while (Size) {
    uint64_t Words[32] {};
    const auto Length = std::min<uint64_t>(Size, sizeof(Words));
    if (!GuestCodeRead::Read(Words, P, Length)) {
      return false;
    }
    for (uint64_t i = 0; i * 8 < Length; ++i) {
      HashMix(H, Words[i]);
    }
    P += Length;
    Size -= Length;
  }
  return true;
}

// Returns 0 if the code can't be read (any more), like HashRanges below.
static uint64_t HashDecodedBlocks(const FEXCore::Frontend::Decoder::DecodedBlockInformation* BlockInfo) {
  uint64_t H = 0x9E3779B97F4A7C15ULL ^ BlockInfo->Blocks.size();
  // Writable code stores the x87 stack more often.
  HashMix(H, BlockInfo->WritableCode);
  for (const auto& Block : BlockInfo->Blocks) {
    if (!HashGuestRange(H, Block.Entry, Block.Size)) {
      return 0;
    }
    // Identical bytes can require different code after a page becomes volatile or loses executable permission.
    HashMix(H, Block.ForceFullSMCDetection);
    HashMix(H, static_cast<uint64_t>(Block.BlockStatus));
    HashMix(H, Block.FailExaminedSize);
    // A rejected entry has Size == 0, but its generated SMC check depends on the examined instruction bytes.
    // NOEXEC/PARTIAL_DECODE bytes may be inaccessible and must not be read here.
    if (!Block.Size && Block.FailExaminedSize &&
        (Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::INVALID_INST ||
         Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::UNIMPLEMENTED_INST) &&
        !HashGuestRange(H, Block.Entry, Block.FailExaminedSize)) {
      return 0;
    }
  }
  return H ? H : 1;
}

// Hash the stored guest byte ranges; the compile's decode policy is checked separately.
static uint64_t HashRanges(const fextl::vector<std::pair<uint64_t, uint32_t>>& Ranges) {
  uint64_t H = 0x9E3779B97F4A7C15ULL ^ Ranges.size();
  for (const auto& [Entry, Size] : Ranges) {
    if (!HashGuestRange(H, Entry, Size)) {
      return 0;
    }
  }
  return H ? H : 1;
}

ContextImpl::JITBlockInfo ContextImpl::GetBlockInfoFromHostPC(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC) const {
  uintptr_t BlockBegin = 0;
  if (Thread && Thread->CPUBackend) {
    BlockBegin = Thread->CPUBackend->FindBlockHeader(HostPC);
  }
  if (!BlockBegin) {
    BlockBegin = CodeCache.FindBlockHeaderInMappedCodeBuffer(HostPC);
  }
  if (!BlockBegin) {
    return {};
  }

  auto* InlineHeader = reinterpret_cast<CPU::CPUBackend::JITCodeHeader*>(BlockBegin);
  auto* InlineTail = reinterpret_cast<CPU::CPUBackend::JITCodeTail*>(BlockBegin + InlineHeader->OffsetToBlockTail);
  if (HostPC < BlockBegin || HostPC >= BlockBegin + InlineTail->Size) {
    return {};
  }

  return {InlineHeader, InlineTail};
}

bool ContextImpl::IsAddressInCurrentBlock(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC, uint64_t Address, uint64_t Size) {
  auto [_, InlineTail] = GetBlockInfoFromHostPC(Thread, HostPC);
  return InlineTail && (Address + Size > InlineTail->RIP && Address < InlineTail->RIP + InlineTail->GuestSize);
}

bool ContextImpl::IsCurrentBlockSingleInst(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC) {
  auto [_, InlineTail] = GetBlockInfoFromHostPC(Thread, HostPC);
  return InlineTail && InlineTail->SingleInst;
}

bool ContextImpl::IsLastVolatileBlock(FEXCore::Core::InternalThreadState* Thread, const CPU::CPUBackend::JITCodeTail* Tail) const {
  return Thread->VolatileEntryHost && GetBlockInfoFromHostPC(Thread, Thread->VolatileEntryHost).InlineTail == Tail;
}

uint64_t ContextImpl::GetGuestBlockEntry(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC) {
  auto [_, InlineTail] = GetBlockInfoFromHostPC(Thread, HostPC);
  if (InlineTail && IsLastVolatileBlock(Thread, InlineTail)) {
    return Thread->VolatileEntryRIP;
  }
  return InlineTail ? InlineTail->RIP : 0;
}

uint64_t ContextImpl::RestoreRIPFromHostPC(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC) {
  const auto Frame = Thread->CurrentFrame;
  auto [InlineHeader, InlineTail] = GetBlockInfoFromHostPC(Thread, HostPC);

  if (InlineHeader && InlineTail) {
    const uint64_t BlockBegin = reinterpret_cast<uint64_t>(InlineHeader);
    // Reconstruct RIP from JIT entries for this block.
    auto RIPEntry = reinterpret_cast<const uint8_t*>(BlockBegin + InlineHeader->OffsetToBlockTail + InlineTail->OffsetToRIPEntries);

    uint64_t StartingHostPC = BlockBegin;
    uint64_t StartingGuestRIP = InlineTail->RIP;

    if (IsLastVolatileBlock(Thread, InlineTail)) {
      // Shared volatile block: its tail names the slot it was first compiled for.
      StartingGuestRIP = Thread->VolatileEntryRIP;
    }

    for (uint32_t i = 0; i < InlineTail->NumberOfRIPEntries; ++i) {
      auto Offset = FEXCore::Utils::vl64pair::Decode(RIPEntry);
      RIPEntry += Offset.Size;
      if (HostPC >= (StartingHostPC + Offset.IntegerARMPC)) {
        // We are beyond this entry, keep going forward.
        StartingHostPC += Offset.IntegerARMPC;
        StartingGuestRIP += Offset.IntegerX86RIP;
      } else {
        // Passed where the Host PC is at. Break now.
        break;
      }
    }
    return StartingGuestRIP;
  }

  // Fallback to what is stored in the RIP currently.
  return Frame->State.rip;
}

uint32_t ContextImpl::ReconstructCompactedEFLAGS(FEXCore::Core::InternalThreadState* Thread, bool WasInJIT, const uint64_t* HostGPRs,
                                                 uint64_t PSTATE) {
  const auto Frame = Thread->CurrentFrame;
  uint32_t EFLAGS {};

  // Currently these flags just map 1:1 inside of the resulting value.
  for (size_t i = 0; i < FEXCore::Core::CPUState::NUM_EFLAG_BITS; ++i) {
    switch (i) {
    case X86State::RFLAG_CF_RAW_LOC:
    case X86State::RFLAG_PF_RAW_LOC:
    case X86State::RFLAG_AF_RAW_LOC:
    case X86State::RFLAG_TF_RAW_LOC:
    case X86State::RFLAG_ZF_RAW_LOC:
    case X86State::RFLAG_SF_RAW_LOC:
    case X86State::RFLAG_OF_RAW_LOC:
    case X86State::RFLAG_DF_RAW_LOC:
      // Intentionally do nothing.
      // These contain multiple bits which can corrupt other members when compacted.
      break;
    default: EFLAGS |= uint32_t {Frame->State.flags[i]} << i; break;
    }
  }

  uint32_t Packed_NZCV {};
  if (WasInJIT) {
    // If we were in the JIT then NZCV is in the CPU's PSTATE object.
    // Packed in to the same bit locations as RFLAG_NZCV_LOC.
    Packed_NZCV = PSTATE;

    if (!HostFeatures.SupportsAPFLG) {
      // If we were in the JIT then PF and AF are in registers.
      // Move them to the CPUState frame now.
      Frame->State.pf_raw = HostGPRs[CPU::REG_PF.Idx()];
      Frame->State.af_raw = HostGPRs[CPU::REG_AF.Idx()];
    }
  } else {
    // If we were not in the JIT then the NZCV state is stored in the CPUState RFLAG_NZCV_LOC.
    // SF/ZF/CF/OF are packed in a 32-bit value in RFLAG_NZCV_LOC.
    memcpy(&Packed_NZCV, &Frame->State.flags[X86State::RFLAG_NZCV_LOC], sizeof(Packed_NZCV));
  }

  uint32_t OF = (Packed_NZCV >> IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_OF_RAW_LOC)) & 1;
  uint32_t CF = (Packed_NZCV >> IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_CF_RAW_LOC)) & 1;
  uint32_t ZF = (Packed_NZCV >> IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_ZF_RAW_LOC)) & 1;
  uint32_t SF = (Packed_NZCV >> IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_SF_RAW_LOC)) & 1;

  // CF is inverted in our representation, undo the invert here.
  CF ^= 1;

  // Pack in to EFLAGS
  EFLAGS |= OF << X86State::RFLAG_OF_RAW_LOC;
  EFLAGS |= CF << X86State::RFLAG_CF_RAW_LOC;
  EFLAGS |= ZF << X86State::RFLAG_ZF_RAW_LOC;
  EFLAGS |= SF << X86State::RFLAG_SF_RAW_LOC;

  uint32_t PF, AF;
  if (HostFeatures.SupportsAPFLG) {
    // Apple APFLG: PF and AF are in NZCV bits 26 and 27, which the kernel also
    // reports in PSTATE.
    PF = (Packed_NZCV >> IR::OpDispatchBuilder::APFLG_PF_BIT) & 1;
    AF = (Packed_NZCV >> IR::OpDispatchBuilder::APFLG_AF_BIT) & 1;
  } else {
    // PF calculation is deferred, calculate it now.
    // Popcount the 8-bit flag and then extract the lower bit.
    uint32_t PFByte = Frame->State.pf_raw & 0xff;
    PF = std::popcount(PFByte ^ 1) & 1;

    // AF calculation is deferred, calculate it now.
    // XOR with PF byte and extract bit 4.
    AF = ((Frame->State.af_raw ^ PFByte) & (1 << 4)) ? 1 : 0;
  }
  EFLAGS |= PF << X86State::RFLAG_PF_RAW_LOC;
  EFLAGS |= AF << X86State::RFLAG_AF_RAW_LOC;

  uint8_t TFByte = Frame->State.flags[X86State::RFLAG_TF_RAW_LOC];
  EFLAGS |= (TFByte & 1) << X86State::RFLAG_TF_RAW_LOC;

  // DF is pretransformed, undo the transform from 1/-1 back to 0/1
  uint8_t DFByte = Frame->State.flags[X86State::RFLAG_DF_RAW_LOC];
  if (DFByte & 0x80) {
    EFLAGS |= 1 << X86State::RFLAG_DF_RAW_LOC;
  }

  return EFLAGS;
}

void ContextImpl::ReconstructXMMRegisters(const FEXCore::Core::InternalThreadState* Thread, __uint128_t* XMM_Low, __uint128_t* YMM_High) {
  const size_t MaximumRegisters = Config.Is64BitMode ? FEXCore::Core::CPUState::NUM_XMMS : 8;

  if (YMM_High != nullptr && HostFeatures.SupportsAVX) {
    const bool SupportsConvergedRegisters = HostFeatures.SupportsSVE256;

    if (SupportsConvergedRegisters) {
      ///< Output wants to de-interleave
      for (size_t i = 0; i < MaximumRegisters; ++i) {
        memcpy(&XMM_Low[i], &Thread->CurrentFrame->State.xmm.avx.data[i][0], sizeof(__uint128_t));
        memcpy(&YMM_High[i], &Thread->CurrentFrame->State.xmm.avx.data[i][2], sizeof(__uint128_t));
      }
    } else {
      ///< Matches what FEX wants with non-converged registers
      for (size_t i = 0; i < MaximumRegisters; ++i) {
        memcpy(&XMM_Low[i], &Thread->CurrentFrame->State.xmm.sse.data[i][0], sizeof(__uint128_t));
        memcpy(&YMM_High[i], &Thread->CurrentFrame->State.avx_high[i][0], sizeof(__uint128_t));
      }
    }
  } else {
    // Only support SSE, no AVX here, even if requested.
    memcpy(XMM_Low, Thread->CurrentFrame->State.xmm.sse.data, MaximumRegisters * sizeof(__uint128_t));
  }
}

void ContextImpl::SetXMMRegistersFromState(FEXCore::Core::InternalThreadState* Thread, const __uint128_t* XMM_Low, const __uint128_t* YMM_High) {
  const size_t MaximumRegisters = Config.Is64BitMode ? FEXCore::Core::CPUState::NUM_XMMS : 8;
  if (YMM_High != nullptr && HostFeatures.SupportsAVX) {
    const bool SupportsConvergedRegisters = HostFeatures.SupportsSVE256;

    if (SupportsConvergedRegisters) {
      ///< Output wants to de-interleave
      for (size_t i = 0; i < MaximumRegisters; ++i) {
        memcpy(&Thread->CurrentFrame->State.xmm.avx.data[i][0], &XMM_Low[i], sizeof(__uint128_t));
        memcpy(&Thread->CurrentFrame->State.xmm.avx.data[i][2], &YMM_High[i], sizeof(__uint128_t));
      }
    } else {
      ///< Matches what FEX wants with non-converged registers
      for (size_t i = 0; i < MaximumRegisters; ++i) {
        memcpy(&Thread->CurrentFrame->State.xmm.sse.data[i][0], &XMM_Low[i], sizeof(__uint128_t));
        memcpy(&Thread->CurrentFrame->State.avx_high[i][0], &YMM_High[i], sizeof(__uint128_t));
      }
    }
  } else {
    // Only support SSE, no AVX here, even if requested.
    memcpy(Thread->CurrentFrame->State.xmm.sse.data, XMM_Low, MaximumRegisters * sizeof(__uint128_t));
  }
}

void ContextImpl::SetFlagsFromCompactedEFLAGS(FEXCore::Core::InternalThreadState* Thread, uint32_t EFLAGS) {
  const auto Frame = Thread->CurrentFrame;
  for (size_t i = 0; i < FEXCore::Core::CPUState::NUM_EFLAG_BITS; ++i) {
    switch (i) {
    case X86State::RFLAG_OF_RAW_LOC:
    case X86State::RFLAG_CF_RAW_LOC:
    case X86State::RFLAG_ZF_RAW_LOC:
    case X86State::RFLAG_SF_RAW_LOC:
      // Intentionally do nothing.
      break;
    case X86State::RFLAG_AF_RAW_LOC:
      // AF stored in bit 4 in our internal representation. It is also
      // XORed with byte 4 of the PF byte, but we write that as zero here so
      // we don't need any special handling for that.
      Frame->State.af_raw = (EFLAGS & (1U << i)) ? (1 << 4) : 0;
      break;
    case X86State::RFLAG_PF_RAW_LOC:
      // PF is inverted in our internal representation.
      Frame->State.pf_raw = (EFLAGS & (1U << i)) ? 0 : 1;
      break;
    case X86State::RFLAG_DF_RAW_LOC:
      // DF is encoded as 1/-1
      Frame->State.flags[i] = (EFLAGS & (1U << i)) ? 0xff : 1;
      break;
    default: Frame->State.flags[i] = (EFLAGS & (1U << i)) ? 1 : 0; break;
    }
  }

  // Calculate packed NZCV. Note CF is inverted.
  uint32_t Packed_NZCV {};
  Packed_NZCV |= (EFLAGS & (1U << X86State::RFLAG_OF_RAW_LOC)) ? 1U << IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_OF_RAW_LOC) : 0;
  Packed_NZCV |= (EFLAGS & (1U << X86State::RFLAG_CF_RAW_LOC)) ? 0 : 1U << IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_CF_RAW_LOC);
  Packed_NZCV |= (EFLAGS & (1U << X86State::RFLAG_ZF_RAW_LOC)) ? 1U << IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_ZF_RAW_LOC) : 0;
  Packed_NZCV |= (EFLAGS & (1U << X86State::RFLAG_SF_RAW_LOC)) ? 1U << IR::OpDispatchBuilder::IndexNZCV(X86State::RFLAG_SF_RAW_LOC) : 0;
  if (HostFeatures.SupportsAPFLG) {
    // Apple APFLG: PF and AF live in NZCV bits 26 and 27.
    Packed_NZCV |= (EFLAGS & (1U << X86State::RFLAG_PF_RAW_LOC)) ? 1U << IR::OpDispatchBuilder::APFLG_PF_BIT : 0;
    Packed_NZCV |= (EFLAGS & (1U << X86State::RFLAG_AF_RAW_LOC)) ? 1U << IR::OpDispatchBuilder::APFLG_AF_BIT : 0;
  }
  memcpy(&Frame->State.flags[X86State::RFLAG_NZCV_LOC], &Packed_NZCV, sizeof(Packed_NZCV));

  // Reserved, Read-As-1, Write-as-1
  Frame->State.flags[X86State::RFLAG_RESERVED_LOC] = 1;
  // Interrupt Flag. Can't be written by CPL-3 userland.
  Frame->State.flags[X86State::RFLAG_IF_LOC] = 1;
}

bool ContextImpl::InitCore() {
  DiskCache.Init(this);

  if (CodeCache.IsGeneratingCache || FEXCore::Config::Get_ENABLECODECACHINGWIP()) {
    // Start with a larger code buffer to avoid resizes that would discard code
    StartMaximalCodeBuffer();
  }

  // Initialize the CPU core signal handlers & DispatcherConfig
  Dispatcher = FEXCore::CPU::Dispatcher::Create(this);

  // Set up the SignalDelegator config since core is initialized.
  SignalDelegation->SetConfig(Dispatcher->MakeSignalDelegatorConfig());

  if (Config.GdbServer) {
    // If gdbserver is enabled then this needs to be enabled.
    Config.NeedsPendingInterruptFaultCheck = true;
  }

  if constexpr (BLOCK_DEBUGGING) {
    // If the developer wants to do any single-stepping points or watch points.
    // Add them here.
    //
    // eg:
    // BlockDebuggerTracker.AllTargetSingleStep();
    // BlockDebuggerTracker.AddSingleStepTarget(0x14000'0000ULL);
    // BlockDebuggerTracker.AddWriteWatchPoint(0x420BA5ED);
  }

  return true;
}

void ContextImpl::HandleCallback(FEXCore::Core::InternalThreadState* Thread, uint64_t RIP) {
  static_cast<ContextImpl*>(Thread->CTX)->Dispatcher->ExecuteJITCallback(Thread->CurrentFrame, RIP);
}

void ContextImpl::ExecuteThread(FEXCore::Core::InternalThreadState* Thread) {
  // Update the thread pointer for Thunk return to the latest.
  Thread->CurrentFrame->Pointers.ThunkCallbackRet = SignalDelegation->GetThunkCallbackRET();

  Dispatcher->ExecuteDispatch(Thread->CurrentFrame);

  // If it is the parent thread that died then just leave
  // TODO: This doesn't make sense when the parent thread doesn't outlive its children
}

void ContextImpl::InitializeCompiler(FEXCore::Core::InternalThreadState* Thread) {
  Thread->OpDispatcher = fextl::make_unique<FEXCore::IR::OpDispatchBuilder>(this, Thread);
  Thread->OpDispatcher->SetMultiblock(Config.Multiblock);
  Thread->LookupCache = fextl::make_unique<FEXCore::LookupCache>(this);
  Thread->FrontendDecoder = fextl::make_unique<FEXCore::Frontend::Decoder>(Thread);
  Thread->PassManager = fextl::make_unique<FEXCore::IR::PassManager>(this);

  Thread->CurrentFrame->State.L1Pointer = Thread->LookupCache->GetL1Pointer();
  Thread->CurrentFrame->State.L1Mask = Thread->LookupCache->GetScaledL1PointerMask();

  Thread->CurrentFrame->Pointers.L2Pointer = Thread->LookupCache->GetPagePointer();

  Dispatcher->InitThreadPointers(Thread);

  // Create CPU backend
  Thread->CPUBackend = FEXCore::CPU::CreateArm64JITCore(this, Thread);

  // We finalize *after* the CPU backend is initialized, as the CPU backend will
  // provide necessary register information to the register allocation pass.
  Thread->PassManager->Finalize();
}

FEXCore::Core::InternalThreadState* ContextImpl::CreateThread(const FEXCore::Core::CPUState* NewThreadState) {
  FEXCore::Core::InternalThreadState* Thread = new FEXCore::Core::InternalThreadState {
    .CTX = this,
  };
  FEXCore::Allocator::VirtualName("FEXMem_ThreadState", Thread, sizeof(*Thread));

  // Copy over the new thread state to the new object
  if (NewThreadState) {
    memcpy(&Thread->CurrentFrame->State, NewThreadState, sizeof(FEXCore::Core::CPUState));
  }

  // Set up the thread manager state
  Thread->CurrentFrame->Thread = Thread;

  InitializeCompiler(Thread);

  Thread->CurrentFrame->State.DeferredSignalRefCount.Store(0);

  {
    std::lock_guard lk(ThreadListLock);
    ThreadList.emplace_back(Thread);
  }

  if (Config.BlockJITNaming() || Config.GlobalJITNaming() || Config.LibraryJITNaming()) {
    // Allocate a JIT symbol buffer only if enabled.
    Thread->SymbolBuffer = JITSymbols::AllocateBuffer();
  }

  return Thread;
}

void ContextImpl::DestroyThread(FEXCore::Core::InternalThreadState* Thread) {
  {
    std::lock_guard lk(ThreadListLock);
    auto It = std::find(ThreadList.begin(), ThreadList.end(), Thread);
    if (It != ThreadList.end()) {
      ThreadList.erase(It);
    }
  }
  FEXCore::Allocator::VirtualProtect(&Thread->InterruptFaultPage, sizeof(Thread->InterruptFaultPage),
                                     Allocator::ProtectOptions::Read | Allocator::ProtectOptions::Write);
  delete Thread;
}

#ifndef _WIN32
void ContextImpl::UnlockAfterFork(FEXCore::Core::InternalThreadState* LiveThread, bool Child) {
  DiskCache.UnlockAfterFork(LiveThread, Child);
  Allocator::UnlockAfterFork(LiveThread, Child);

  Profiler::PostForkAction(Child);
  if (Child) {
    if (CodeMapWriter) {
      CodeMapWriter->ResetAfterFork();
    }

    CodeInvalidationMutex.StealAndDropActiveLocks();
    if (Config.StrictInProcessSplitLocks) {
      StrictSplitLockMutex = 0;
    }
    // Only the forking thread survives in the child.
    ThreadListLock.StealAndDropActiveLocks();
    ThreadList.clear();
    ThreadList.emplace_back(LiveThread);
  } else {
    ThreadListLock.unlock();
    CodeInvalidationMutex.unlock();
    if (Config.StrictInProcessSplitLocks) {
      FEXCore::Utils::SpinWaitLock::unlock(&StrictSplitLockMutex);
    }
  }
}

void ContextImpl::LockBeforeFork(FEXCore::Core::InternalThreadState* Thread) {
  CodeInvalidationMutex.lock();
  ThreadListLock.lock();
  Allocator::LockBeforeFork(Thread);
  if (Config.StrictInProcessSplitLocks) {
    FEXCore::Utils::SpinWaitLock::lock(&StrictSplitLockMutex);
  }

  DiskCache.LockBeforeFork(Thread);
}
#endif

void ContextImpl::OnCodeBufferAllocated(const fextl::shared_ptr<CPU::CodeBuffer>& Buffer) {
  if (Config.GlobalJITNaming()) {
    Symbols.RegisterJITSpace(Buffer->GetBufferBase(), Buffer->TotalAllocationSize());
  }

  {
    std::scoped_lock lk {CodeBufferListLock};
    CodeBufferList.emplace_back(Buffer);
  }
}

void ContextImpl::ClearCodeCache(FEXCore::Core::InternalThreadState* Thread, bool NewCodeBuffer) {
  FEXCORE_PROFILE_INSTANT("ClearCodeCache");

  if (NewCodeBuffer) {
    // Allocate new CodeBuffer + L3 LookupCache and clear L1+L2 caches
    Thread->CPUBackend->ClearCache();
  } else {
    // Clear L1+L2 cache of this thread, and clear L3 cache across any threads using it
    auto lk = Thread->LookupCache->AcquireWriteLock();
    Thread->LookupCache->ClearCache(lk);
  }
  Allocator::VirtualDontNeed(Thread->CallRetStackBase, FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);
}

static void IRDumper(FEXCore::Core::InternalThreadState* Thread, IR::IREmitter* IREmitter, uint64_t GuestRIP) {
  FEXCore::File::File FD = FEXCore::File::File::GetStdERR();
  fextl::ostringstream out;
  auto NewIR = IREmitter->ViewIR();
  FEXCore::IR::Dump(&out, &NewIR);
  fextl::fmt::print(FD, "IR-ShouldDump-{} 0x{:x}:\n{}\n@@@@@\n", NewIR.PostRA() ? "post" : "pre", GuestRIP, out.str());
}

bool ContextImpl::CheckIfBlockIsCacheable(FEXCore::Core::InternalThreadState& Thread, uint64_t GuestRIP, uint64_t MaxInst) {
  return Thread.FrontendDecoder->CheckIfCacheable(Thread, reinterpret_cast<const uint8_t*>(GuestRIP), GuestRIP, MaxInst);
}

ContextImpl::GenerateIRResult
ContextImpl::GenerateIR(FEXCore::Core::InternalThreadState* Thread, uint64_t GuestRIP, bool ExtendedDebugInfo, uint64_t MaxInst) {
  FEXCORE_PROFILE_SCOPED("GenerateIR");

  Thread->OpDispatcher->ResetWorkingList();

  uint64_t TotalInstructions {0};
  uint64_t TotalInstructionsLength {0};

  bool HasCustomIR {};

  const bool WantsDiskCachePatching = (DiskCache.IsReadingDiskCache() || DiskCache.IsWritingDiskCache()) &&
                                      (Thread->FrontendDecoder->IsCurrentBlockFileBacked() || DiskCache.IsAnonCachingEnabled());

  if (HasCustomIRHandlers.load(std::memory_order_relaxed)) {
    std::shared_lock lk(CustomIRMutex);
    auto Handler = CustomIRHandlers.find(GuestRIP);
    if (Handler != CustomIRHandlers.end()) {
      TotalInstructions = 1;
      TotalInstructionsLength = 1;
      Handler->second.Handler(GuestRIP, Thread->OpDispatcher.get());
      HasCustomIR = true;
    }
  }

  if (!HasCustomIR) {
    const auto* GuestCode = reinterpret_cast<const uint8_t*>(GuestRIP);

    for (int Attempt = 0; Attempt < 2; ++Attempt) {
      bool RetryWithoutTinyLeafInline {false};

      Thread->FrontendDecoder->DecodeLoop(GuestCode);

      // MetalSharp: writable pages without code are not write-protected yet (a write unprotects a page and invalidates its
      // code), so a write that lands while they are decoded doesn't fault, and the block would keep the bytes from
      // before it, protected as if they were current, until the next write: another thread patching code (a hook,
      // an unpacker) left the old code running, or a half-written instruction. Protect them, then decode again: a
      // write from then on faults and waits on CodeInvalidationMutex for this compile, then invalidates its block.
      // Protecting a page twice (the frontend is told again when the block is added) is harmless.
      if (!Thread->FrontendDecoder->GetDecodedBlockInfo()->Blocks.empty()) {
        fextl::set<uint64_t> Protected;
        for (;;) {
          bool Fresh = false;
          for (auto CodePage : Thread->FrontendDecoder->GetDecodedBlockInfo()->CodePages) {
            if (!Protected.contains(CodePage) && !Thread->LookupCache->HasCodeInPage(CodePage)) {
              const auto PageRange = SyscallHandler->QueryGuestExecutableRange(Thread, CodePage);
              if (PageRange.Writable && !PageRange.NeedsInlineSMCChecks) {
                SyscallHandler->MarkGuestExecutableRange(Thread, CodePage, FEXCore::Utils::FEX_PAGE_SIZE);
                Protected.insert(CodePage);
                Fresh = true;
              }
            }
          }
          if (!Fresh) {
            break;
          }
          Thread->FrontendDecoder->RestartDecodeInstructionsAtEntry(Thread, GuestRIP);
          Thread->FrontendDecoder->DecodeLoop(GuestCode);
        }
      }


      const auto* BlockInfo = Thread->FrontendDecoder->GetDecodedBlockInfo();
      Thread->ReuseDecodeHash = HashDecodedBlocks(BlockInfo);
      const auto& CodeBlocks = BlockInfo->Blocks;

      Thread->OpDispatcher->BeginFunction(GuestRIP, &CodeBlocks, BlockInfo->TotalInstructionCount, BlockInfo->Is64BitMode,
                                          AreMonoHacksActive() && MonoBackpatcherBlock.load(std::memory_order_relaxed) == GuestRIP);

      const auto GPRSize = Thread->OpDispatcher->GetGPROpSize();

#ifdef ZYDIS_DISASSEMBLER
      const auto ZydisMachineMode = Config.Is64BitMode ? ZYDIS_MACHINE_MODE_LONG_64 : ZYDIS_MACHINE_MODE_LEGACY_32;
      if (FEXCore::Config::Get_X86DISASSEMBLE()) {
        const uint64_t DecodedMin = Thread->FrontendDecoder->DecodedMinAddress;
        const uint64_t DecodedMax = Thread->FrontendDecoder->DecodedMaxAddress;
        LogMan::Msg::IFmt("Guest x86 Begin (RIP={:#x}, {:#x}-{:#x})", GuestRIP, DecodedMin, DecodedMax);
      }
#endif

      for (size_t j = 0; j < CodeBlocks.size() && !RetryWithoutTinyLeafInline; ++j) {
        const auto& Block = CodeBlocks[j];

      // Dispatch failures and invalid instructions terminate only the decoded
      // block that contains them. Other block targets in the same multiblock
      // compilation unit are independent entry paths.
      bool HadDispatchError {false};
      bool HadInvalidInst {false};

#ifdef ZYDIS_DISASSEMBLER
      if (FEXCore::Config::Get_X86DISASSEMBLE() && CodeBlocks.size() > 1) {
        LogMan::Msg::IFmt("  Block {} Entry={:#x} NumInsts={}", j, Block.Entry, Block.NumInstructions);
      }
#endif

      bool BlockInForceTSOValidRange = false;
      bool BlockInTSODisabledRange = false;
      auto InstForceTSOIt = ForceTSOInstructions.end();
      if (!SupportsHardwareTSO && ForceTSOValidRanges.Contains({Block.Entry, Block.Entry + Block.Size})) {
        // The metadata covers this block, so only its listed instructions need TSO. A block with none of them
        // listed is the common case and must not fall back to full TSO.
        BlockInForceTSOValidRange = true;
        if (auto It = ForceTSOInstructions.lower_bound(Block.Entry); It != ForceTSOInstructions.end() && *It < Block.Entry + Block.Size) {
          InstForceTSOIt = It;
        }
      }
      if (!SupportsHardwareTSO && !BlockInForceTSOValidRange && TSODisabledRanges.Contains({Block.Entry, Block.Entry + Block.Size})) {
        InstForceTSOIt = ForceTSOInstructions.lower_bound(Block.Entry);
        BlockInTSODisabledRange = true;
      }

      // Set the block entry point
      Thread->OpDispatcher->SetNewBlockIfChanged(Block.Entry);

      // Reset any block-specific state
      Thread->OpDispatcher->StartNewBlock();

      const uint64_t InstsInBlock = Block.NumInstructions;
      if (InstsInBlock == 0) {
        // Special case for an empty instruction block.
        Thread->OpDispatcher->ExitFunction(Thread->OpDispatcher->_InlineEntrypointOffset(GPRSize, Block.Entry - GuestRIP));
      }

      uint64_t BlockInstructionsLength {};
      for (size_t i = 0; i < InstsInBlock; ++i) {
        uint64_t InstAddress = Block.Entry + BlockInstructionsLength;
        const FEXCore::X86Tables::X86InstInfo* TableInfo {nullptr};
        const FEXCore::X86Tables::DecodedInst* DecodedInfo {nullptr};

        TableInfo = Block.DecodedInstructions[i].TableInfo;
        DecodedInfo = &Block.DecodedInstructions[i];

#ifdef ZYDIS_DISASSEMBLER
        if (FEXCore::Config::Get_X86DISASSEMBLE()) {
          const uint8_t* InstBytes = reinterpret_cast<const uint8_t*>(InstAddress);
          ZydisDisassembledInstruction ZydisInst;
          if (ZYAN_SUCCESS(ZydisDisassembleIntel(ZydisMachineMode, InstAddress, InstBytes, DecodedInfo->InstSize, &ZydisInst))) {
            LogMan::Msg::IFmt("    {:#x}: {}", InstAddress, ZydisInst.text);
          } else {
            LogMan::Msg::IFmt("    {:#x}: (decode failed, {} bytes)", InstAddress, DecodedInfo->InstSize);
          }
        }
#endif

        bool IsLocked = DecodedInfo->Flags & FEXCore::X86Tables::DecodeFlags::FLAG_LOCK;

        // Do a partial register cache flush before every instruction. This
        // prevents cross-instruction static register caching, while allowing
        // context load/stores to be optimized within a block. Theoretically,
        // this flush is not required for correctness, all mandatory flushes are
        // included in instruction-specific handlers. Instead, this is a blunt
        // heuristic to make the register cache less aggressive, as the current
        // RA generates bad code in common cases with tied registers otherwise.
        //
        // However, it makes our exception handling behaviour more predictable.
        // It is potentially correctness bearing in that sense, but that is a
        // side effect here and (if that behaviour is required) we should handle
        // that more explicitly later.
        // Pending APFLG PF/AF may stay out of NZCV across an instruction that
        // cannot fault or leave the block; anything else sees them in NZCV.
        const bool SideEffects = Thread->OpDispatcher->CanHaveSideEffects(TableInfo, DecodedInfo);
        Thread->OpDispatcher->FlushRegisterCache(true, false, !SideEffects);

        // Code that can't be written can't be abandoned for a write to itself either, so most code pays nothing for this.
        if (BlockInfo->WritableCode && Thread->OpDispatcher->CanWriteMemory(TableInfo, DecodedInfo)) {
          Thread->OpDispatcher->SyncX87ForRestart();
        }

        if (ExtendedDebugInfo || SideEffects) {
          Thread->OpDispatcher->_GuestOpcode(InstAddress - GuestRIP);
        }

        // A rejected instruction has InstSize == 0. Validate the accessible bytes that made it invalid, but do not
        // read bytes that failed an execute-permission check (NOEXEC/PARTIAL_DECODE); those faults rely on permissions.
        // A zero-size invalid tail only exits to its address; it is not executed in this block, so it
        // needs no check. Only an invalid entry emits a trap here and needs its examined bytes checked.
        const auto CodeValidationSize = DecodedInfo->InstSize ? DecodedInfo->InstSize :
          (Block.NumInstructions == 1 &&
           (Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::INVALID_INST ||
            Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::UNIMPLEMENTED_INST)) ? Block.FailExaminedSize : 0;
        if ((Config.SMCChecks == FEXCore::Config::CONFIG_SMC_FULL || Block.ForceFullSMCDetection) && CodeValidationSize) {
          auto ExistingCodePtr = reinterpret_cast<uint8_t*>(Block.Entry + BlockInstructionsLength);
          auto InstAddressReg = Thread->OpDispatcher->_EntrypointOffset(GPRSize, InstAddress - GuestRIP);

          // If the code can't be read any more, the check is given a value it won't match and the block is translated again.
          uint8_t ExistingCode[15] {}; // The longest x86 instruction
          LOGMAN_THROW_A_FMT(CodeValidationSize <= sizeof(ExistingCode), "Instruction too long");
          const bool Readable = GuestCodeRead::Read(ExistingCode, ExistingCodePtr, CodeValidationSize);
          auto Value = FEXCore::Utils::crc32(ExistingCode, CodeValidationSize);
          if (!Readable) {
            Value = ~Value;
          }
          auto CRC = WantsDiskCachePatching ?
                       Thread->OpDispatcher->_PatchableGuestCRC(IR::OpSize::i64Bit, Value, (int64_t)ExistingCodePtr, CodeValidationSize) :
                       Thread->OpDispatcher->Constant(Value);
          auto CodeChanged = Thread->OpDispatcher->_ValidateCode(CRC, InstAddressReg, CodeValidationSize);

          auto InvalidateCodeCond = Thread->OpDispatcher->CondJump(CodeChanged);

          auto CurrentBlock = Thread->OpDispatcher->GetCurrentBlock();
          // MetalSharp: place the block after the current one rather than at the end, which walks every block
          // created so far: with a check per instruction that made a large block quadratic to compile.
          auto CodeWasChangedBlock = Thread->OpDispatcher->CreateNewCodeBlockAfter(CurrentBlock);
          Thread->OpDispatcher->SetTrueJumpTarget(InvalidateCodeCond, CodeWasChangedBlock);

          Thread->OpDispatcher->SetCurrentCodeBlock(CodeWasChangedBlock);
          Thread->OpDispatcher->StartNewBlock();

          // Generate a relocatable entry for invalidation purposes.
          auto EntryToInvalidate = Thread->OpDispatcher->_EntrypointOffset(GPRSize, 0);
          auto NewRIP = Thread->OpDispatcher->_EntrypointOffset(GPRSize, InstAddress - GuestRIP);
          // Invalidate and exit the function
          Thread->OpDispatcher->_ThreadRemoveCodeEntry(EntryToInvalidate, NewRIP);

          auto NextOpBlock = Thread->OpDispatcher->CreateNewCodeBlockAfter(CodeWasChangedBlock);

          Thread->OpDispatcher->SetFalseJumpTarget(InvalidateCodeCond, NextOpBlock);
          Thread->OpDispatcher->SetCurrentCodeBlock(NextOpBlock);
          Thread->OpDispatcher->StartNewBlock();
        }

        if (SyscallHandler->HasGuestBreakpoints() && SyscallHandler->IsGuestBreakpointAddress(InstAddress)) [[unlikely]] {
          // MetalSharp: x86 instruction breakpoints. Debug registers belong to a thread while code is shared, so check
          // the running thread's breakpoints here: a hit raises #DB (EXCEPTION_SINGLE_STEP) with its Dr6 bit before
          // the instruction runs, unless RF let this instruction run once.
          using FEXCore::Core::CPUState;
          auto* OpD = Thread->OpDispatcher.get();
          auto Here = OpD->_EntrypointOffset(GPRSize, InstAddress - GuestRIP);
          auto Zero = OpD->Constant(0);
          IR::Ref Hit = Zero;
          IR::Ref Status = Zero;
          for (int i = CPUState::NUM_DEBUG_ADDRESSES - 1; i >= 0; --i) {
            auto Address = OpD->_LoadContextGPR(IR::OpSize::i64Bit, offsetof(CPUState, BreakpointAddress) + i * sizeof(uint64_t));
            Hit = OpD->_Select(IR::OpSize::i64Bit, IR::OpSize::i64Bit, IR::CondClass::EQ, Address, Here, OpD->Constant(1), Hit);
            Status = OpD->_Select(IR::OpSize::i64Bit, IR::OpSize::i64Bit, IR::CondClass::EQ, Address, Here,
                                  OpD->Constant(0xFFFF0FF0ULL | (1ULL << i)), Status);
          }
          // RF is used up by the first instruction that runs.
          auto Resume = OpD->_LoadContextGPR(IR::OpSize::i64Bit, offsetof(CPUState, BreakpointResumeRIP));
          Hit = OpD->_Select(IR::OpSize::i64Bit, IR::OpSize::i64Bit, IR::CondClass::EQ, Resume, Here, Zero, Hit);
          OpD->_StoreContextGPR(IR::OpSize::i64Bit, Zero, offsetof(CPUState, BreakpointResumeRIP));

          auto HitCond = OpD->CondJump(Hit);
          auto CurrentBlock = OpD->GetCurrentBlock();
          auto HitBlock = OpD->CreateNewCodeBlockAfter(CurrentBlock);
          OpD->SetTrueJumpTarget(HitCond, HitBlock);
          OpD->SetCurrentCodeBlock(HitBlock);
          OpD->StartNewBlock();
          OpD->_StoreContextGPR(IR::OpSize::i64Bit, Status, offsetof(CPUState, Dr6));
          OpD->_StoreContextGPR(GPRSize, OpD->_EntrypointOffset(GPRSize, InstAddress - GuestRIP), offsetof(CPUState, rip));
          OpD->Break(FEXCore::IR::BreakDefinition {
            .ErrorRegister = 0,
            .Signal = FEXCore::Core::FAULT_SIGTRAP,
            .TrapNumber = FEXCore::X86State::X86_TRAPNO_DB,
            .si_code = 0x80,
          });
          OpD->ExitFunction(OpD->_EntrypointOffset(GPRSize, InstAddress - GuestRIP));

          auto NextOpBlock = OpD->CreateNewCodeBlockAfter(HitBlock);
          OpD->SetFalseJumpTarget(HitCond, NextOpBlock);
          OpD->SetCurrentCodeBlock(NextOpBlock);
          OpD->StartNewBlock();
        }

        if (TableInfo && TableInfo->OpcodeDispatcher.OpDispatch) {
          auto LeafIt = (DecodedInfo->OP == 0xE8 && (TableInfo->Flags & X86Tables::InstFlags::FLAGS_CALL) && !BlockInfo->InlinedLeaves.empty()) ?
                          BlockInfo->InlinedLeaves.find(InstAddress) :
                          BlockInfo->InlinedLeaves.end();
          if (LeafIt != BlockInfo->InlinedLeaves.end()) {
            const auto& Leaf = LeafIt->second;
            if (Leaf.HasMemoryAccess) {
              // Preserve exact architectural guest RSP and [RSP] = NextRIP before executing any
              // potentially-faulting memory load so SEH/VEH/SIGSEGV unwinding sees exact callee state.
              Thread->OpDispatcher->EmitInlinedLeafPushReturn(DecodedInfo);
            } else {
              // Preserve architectural x86 CALL return-address write to [RSP - 8] without
              // adjusting RSP twice; a fault on [RSP - 8] attributes to the CALL RIP.
              Thread->OpDispatcher->EmitInlinedLeafWriteReturn(DecodedInfo);
            }

            for (uint8_t k = 0; k < Leaf.NumBodyInstructions; ++k) {
              const auto* LeafInst = &Leaf.BodyInstructions[k];
              const auto* LeafTableInfo = LeafInst->TableInfo;
              const bool LeafSideEffects = Leaf.HasMemoryAccess || Thread->OpDispatcher->CanHaveSideEffects(LeafTableInfo, LeafInst);
              Thread->OpDispatcher->FlushRegisterCache(true, false, !LeafSideEffects);
              if (ExtendedDebugInfo || LeafSideEffects) {
                Thread->OpDispatcher->_GuestOpcode(LeafInst->PC - GuestRIP);
              }

              Thread->OpDispatcher->ResetHandledLock();
              Thread->OpDispatcher->ResetDecodeFailure();

              IR::ForceTSOMode LeafForceTSO = IR::ForceTSOMode::NoOverride;
              if (!SupportsHardwareTSO) {
              if (ForceTSOValidRanges.Contains({LeafInst->PC, LeafInst->PC + LeafInst->InstSize})) {
                LeafForceTSO = ForceTSOInstructions.contains(LeafInst->PC) ? IR::ForceTSOMode::ForceEnabled : IR::ForceTSOMode::ForceDisabled;
              } else if (LeafInst->Flags & X86Tables::DecodeFlags::FLAG_FORCE_TSO) {
                LeafForceTSO = IR::ForceTSOMode::ForceEnabled;
              }

              }
              Thread->OpDispatcher->SetForceTSO(LeafForceTSO);
              std::invoke(LeafTableInfo->OpcodeDispatcher.OpDispatch, Thread->OpDispatcher, LeafInst);
              if (Thread->OpDispatcher->HadDecodeFailure()) {
                RetryWithoutTinyLeafInline = true;
                break;
              }
              ++TotalInstructions;
            }


            if (RetryWithoutTinyLeafInline) {
              // Abort this compile pass without committing partial leaf IR or Push(NextRIP)
              // and re-compile cleanly with tiny-leaf inlining disabled.
              break;
            }

            if (Leaf.HasMemoryAccess) {
              // Leaf is verified read-only (no memory writes), so [RSP] cannot have been modified.
              Thread->OpDispatcher->EmitInlinedLeafPopReturn();
            }
            BlockInstructionsLength += DecodedInfo->InstSize;
            TotalInstructionsLength += DecodedInfo->InstSize;
            ++TotalInstructions;

            if (BlockInForceTSOValidRange) {
              InstForceTSOIt =
                std::find_if(InstForceTSOIt, ForceTSOInstructions.end(), [&](auto Val) { return Val >= Block.Entry + BlockInstructionsLength; });
            }
          } else {
            auto Fn = TableInfo->OpcodeDispatcher.OpDispatch;
            Thread->OpDispatcher->ResetHandledLock();
            Thread->OpDispatcher->ResetDecodeFailure();
            IR::ForceTSOMode ForceTSO = IR::ForceTSOMode::NoOverride;
            if (!SupportsHardwareTSO && (DecodedInfo->Flags & X86Tables::DecodeFlags::FLAG_FORCE_TSO) ) {
              ForceTSO = IR::ForceTSOMode::ForceEnabled;
            } else if (BlockInForceTSOValidRange) {
              if (InstForceTSOIt != ForceTSOInstructions.end() && *InstForceTSOIt == InstAddress) {
                ForceTSO = IR::ForceTSOMode::ForceEnabled;
              } else {
                ForceTSO = IR::ForceTSOMode::ForceDisabled;
              }
            } else if (!SupportsHardwareTSO && BlockInTSODisabledRange) {
              if ((InstForceTSOIt != ForceTSOInstructions.end() && *InstForceTSOIt == InstAddress) ||
                  (DecodedInfo->Flags & X86Tables::DecodeFlags::FLAG_FORCE_TSO)) {
                ForceTSO = IR::ForceTSOMode::ForceEnabled;
              } else {
                ForceTSO = IR::ForceTSOMode::ForceDisabledGPR;
              }
            }

            Thread->OpDispatcher->SetForceTSO(ForceTSO);
            std::invoke(Fn, Thread->OpDispatcher, DecodedInfo);
            if (Thread->OpDispatcher->HadDecodeFailure()) {
              HadDispatchError = true;
            } else {
              if (Thread->OpDispatcher->HasHandledLock() != IsLocked) {
                HadDispatchError = true;
                LogMan::Msg::EFmt("Missing LOCK HANDLER at 0x{:x}{{'{}'}}", InstAddress, TableInfo->Name ?: "UND");
              }
              BlockInstructionsLength += DecodedInfo->InstSize;
              TotalInstructionsLength += DecodedInfo->InstSize;
              ++TotalInstructions;

            if (BlockInForceTSOValidRange) {
              // Walk InstForceTSOIt forward past the handled instruction
              InstForceTSOIt =
                std::find_if(InstForceTSOIt, ForceTSOInstructions.end(), [&](auto Val) { return Val >= Block.Entry + BlockInstructionsLength; });
            }
            }
          }
        } else {
          // Invalid instruction
          if (!BlockInstructionsLength) {
            // SMC can modify block contents and patch invalid instructions to valid ones inline.
            // End blocks upon encountering them and only emit an invalid opcode exception if there are no prior instructions in the block (that could have modified it to be valid).

            if (TableInfo) {
              LogMan::Msg::EFmt("Invalid or Unknown instruction: {} 0x{:x}", TableInfo->Name ?: "UND", Block.Entry - GuestRIP);
            }

            if (Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::INVALID_INST ||
                Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::BAD_RELOCATION) {
              Thread->OpDispatcher->InvalidOp(DecodedInfo);
            } else if (Block.BlockStatus == Frontend::Decoder::DecodedBlockStatus::UNIMPLEMENTED_INST) {
              Thread->OpDispatcher->UnimplementedOp(DecodedInfo);
            } else {
              Thread->OpDispatcher->NoExecOp(DecodedInfo);
            }
          }

          HadInvalidInst = true;
        }

        const bool NeedsBlockEnd = (HadDispatchError && TotalInstructions > 0) ||
                                   (Thread->OpDispatcher->NeedsBlockEnder() && i + 1 == InstsInBlock) || HadInvalidInst;

        // If we had a dispatch error then leave early
        if (HadDispatchError && TotalInstructions == 0) {
          // Couldn't handle any instruction in op dispatcher
          Thread->OpDispatcher->DelayedDisownBuffer();
          return {std::nullopt, 0, 0, 0, 0};
        }

        if (NeedsBlockEnd) {
          // We had some instructions. Early exit
          Thread->OpDispatcher->ExitFunction(
            Thread->OpDispatcher->_InlineEntrypointOffset(GPRSize, Block.Entry + BlockInstructionsLength - GuestRIP));
          break;
        }


        if (Thread->OpDispatcher->FinishOp(DecodedInfo->PC + DecodedInfo->InstSize, i + 1 == InstsInBlock)) {
          break;
        }
      }
    }

      if (RetryWithoutTinyLeafInline) {
        const bool Protect = Thread->FrontendDecoder->IsProtectingCodePages();
        const bool FileBacked = Thread->FrontendDecoder->IsCurrentBlockFileBacked();
        Thread->FrontendDecoder->DelayedDisownBuffer();
        Thread->OpDispatcher->DelayedDisownBuffer();
        Thread->OpDispatcher->ResetWorkingList();
        TotalInstructions = 0;
        TotalInstructionsLength = 0;
        Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, MaxInst, Protect, FileBacked);
        Thread->FrontendDecoder->SetAllowTinyLeafInlining(false);
        continue;
      }

#ifdef ZYDIS_DISASSEMBLER
      if (FEXCore::Config::Get_X86DISASSEMBLE()) {
        LogMan::Msg::IFmt("Guest x86 End");
      }
#endif

      Thread->OpDispatcher->Finalize();
      break;
    }
  }

  Thread->FrontendDecoder->DelayedDisownBuffer();

  IR::IREmitter* IREmitter = Thread->OpDispatcher.get();

  auto ShouldDump = Thread->OpDispatcher->ShouldDumpIR();
  // Debug
  if (ShouldDump) {
    IRDumper(Thread, IREmitter, GuestRIP);
  }

  // Run the passmanager over the IR from the dispatcher
  Thread->PassManager->Run(IREmitter);

  // Debug
  if (ShouldDump) {
    IRDumper(Thread, IREmitter, GuestRIP);
  }

  return {
    .IRView = IREmitter->ViewIR(),
    .TotalInstructions = TotalInstructions,
    .TotalInstructionsLength = TotalInstructionsLength,
    .StartAddr = Thread->FrontendDecoder->DecodedMinAddress,
    .Length = Thread->FrontendDecoder->DecodedMaxAddress - Thread->FrontendDecoder->DecodedMinAddress,
    .NeedsAddGuestCodeRanges = !HasCustomIR,
  };
}

void ContextImpl::AddTSODisabledRanges(const IntervalList<uint64_t>& Ranges) {
  LogMan::Throw::AFmt(CodeInvalidationMutex.try_lock() == false, "CodeInvalidationMutex needs to be unique_locked here");
  TSODisabledRanges.Insert(Ranges);
}


ContextImpl::CompileCodeResult ContextImpl::CompileCode(FEXCore::Core::InternalThreadState* Thread, uint64_t GuestRIP, uint64_t MaxInst) {
  if (SourcecodeResolver && Config.GDBSymbols()) {
    auto MappedSection = SyscallHandler->LookupExecutableFileSection(Thread, GuestRIP);
    if (MappedSection) {
      MappedSection->FileInfo.SourcecodeMap =
        SourcecodeResolver->GenerateMap(MappedSection->FileInfo.Filename, CodeMap::GetBaseFilename(MappedSection->FileInfo, false));
    }
  }

  // Generate IR + Meta Info
  auto [IRView, TotalInstructions, TotalInstructionsLength, StartAddr, Length, NeedsAddGuestCodeRanges] =
    GenerateIR(Thread, GuestRIP, Config.GDBSymbols(), MaxInst);
  if (!IRView) {
    Thread->FrontendDecoder->ValidateDisownedOrFree();
    Thread->OpDispatcher->ValidateDisownedOrFree();
    // OpDispatcher IR already released in this case.
    return {{}, nullptr, 0, 0, false};
  }

  // Attempt to get the CPU backend to compile this code
  // Re-check if another thread raced us in compiling this block.
  // We could lock CodeBufferWriteMutex earlier to prevent this from happening,
  // but this would increase lock contention. Redundant frontend runs aren't
  // as expensive and are easily reverted.
  if (MaxInst != 1) {
    if (auto Block = Thread->LookupCache->FindBlock(Thread, GuestRIP)) {
      // Raced to compile, release the OpDispatcher IR.
      Thread->OpDispatcher->DelayedDisownBuffer();
      Thread->FrontendDecoder->ValidateDisownedOrFree();
      Thread->OpDispatcher->ValidateDisownedOrFree();
      return {.CompiledCode = {.BlockBegin = reinterpret_cast<uint8_t*>(Block), .EntryPoints = {{GuestRIP, reinterpret_cast<uint8_t*>(Block)}}},
              .DebugData = nullptr,
              .StartAddr = 0,
              .Length = 0,
              .NeedsAddGuestCodeRanges = false};
    }
  }

  auto DebugData = fextl::make_unique<FEXCore::Core::DebugData>();

  // If the trap flag is set we generate single instruction blocks that each check to generate a single step exception.
  bool TFSet = Thread->CurrentFrame->State.flags[X86State::RFLAG_TF_RAW_LOC];

  auto CompiledCode = Thread->CPUBackend->CompileCode(GuestRIP, Length, TotalInstructions == 1, &*IRView, DebugData.get(), TFSet);

  // Release the IR
  Thread->OpDispatcher->DelayedDisownBuffer();

  Thread->FrontendDecoder->ValidateDisownedOrFree();
  Thread->OpDispatcher->ValidateDisownedOrFree();
  return {
    .CompiledCode = std::move(CompiledCode),
    .DebugData = std::move(DebugData),
    .StartAddr = StartAddr,
    .Length = Length,
    .NeedsAddGuestCodeRanges = NeedsAddGuestCodeRanges,
  };
}

bool ContextImpl::IsVolatileCode(uint64_t Address, uint64_t Size) const {
  const uint32_t N = NumVolatileCodeRegions.load(std::memory_order_acquire);
  for (uint32_t i = 0; i < N; i++) {
    const uint64_t Base = VolatileCodeRegions[i].Base;
    const uint64_t End = VolatileCodeRegions[i].End;
    if (Base != End && Base < Address + Size && Address < End) {
      return true;
    }
  }
  return false;
}

void ContextImpl::AddVolatileCodeRegion(uint64_t Base, uint64_t Size, bool CodePage) {
  std::scoped_lock lk(VolatileCodeMutex);
  if (IsVolatileCode(Base)) {
    return;
  }
  const uint32_t N = NumVolatileCodeRegions.load(std::memory_order_relaxed);
  uint32_t Slot = N;
  uint32_t Private = 0;
  for (uint32_t i = 0; i < N; i++) {
    if (VolatileCodeRegions[i].Base == VolatileCodeRegions[i].End) {
      Slot = std::min(Slot, i); // Left by RemoveVolatileCode
    } else {
      Private += !VolatileCodeRegions[i].CodePage;
    }
  }
  // At most 4 private regions, the rest is for code pages.
  if (Slot >= MaxVolatileCodeRegions || (!CodePage && Private >= 4)) {
    return;
  }
  auto& Region = VolatileCodeRegions[Slot];
  Region.CodePage = CodePage;
  Region.Base = Base;
  Region.End = Base + Size;
  NumVolatileCodeRegions.store(std::max(N, Slot + 1), std::memory_order_release);
}

void ContextImpl::RemoveVolatileCode(uint64_t Base, uint64_t End) {
  std::scoped_lock lk(VolatileCodeMutex);
  const uint32_t N = NumVolatileCodeRegions.load(std::memory_order_relaxed);
  for (uint32_t i = 0; i < N; i++) {
    auto& Region = VolatileCodeRegions[i];
    // Freeing a part of an allocation changes nothing for the rest: its code is still checked on every entry.
    if (Base <= Region.Base && Region.End <= End) {
      Region.End = Region.Base.load();
    }
  }
}

int32_t ContextImpl::VolatileRegionIndex(uint64_t Address) const {
  const uint32_t N = NumVolatileCodeRegions.load(std::memory_order_acquire);
  for (uint32_t i = 0; i < N; i++) {
    if (Address >= VolatileCodeRegions[i].Base && Address < VolatileCodeRegions[i].End) {
      return static_cast<int32_t>(i);
    }
  }
  return -1;
}

// The Target of a content-cache key for a block whose exit target is only known at run time. No direct
// jmp can produce it (it would be a jump to the last byte of the address space).
static constexpr uint64_t VolatileDynamicTarget = ~0ULL;

static uint64_t VolatileKeyHash(const uint8_t* Bytes, uint8_t Len, uint64_t Target) {
  uint64_t H = 0xcbf29ce484222325ULL ^ Target;
  for (uint8_t i = 0; i < Len; i++) {
    H = (H ^ Bytes[i]) * 0x100000001b3ULL;
  }
  return H ^ (H >> 29);
}

static uint64_t VolatileRipSlot(uint64_t RIP) {
  uint64_t H = RIP * 0x9E3779B97F4A7C15ULL;
  return H ^ (H >> 29);
}

// A block in a volatile region. It is never added to the lookup caches, so this runs on every visit. Blocks of the
// form [one position-independent instruction][jmp rel8/rel32 out of the region] produce the same host code wherever they
// are (the JIT resolves the exit to an absolute target), so they are cached by content for the thread's current code
// buffer. Anything else is compiled for this one visit.
uintptr_t ContextImpl::CompileVolatileBlock(FEXCore::Core::InternalThreadState* Thread, uint64_t GuestRIP) {
  Thread->VolatileEntryRIP = GuestRIP;

  // Ordinary code is compiled in multiblocks like any other code (loops stay inside one block). A block is identified by
  // its RIP and the hash of the bytes of all its sub-blocks, which is checked again on every entry. A private region can
  // also hold slots, code the guest writes and runs one instruction at a time: those are compiled as they are.
  const int32_t RegionIndex = VolatileRegionIndex(GuestRIP);
  bool Ordinary = RegionIndex >= 0 && VolatileCodeRegions[RegionIndex].CodePage;
  uint64_t VolatileMaxInst = Ordinary ? 1000 : 2;
  // Hardware breakpoints are compiled into the block like single-step checks are, and are not part of its bytes.
  const bool TFSet = Thread->CurrentFrame->State.flags[X86State::RFLAG_TF_RAW_LOC] || SyscallHandler->HasGuestBreakpoints();

  // Fast path: hash the bytes of each cached version of this RIP directly, without decoding.
  if (!TFSet) {
    const auto Range = SyscallHandler->QueryGuestExecutableRange(Thread, GuestRIP);
    const void* Buffer = Thread->CPUBackend->GetCurrentCodeBufferPtr();
    const uint64_t Generation = Thread->CPUBackend->GetCurrentCodeBufferGeneration();
    uintptr_t Host = 0;
    if (Range.Size && GuestRIP >= Range.Base) {
      const uint64_t RangeEnd = Range.Base + Range.Size;
      std::shared_lock lk(VolatileRipMutex);
      if (!VolatileRipCache.empty()) {
        const uint64_t H = VolatileRipSlot(GuestRIP);
        // Versions of one function mostly cover the same bytes: read and hash those once.
        const decltype(VolatileRipEntry::Ranges)* Hashed = nullptr;
        uint64_t LiveHash = 0;
        for (size_t i = 0; i < 16; i++) {
          const auto& E = VolatileRipCache[(H + i) & (VolatileRipCache.size() - 1)];
          if (!E.Host || E.RIP != GuestRIP || E.Buffer != Buffer || E.Generation != Generation || E.Ranges.empty()) {
            continue;
          }
          // Every byte the block was compiled from must still be in the executable range of its entry.
          bool InRange = true;
          for (const auto& [Entry, Size] : E.Ranges) {
            if (Entry < Range.Base || Entry + Size > RangeEnd) {
              InRange = false;
              break;
            }
          }
          if (!InRange) {
            continue;
          }
          if (!Hashed || *Hashed != E.Ranges) {
            Hashed = &E.Ranges;
            LiveHash = HashRanges(E.Ranges);
          }
          if (LiveHash == E.Hash) {
            Host = E.Host;
            break;
          }
        }
      }
    }
    if (Host) {
      return Host;
    }
  }

  Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, VolatileMaxInst);
  Thread->FrontendDecoder->DecodeLoop(reinterpret_cast<const uint8_t*>(GuestRIP));
  const auto* BlockInfo = Thread->FrontendDecoder->GetDecodedBlockInfo();

  if (!Ordinary && BlockInfo->Blocks.size() == 1 && BlockInfo->Blocks[0].NumInstructions == VolatileMaxInst) {
    const auto& Last = BlockInfo->Blocks[0].DecodedInstructions[VolatileMaxInst - 1];
    if (BlockInfo->Blocks[0].BlockStatus == FEXCore::Frontend::Decoder::DecodedBlockStatus::SUCCESS && Last.TableInfo &&
        !(Last.TableInfo->Flags & (FEXCore::X86Tables::InstFlags::FLAGS_SETS_RIP | FEXCore::X86Tables::InstFlags::FLAGS_BLOCK_END))) {
      // The limit cut it off, so it is not a slot.
      Ordinary = true;
      VolatileMaxInst = 1000;
      Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, VolatileMaxInst);
      Thread->FrontendDecoder->DecodeLoop(reinterpret_cast<const uint8_t*>(GuestRIP));
      BlockInfo = Thread->FrontendDecoder->GetDecodedBlockInfo();
    }
  }

  bool Eligible = false;
  uint8_t Len = 0;
  uint8_t Bytes[15] {};
  uint64_t Target = 0;
  // Code compiled with the trap flag set (single-step checks) or with full SMC checks (they embed the guest address of
  // every instruction) is not the same wherever it sits, so neither is shared by content.
  const bool ShareByContent = !TFSet && Config.SMCChecks != FEXCore::Config::CONFIG_SMC_FULL;
  if (!Ordinary && BlockInfo->Blocks.size() == 1 && !BlockInfo->Blocks[0].ForceFullSMCDetection) {
    const auto& Block = BlockInfo->Blocks[0];
    auto PositionDependent = [](const FEXCore::X86Tables::DecodedOperand& Op) {
      return Op.IsRIPRelative() || Op.IsRIPRelativeRelocation() || Op.IsLiteralRelocation() || Op.IsGPRIndirectRelocation() ||
             Op.IsSIBRelocation() || Op.IsLiteralPatchable();
    };
    // The code of these holds the guest address of the instruction, for the exception it can raise.
    auto RaisesAtOwnAddress = [](const FEXCore::X86Tables::DecodedInst& I) {
      const auto Dispatch = I.TableInfo->OpcodeDispatcher.OpDispatch;
      return Dispatch == &IR::OpDispatchBuilder::DIVOp || Dispatch == &IR::OpDispatchBuilder::IDIVOp || Dispatch == &IR::OpDispatchBuilder::INTOp;
    };
    // A lone instruction whose exit target comes from the guest state at run time: ret / ret imm16 (the
    // stack) or jmp r/m without a RIP-relative operand. Its host code reads nothing of its own address (RETOp pops the
    // target and exits through the call-ret stack or the dispatcher; JUMPAbsoluteOp exits through the dispatcher), so
    // every copy of the same bytes shares one translation, keyed by the bytes and the dynamic-target sentinel.
    auto DynamicExit = [&](const FEXCore::X86Tables::DecodedInst& I) {
      if (!I.TableInfo || I.PC != GuestRIP || I.InstSize == 0 || I.InstSize > 15 || Block.Size != I.InstSize) {
        return false;
      }
      const auto Dispatch = I.TableInfo->OpcodeDispatcher.OpDispatch;
      if (Dispatch == &IR::OpDispatchBuilder::RETOp) {
        return true;
      }
      if (Dispatch == &IR::OpDispatchBuilder::JUMPAbsoluteOp) {
        return !PositionDependent(I.Dest) && !PositionDependent(I.Src[0]) && !PositionDependent(I.Src[1]) && !PositionDependent(I.Src[2]);
      }
      return false;
    };
    if (Block.Entry == GuestRIP && Block.BlockStatus == FEXCore::Frontend::Decoder::DecodedBlockStatus::SUCCESS && Block.NumInstructions == 2) {
      const auto& I0 = Block.DecodedInstructions[0];
      const auto& I1 = Block.DecodedInstructions[1];
      const auto* P0 = reinterpret_cast<const uint8_t*>(GuestRIP);
      if (I0.TableInfo && I1.TableInfo && I0.PC == GuestRIP && I0.InstSize > 0 && I0.InstSize <= 15 &&
          !(I0.TableInfo->Flags & (FEXCore::X86Tables::InstFlags::FLAGS_SETS_RIP | FEXCore::X86Tables::InstFlags::FLAGS_BLOCK_END)) &&
          !PositionDependent(I0.Dest) && !PositionDependent(I0.Src[0]) && !PositionDependent(I0.Src[1]) &&
          !PositionDependent(I0.Src[2]) && !(I0.OPRaw >= 0xD8 && I0.OPRaw <= 0xDF) && !RaisesAtOwnAddress(I0)) {
        const auto* P1 = P0 + I0.InstSize;
        int64_t Disp = 0;
        bool IsJmp = false;
        if (I1.InstSize == 5 && P1[0] == 0xE9) {
          int32_t D;
          memcpy(&D, P1 + 1, sizeof(D));
          Disp = D;
          IsJmp = true;
        } else if (I1.InstSize == 2 && P1[0] == 0xEB) {
          Disp = static_cast<int8_t>(P1[1]);
          IsJmp = true;
        }
        if (IsJmp) {
          Target = GuestRIP + I0.InstSize + I1.InstSize + Disp;
          Len = I0.InstSize;
          memcpy(Bytes, P0, Len);
          // The host code is [translate(I0)][exit to Target]; given the bytes of I0 (position independent) and the
          // absolute Target it is the same wherever the block sits, so it is shared by content. A volatile Target is
          // fine too: an exit to volatile code is never backpatched (see ExitFunctionLink), so it re-resolves Target
          // through the dispatcher on every execution, exactly as a fresh compile would. A jump back into the block is
          // no exit at all.
          Eligible = ShareByContent && Target - GuestRIP >= Block.Size;
        } else if (I1.TableInfo->OpcodeDispatcher.OpDispatch == &IR::OpDispatchBuilder::RETOp && I0.InstSize + I1.InstSize <= sizeof(Bytes)) {
          // A function of one instruction: the same as a lone ret, with both instructions in the key.
          Len = I0.InstSize + I1.InstSize;
          memcpy(Bytes, P0, Len);
          Target = VolatileDynamicTarget;
          Eligible = ShareByContent;
        }
      }
    } else if (Block.Entry == GuestRIP && Block.BlockStatus == FEXCore::Frontend::Decoder::DecodedBlockStatus::SUCCESS &&
               Block.NumInstructions == 1 && DynamicExit(Block.DecodedInstructions[0])) {
      Len = static_cast<uint8_t>(Block.DecodedInstructions[0].InstSize);
      memcpy(Bytes, reinterpret_cast<const uint8_t*>(GuestRIP), Len);
      Target = VolatileDynamicTarget;
      Eligible = ShareByContent;
    }
  }

  // The decode the key was taken from. The compile below decodes again, and only a translation of the
  // same bytes may go into the cache under this key (another thread can rewrite a slot in between).
  const uint64_t ClassifyDecodeHash = Eligible ? HashDecodedBlocks(BlockInfo) : 0;

  if (Eligible) {
    const void* Buffer = Thread->CPUBackend->GetCurrentCodeBufferPtr();
    const uint64_t Generation = Thread->CPUBackend->GetCurrentCodeBufferGeneration();
    uintptr_t Host = 0;
    {
      std::shared_lock lk(VolatileCacheMutex);
      if (!VolatileCache.empty()) {
        const uint64_t H = VolatileKeyHash(Bytes, Len, Target);
        for (size_t i = 0; i < 8; i++) {
          const auto& E = VolatileCache[(H + i) & (VolatileCache.size() - 1)];
          if (E.Host && E.Buffer == Buffer && E.Generation == Generation && E.Target == Target && E.Len == Len &&
              !memcmp(E.Bytes, Bytes, Len)) {
            Host = E.Host;
            break;
          }
        }
      }
    }
    if (Host) {
      Thread->FrontendDecoder->DelayedDisownBuffer();
      Thread->FrontendDecoder->ValidateDisownedOrFree();
      Thread->OpDispatcher->ValidateDisownedOrFree();
      return Host;
    }
  }

  // Any other volatile block goes into the RIP cache after it is compiled. A block that ends in an invalid
  // instruction (a trap the guest placed on purpose) is as cacheable as any other: its code depends on its bytes only.
  bool RipCacheable = false;
  uint64_t ProbeDecodeHash = 0;
  uint64_t ProbeHash = 0;
  fextl::vector<std::pair<uint64_t, uint32_t>> ProbeRanges;
  // Not slots, blocks that end in a direct jmp: they hold a new instruction at a new address on almost every visit and
  // would only flush the cache.
  auto IsSlot = [&]() {
    const auto& Block = BlockInfo->Blocks[0];
    const auto OP = Block.NumInstructions ? Block.DecodedInstructions[Block.NumInstructions - 1].OPRaw : 0;
    return !Ordinary && (OP == 0xE9 || OP == 0xEB);
  };
  if (!Eligible && !TFSet && !BlockInfo->Blocks.empty() && BlockInfo->Blocks.size() <= 256 &&
      BlockInfo->Blocks[0].Entry == GuestRIP && !IsSlot()) {
    using Status = FEXCore::Frontend::Decoder::DecodedBlockStatus;
    const auto Range = SyscallHandler->QueryGuestExecutableRange(Thread, GuestRIP);
    const uint64_t RangeEnd = Range.Base + Range.Size;
    RipCacheable = Range.Size && GuestRIP >= Range.Base;
    for (const auto& Block : BlockInfo->Blocks) {
      if (!RipCacheable) {
        break;
      }
      if (Block.Size >= 65536 || !(Block.BlockStatus == Status::SUCCESS || Block.BlockStatus == Status::INVALID_INST ||
                                   Block.BlockStatus == Status::UNIMPLEMENTED_INST)) {
        RipCacheable = false;
        break;
      }
      if (Block.Size) {
        ProbeRanges.emplace_back(Block.Entry, static_cast<uint32_t>(Block.Size));
      }
      if (Block.BlockStatus != Status::SUCCESS && Block.Entry == GuestRIP && Block.NumInstructions == 1) {
        // The entry starts with an instruction FEX could not decode: a trap the guest placed on purpose, compiled as an
        // exception raised at the entry. That depends on exactly the bytes the decoder examined to reject it, which
        // therefore belong to the block's identity. The bytes after them do not, and must stay out: they can change on
        // every visit while the trap itself stays the same.
        // An invalid instruction after other instructions only ends the block; the exit there is compiled on its own.
        const uint64_t Len = Block.FailExaminedSize ? Block.FailExaminedSize : 15;
        if (GuestRIP + Len > RangeEnd) {
          RipCacheable = false;
          break;
        }
        ProbeRanges.emplace_back(GuestRIP, static_cast<uint32_t>(Len));
      }
    }
    if (RipCacheable && !ProbeRanges.empty()) {
      ProbeDecodeHash = HashDecodedBlocks(BlockInfo);
      ProbeHash = HashRanges(ProbeRanges);
    }
    RipCacheable = ProbeDecodeHash && ProbeHash;
  }

  // Compile for this visit only: no lookup cache entry, no executable-range tracking (so no write trap).
  Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, VolatileMaxInst);
  FEXCORE_PROFILE_INSTANT_INCREMENT(Thread, AccumulatedJITCount, 1);
  auto [CompiledCode, DebugData, StartAddr, Length, NeedsAddGuestCodeRanges] = CompileCode(Thread, GuestRIP, VolatileMaxInst);
  auto CodePtr = CompiledCode.EntryPoints[GuestRIP];
  if (CodePtr == nullptr) {
    return 0;
  } else if (!DebugData) {
    return reinterpret_cast<uintptr_t>(CodePtr);
  }
  if (!CodeCache.IsGeneratingCache) {
    Thread->CPUBackend->ClearRelocations();
  }
  Thread->FrontendDecoder->ValidateDisownedOrFree();
  Thread->OpDispatcher->ValidateDisownedOrFree();

  if (Eligible && (!ClassifyDecodeHash || Thread->ReuseDecodeHash != ClassifyDecodeHash)) {
    // The bytes changed between the classification and the compile: correct for this visit, not for the key.
    return reinterpret_cast<uintptr_t>(CodePtr);
  }

  if (Eligible) {
    const void* Buffer = Thread->CPUBackend->GetCurrentCodeBufferPtr();
    const uint64_t Generation = Thread->CPUBackend->GetCurrentCodeBufferGeneration();
    std::scoped_lock lk(VolatileCacheMutex);
    if (VolatileCache.empty()) {
      VolatileCache.resize(8192);
    }
    const uint64_t H = VolatileKeyHash(Bytes, Len, Target);
    size_t Slot = H & (VolatileCache.size() - 1);
    for (size_t i = 0; i < 8; i++) {
      const size_t Idx = (H + i) & (VolatileCache.size() - 1);
      const auto& E = VolatileCache[Idx];
      if (!E.Host || E.Buffer != Buffer || E.Generation != Generation ||
          (E.Target == Target && E.Len == Len && !memcmp(E.Bytes, Bytes, Len))) {
        Slot = Idx;
        break;
      }
    }
    auto& E = VolatileCache[Slot];
    E.Buffer = Buffer;
    E.Generation = Generation;
    E.Target = Target;
    E.Host = reinterpret_cast<uintptr_t>(CodePtr);
    E.Len = Len;
    memcpy(E.Bytes, Bytes, Len);
  } else {
    // Thread->ReuseDecodeHash is the hash of the decode CompileCode just compiled (GenerateIR sets it); a different
    // value means the bytes changed in between, and the code is not kept.
    if (RipCacheable && Thread->ReuseDecodeHash == ProbeDecodeHash && HashRanges(ProbeRanges) == ProbeHash) {
      const void* Buffer = Thread->CPUBackend->GetCurrentCodeBufferPtr();
      const uint64_t Generation = Thread->CPUBackend->GetCurrentCodeBufferGeneration();
      std::unique_lock lk(VolatileRipMutex);
      if (VolatileRipCache.empty()) {
        VolatileRipCache.resize(65536);
      }
      const uint64_t H = VolatileRipSlot(GuestRIP);
      // Prefer a free or stale slot, or this exact version; otherwise replace the last slot probed.
      size_t Slot = (H + 15) & (VolatileRipCache.size() - 1);
      for (size_t i = 0; i < 16; i++) {
        const size_t Idx = (H + i) & (VolatileRipCache.size() - 1);
        const auto& E = VolatileRipCache[Idx];
        if (!E.Host || E.Buffer != Buffer || E.Generation != Generation || (E.RIP == GuestRIP && E.Hash == ProbeHash && E.Ranges == ProbeRanges)) {
          Slot = Idx;
          break;
        }
      }
      auto& E = VolatileRipCache[Slot];
      E.Buffer = Buffer;
      E.Generation = Generation;
      E.RIP = GuestRIP;
      E.Hash = ProbeHash;
      E.Host = reinterpret_cast<uintptr_t>(CodePtr);
      E.Ranges = std::move(ProbeRanges);
    }
  }
  return reinterpret_cast<uintptr_t>(CodePtr);
}

// Puts back the translation of GuestRIP from the current code buffer when the guest bytes it was compiled from are back
// (same decode, same hash). Returns 0 (decoder reset for a normal compile) otherwise.
uintptr_t ContextImpl::TryReuseBlock(FEXCore::Core::InternalThreadState* Thread, uint64_t GuestRIP, uint64_t MaxInst) {
  if (Thread->CurrentFrame->State.flags[X86State::RFLAG_TF_RAW_LOC]) {
    return 0;
  }
  ReuseEntry Entry;
  {
    std::scoped_lock lk(ReuseCacheMutex);
    auto It = ReuseCache.find(GuestRIP);
    if (It == ReuseCache.end()) {
      return 0;
    }
    Entry = It->second;
  }
  if (Entry.Buffer != Thread->CPUBackend->GetCurrentCodeBufferPtr() || Entry.Generation != Thread->CPUBackend->GetCurrentCodeBufferGeneration()) {
    return 0;
  }

  Thread->FrontendDecoder->DecodeLoop(reinterpret_cast<const uint8_t*>(GuestRIP));
  const auto* BlockInfo = Thread->FrontendDecoder->GetDecodedBlockInfo();
  // Protect the pages before the bytes are compared, like GenerateIR does before its last decode: a write from then on
  // faults and waits for CodeInvalidationMutex, then invalidates the block that is put back here.
  for (auto CodePage : BlockInfo->CodePages) {
    if (!Thread->LookupCache->HasCodeInPage(CodePage) && SyscallHandler->QueryGuestExecutableRange(Thread, CodePage).Writable) {
      SyscallHandler->MarkGuestExecutableRange(Thread, CodePage, FEXCore::Utils::FEX_PAGE_SIZE);
    }
  }
  if (HashDecodedBlocks(BlockInfo) != Entry.Hash) {
    Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, MaxInst);
    return 0;
  }

  fextl::vector<uint64_t> CodePages(BlockInfo->CodePages.begin(), BlockInfo->CodePages.end());
  for (auto CodePage : CodePages) {
    if (Thread->LookupCache->AddBlockExecutableRange(Thread, BlockInfo->EntryPoints, CodePage, FEXCore::Utils::FEX_PAGE_SIZE)) {
      SyscallHandler->MarkGuestExecutableRange(Thread, CodePage, FEXCore::Utils::FEX_PAGE_SIZE);
    }
  }
  Thread->LookupCache->AddBlockMapping(Thread, GuestRIP, CodePages, reinterpret_cast<void*>(Entry.Host));

  Thread->FrontendDecoder->DelayedDisownBuffer();
  Thread->FrontendDecoder->ValidateDisownedOrFree();
  Thread->OpDispatcher->ValidateDisownedOrFree();
  return Entry.Host;
}

uintptr_t ContextImpl::CompileBlock(FEXCore::Core::CpuStateFrame* Frame, uint64_t GuestRIP, uint64_t MaxInst) {
  const auto HostCode = CompileBlockLocked(Frame, GuestRIP, MaxInst);

  // Safe point: no locks are held here. If a compile (in this or any other thread) started a new CodeBuffer
  // generation, retire the older ones now so that their memory can be released as soon as every thread has
  // left them. Only one thread needs to do this per generation switch.
  if (RetirePending.load(std::memory_order_acquire) && RetirePending.exchange(false, std::memory_order_acq_rel)) {
    RetireOldCodeBuffers(Frame->Thread);
  }

  return HostCode;
}

uintptr_t ContextImpl::CompileBlockLocked(FEXCore::Core::CpuStateFrame* Frame, uint64_t GuestRIP, uint64_t MaxInst) {
  if constexpr (BLOCK_DEBUGGING) {
    // Block debugging logic is hand-written and needs to be handled with care.
    // Force MaxInst to only be one in this case.
    MaxInst = 1;

    // If the entrypoint is part of the single step targets then single step it.
    if (BlockDebuggerTracker.IsSingleStepTarget(GuestRIP)) {
      return CompileSingleStep(Frame, GuestRIP);
    }
  }

  auto Thread = Frame->Thread;
  FEXCORE_PROFILE_SCOPED("CompileBlock");
  FEXCORE_PROFILE_ACCUMULATION(Thread, AccumulatedJITTime);

  static_cast<ContextImpl*>(Thread->CTX)->SyscallHandler->PreCompile();

  // Invalidate might take a unique lock on this, to guarantee that during invalidation no code gets compiled
  auto lk = GuardSignalDeferringSection<std::shared_lock>(CodeInvalidationMutex, Thread);

  // Is the code in the cache?
  // The backends only check L1 and L2, not L3
  if (auto HostCode = Thread->LookupCache->FindBlock(Thread, GuestRIP)) {
    return HostCode;
  }

  if (IsVolatileCode(GuestRIP)) {
    return Thread->VolatileEntryHost = CompileVolatileBlock(Thread, GuestRIP);
  }

  // Threads running the same code miss on the same entry at the same time. If they each compile it, the copies fill the code
  // buffer and the clear that follows makes all of them miss together again. So take turns, and look again when it's our turn.
  // No fork can see this held: forking takes CodeInvalidationMutex exclusively.
  std::lock_guard EntryCompileLock(EntryCompileLocks[(GuestRIP ^ (GuestRIP >> 10) ^ (GuestRIP >> 20)) % EntryCompileLocks.size()]);
  if (auto HostCode = Thread->LookupCache->FindBlock(Thread, GuestRIP)) {
    return HostCode;
  }

  Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, MaxInst);

  if (!SyscallHandler->HasGuestBreakpoints()) {
    if (auto Host = TryReuseBlock(Thread, GuestRIP, MaxInst)) {
      return Host;
    }
  }

  std::optional<ExecutableFileSectionInfo> Region = SyscallHandler->LookupExecutableFileSection(Thread, GuestRIP);
  std::optional<DiskCache::CodeHitData> Hit;
  std::optional<uint64_t> DiskCacheGuestCodeKey;
  {
    FEXCORE_PROFILE_ACCUMULATION(Thread, AccumulatedDiskCacheLookupTime);
    if (!SyscallHandler->HasGuestBreakpoints()) {
      Hit = DiskCache.Lookup(Thread, Region, GuestRIP, DiskCacheGuestCodeKey);
    }
    // Persisted code can predate volatile-page promotion and omit the decoder's boundary/SMC policy.
    if (Hit && !DiskCache.IsValidating() &&
        std::none_of(Hit->GuestPages.begin(), Hit->GuestPages.end(), [&](auto Page) { return IsVolatileCode(Page); })) {
      // Load the code before its pages are tracked: that may start a new code buffer, whose lookup cache tracks no pages yet.
      auto LoadedCode = Thread->CPUBackend->LoadCachedCode(Hit->HostCode);

      bool NewPages = false;
      for (auto& CodePage : Hit->GuestPages) {
        if (Thread->LookupCache->AddBlockExecutableRange(Thread, Hit->EntryPointRIPs, CodePage, FEXCore::Utils::FEX_PAGE_SIZE)) {
          SyscallHandler->MarkGuestExecutableRange(Thread, CodePage, FEXCore::Utils::FEX_PAGE_SIZE);
          NewPages = true;
        }
      }

      // Another thread may have written to a page that wasn't tracked yet since the lookup read it, which nothing would
      // report, so check its code again. The loaded copy stays unused if it changed.
      if (LoadedCode.BlockBegin && (!NewPages || DiskCache.GuestCodeUnchanged(*Hit))) {
        LOGMAN_THROW_A_FMT(Hit->EntryPointRIPs.size() == Hit->EntryPointHostOffsets.size(), "Mismatched Disk Cache entrypoint pairs!");

        uintptr_t CachedHostCode = 0;
        for (size_t i = 0; i < Hit->EntryPointRIPs.size(); i++) {
          void* HostAddr = LoadedCode.BlockBegin + Hit->EntryPointHostOffsets[i];
          Thread->LookupCache->AddBlockMapping(Thread, Hit->EntryPointRIPs[i], Hit->GuestPages, HostAddr);
          if (Hit->EntryPointRIPs[i] == GuestRIP) {
            CachedHostCode = reinterpret_cast<uintptr_t>(HostAddr);
          }
        }

        LOGMAN_THROW_A_FMT(CachedHostCode != 0, "Couldn't find GuestRIP in Disk Cache entrypoints!");

        FEXCORE_PROFILE_INSTANT_INCREMENT(Thread, AccumulatedDiskCacheHitCount, 1);
        Thread->FrontendDecoder->DelayedDisownBuffer();

        Thread->FrontendDecoder->ValidateDisownedOrFree();
        Thread->OpDispatcher->ValidateDisownedOrFree();
        return CachedHostCode;
      }
    }
    FEXCORE_PROFILE_INSTANT_INCREMENT(Thread, AccumulatedDiskCacheMissCount, 1);
  }

  // Accumulate a JIT count now, as even if another thread raced us, it should count as a compile.
  FEXCORE_PROFILE_INSTANT_INCREMENT(Thread, AccumulatedJITCount, 1);

  auto [CompiledCode, DebugData, StartAddr, Length, NeedsAddGuestCodeRanges] = CompileCode(Thread, GuestRIP, MaxInst);
  auto CodePtr = CompiledCode.EntryPoints[GuestRIP];
  if (CodePtr == nullptr) {
    return 0;
  } else if (!DebugData) {
    // DebugData wasn't populated, indicating another thread raced us for compiling this block
    return reinterpret_cast<uintptr_t>(CodePtr);
  }

  if (DiskCacheGuestCodeKey && Hit && DiskCache.IsValidating()) {
    DiskCache.Validate(*DiskCacheGuestCodeKey, *Hit, CompiledCode, Region);
  }

  // if this ever fires, we need to serialize the offset into disk cache
  LOGMAN_THROW_A_FMT(StartAddr == GuestRIP, "StartAddr offset from GuestRIP");

  // The core managed to compile the code.
  if (Config.BlockJITNaming()) {
    auto FragmentBasePtr = CompiledCode.BlockBegin;

    auto GuestRIPLookup = SyscallHandler->LookupExecutableFileSection(Thread, GuestRIP);
    const auto& Opcodes = DebugData->GuestOpcodes;

    if (!Opcodes.empty()) {
      // One line for each guest instruction the block records (its entry points and every instruction with side effects),
      // covering the host code up to the next one, so a host PC sampled in a loop names the guest instruction it runs.
      // A multiblock's subblocks would all be named after the block's first instruction.
      const auto Register = [&](uint64_t HostStart, uint64_t HostEnd, uint64_t RIP) {
        if (HostEnd <= HostStart) {
          return;
        }
        if (GuestRIPLookup) {
          Symbols.Register(Thread->SymbolBuffer.get(), FragmentBasePtr + HostStart, HostEnd - HostStart,
                           GuestRIPLookup->FileInfo.Filename, RIP - GuestRIPLookup->FileStartVA);
        } else {
          Symbols.Register(Thread->SymbolBuffer.get(), FragmentBasePtr + HostStart, RIP, HostEnd - HostStart);
        }
      };
      Register(0, Opcodes.front().HostEntryOffset, GuestRIP);
      for (size_t i = 0; i < Opcodes.size(); i++) {
        const uint64_t End = i + 1 < Opcodes.size() ? Opcodes[i + 1].HostEntryOffset : DebugData->HostCodeSize;
        Register(Opcodes[i].HostEntryOffset, End, GuestRIP + Opcodes[i].GuestEntryOffset);
      }
    } else if (DebugData->Subblocks.size()) {
      for (auto& Subblock : DebugData->Subblocks) {
        auto BlockBasePtr = FragmentBasePtr + Subblock.HostCodeOffset;
        if (GuestRIPLookup) {
          Symbols.Register(Thread->SymbolBuffer.get(), BlockBasePtr, CompiledCode.Size, GuestRIPLookup->FileInfo.Filename,
                           GuestRIP - GuestRIPLookup->FileStartVA);
        } else {
          Symbols.Register(Thread->SymbolBuffer.get(), BlockBasePtr, GuestRIP, Subblock.HostCodeSize);
        }
      }
    } else {
      if (GuestRIPLookup) {
        Symbols.Register(Thread->SymbolBuffer.get(), FragmentBasePtr, CompiledCode.Size, GuestRIPLookup->FileInfo.Filename,
                         GuestRIP - GuestRIPLookup->FileStartVA);
      } else {
        Symbols.Register(Thread->SymbolBuffer.get(), FragmentBasePtr, GuestRIP, CompiledCode.Size);
      }
    }
    // Written out now: a thread that goes on to run this block forever (a hang) compiles nothing more that would.
    Symbols.Flush(Thread->SymbolBuffer.get());
  }

  if (Config.LibraryJITNaming() || Config.GDBSymbols()) {
    auto MappedSection = SyscallHandler->LookupExecutableFileSection(Thread, GuestRIP);
    if (MappedSection) {
      if (Config.LibraryJITNaming()) {
        Symbols.RegisterNamedRegion(Thread->SymbolBuffer.get(), CodePtr, DebugData->HostCodeSize, MappedSection->FileInfo.Filename);
      }

      if (Config.GDBSymbols()) {
        GDBJITRegister(MappedSection->FileInfo, MappedSection->FileStartVA, GuestRIP, (uintptr_t)CodePtr, *DebugData);
      }
    }
  }

  fextl::vector<uint64_t> CodePages;

  if (NeedsAddGuestCodeRanges) {
    // Track in the guest to host map all entrypoints for all pages the compiled block touches, if any page didn't previously
    // contain code, inform the frontend so it can setup SMC detection.
    auto BlockInfo = Thread->FrontendDecoder->GetDecodedBlockInfo();
    CodePages.reserve(BlockInfo->CodePages.size());
    CodePages.insert(CodePages.end(), BlockInfo->CodePages.begin(), BlockInfo->CodePages.end());
    for (auto CodePage : BlockInfo->CodePages) {
      if (Thread->LookupCache->AddBlockExecutableRange(Thread, BlockInfo->EntryPoints, CodePage, FEXCore::Utils::FEX_PAGE_SIZE)) {
        SyscallHandler->MarkGuestExecutableRange(Thread, CodePage, FEXCore::Utils::FEX_PAGE_SIZE);
      }
    }
  }

  // Disk Cache
  if (!CodeCache.IsGeneratingCache) {
    if (DiskCacheGuestCodeKey && !CompiledCode.SkipDiskCache) {
      std::span<const FEXCore::CPU::Relocation> Relocations;
      if (DebugData && DebugData->Relocations) {
        Relocations = *DebugData->Relocations;
      }
      std::span<const uint8_t> GuestCode = {reinterpret_cast<const uint8_t*>(StartAddr), Length};
      const Frontend::Decoder::DecodedBlockInformation* BlockInfo =
        NeedsAddGuestCodeRanges ? Thread->FrontendDecoder->GetDecodedBlockInfo() : nullptr;
      DiskCache.Store(Thread, Region, GuestRIP, *DiskCacheGuestCodeKey, GuestCode, CompiledCode, Relocations, BlockInfo);
    }

    if (CodeMapWriter && Region && Region->FileStartVA != 0) {
      CodeMapWriter->AppendBlock(*Region, GuestRIP);
    }
  }

  // Insert to lookup cache
  for (auto [GuestAddr, HostAddr] : CompiledCode.EntryPoints) {
    Thread->LookupCache->AddBlockMapping(Thread, GuestAddr, CodePages, HostAddr);
  }

  // Remember translations of code that can be rewritten, for TryReuseBlock.
  if (NeedsAddGuestCodeRanges && Thread->ReuseDecodeHash && !SyscallHandler->HasGuestBreakpoints() &&
      !Thread->CurrentFrame->State.flags[X86State::RFLAG_TF_RAW_LOC] && SyscallHandler->QueryGuestExecutableRange(Thread, GuestRIP).Writable) {
    std::scoped_lock lk(ReuseCacheMutex);
    if (ReuseCache.size() >= 262144) {
      ReuseCache.clear();
    }
    ReuseCache[GuestRIP] = {Thread->ReuseDecodeHash, reinterpret_cast<uintptr_t>(CodePtr), Thread->CPUBackend->GetCurrentCodeBufferPtr(),
                            Thread->CPUBackend->GetCurrentCodeBufferGeneration()};
  }

  // Clear any relocations that might have been generated
  if (!CodeCache.IsGeneratingCache) {
    Thread->CPUBackend->ClearRelocations();
  }

  Thread->FrontendDecoder->ValidateDisownedOrFree();
  Thread->OpDispatcher->ValidateDisownedOrFree();

  return (uintptr_t)CodePtr;
}

uintptr_t ContextImpl::CompileSingleStep(FEXCore::Core::CpuStateFrame* Frame, uint64_t GuestRIP) {
  FEXCORE_PROFILE_SCOPED("CompileSingleStep");
  auto Thread = Frame->Thread;

  static_cast<ContextImpl*>(Thread->CTX)->SyscallHandler->PreCompile();

  // Invalidate might take a unique lock on this, to guarantee that during invalidation no code gets compiled
  auto lk = GuardSignalDeferringSection<std::shared_lock>(CodeInvalidationMutex, Thread);

  Thread->FrontendDecoder->SetupDecodeInstructionsAtEntry(Thread, GuestRIP, 1);
  auto [CompiledCode, DebugData, StartAddr, Length, _] = CompileCode(Thread, GuestRIP, 1);
  auto CodePtr = CompiledCode.EntryPoints[GuestRIP];
  if (CodePtr == nullptr) {
    return 0;
  }

  // Clear any relocations that might have been generated
  Thread->CPUBackend->ClearRelocations();

  return (uintptr_t)CodePtr;
}

void ContextImpl::RetireOldCodeBuffers(FEXCore::Core::InternalThreadState* Thread) {
  FEXCORE_PROFILE_SCOPED("RetireOldCodeBuffers");

  // Exclusive section: no thread is compiling, linking blocks or invalidating code while this runs.
  // Threads executing JIT code are not stopped; everything below only ever makes them fall back to the
  // dispatcher (the same guarantees cross-thread SMC invalidation relies on).
  auto lk = GuardSignalDeferringSection(CodeInvalidationMutex, Thread);

  // Collect every live generation other than the latest one. Strong references keep them alive for the
  // duration of this function only; the memory itself is released once the last thread leaves a generation.
  fextl::vector<fextl::shared_ptr<CPU::CodeBuffer>> Retired;
  {
    std::scoped_lock lk2 {CodeBufferListLock};
    const auto* Latest = GetLatestIfAllocated();
    auto it = CodeBufferList.begin();
    while (it != CodeBufferList.end()) {
      auto Strong = it->lock();
      if (!Strong) {
        it = CodeBufferList.erase(it);
        continue;
      }
      if (Strong.get() != Latest && !Strong->Retired) {
        Strong->Retired = true;
        Retired.emplace_back(std::move(Strong));
      }
      ++it;
    }
  }

  if (Retired.empty()) {
    return;
  }

  // 1. Delink every block of the retired generations and drop their L3 lookup data. From now on, no block of
  //    a retired generation can reach another block without a cache lookup, and no lookup can find one.
  for (auto& Buffer : Retired) {
    auto WriteLock = Buffer->LookupCache->AcquireWriteLock();
    Buffer->LookupCache->Retire(WriteLock);
  }

  // 2. Clear the L1/L2 caches and call-ret stacks of every thread still executing from a retired generation.
  //    Their next block exit misses everything, enters CompileBlock, and CheckCodeBufferUpdate migrates them.
  //    A thread's Shared map only changes inside the compile path (excluded by the exclusive lock above).
  {
    std::lock_guard lk3(ThreadListLock);
    for (auto* T : ThreadList) {
      const auto* Shared = T->LookupCache->Shared;
      const bool InRetired = std::any_of(Retired.begin(), Retired.end(),
                                         [Shared](const auto& Buffer) { return Buffer->LookupCache.get() == Shared; });
      if (!InRetired) {
        continue;
      }
      T->LookupCache->InvalidateAllCachedCode();
      if (T->CallRetStackBase) {
        // This may cause access violations in the thread on Windows as zeroing is not atomic, this is handled by the frontend
        Allocator::VirtualDontNeed(T->CallRetStackBase, FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);
      }
    }
  }

#if !defined(_WIN32) && defined(MADV_COLD)
  // 3. Nothing can look these generations up anymore. Any thread still inside one leaves at its next block exit
  //    (or when it returns from a blocking syscall / signal handler). Tell the kernel to reclaim these pages first
  //    under memory pressure. This is a hint only: no I/O happens unless the system is short on memory.
  for (auto& Buffer : Retired) {
    ::madvise(Buffer->GetBufferBase(), Buffer->TotalAllocationSize(), MADV_COLD);
  }
#endif
}

void ContextImpl::InvalidateCodeBuffersCodeRange(uint64_t Start, uint64_t Length) {
  FEXCORE_PROFILE_SCOPED("InvalidateCodeBuffersCodeRange");

  LOGMAN_THROW_A_FMT(CodeInvalidationMutex.try_lock() == false, "CodeInvalidationMutex needs to be unique_locked here");
  std::scoped_lock lk {CodeBufferListLock};
  auto it = CodeBufferList.begin();
  while (it != CodeBufferList.end()) {
    if (auto Strong = it->lock()) {
      Strong->LookupCache->InvalidateRange(Start, Length);
      it++;
    } else {
      it = CodeBufferList.erase(it);
    }
  }
}

#ifdef _WIN32
extern "C" LONG WINAPI NtQueryVirtualMemory(HANDLE, LPCVOID, ULONG, PVOID, SIZE_T, SIZE_T*);

// Makes every entry of a call-ret stack miss without decommitting all of it: decommitting and recommitting 4MiB is an
// mmap and an mprotect under Wine, and the touched pages then fault back in, for every thread on every code
// invalidation. Resident pages get the guest RIP of each entry zeroed, so a return compares unequal and takes the slow
// path; aligned 64-bit stores are atomic, so a racing thread never sees a torn entry. Every other page is decommitted:
// a page that isn't resident was either never written, which makes that free, or was compressed or paged out with its
// entries still in it, and those must not come back. The stack starts at Start and moves through memory a page at a
// time, so its resident pages are contiguous around Start: query outwards in chunks until a chunk has none, then
// decommit the rest of that side at once. Called with CodeInvalidationMutex held.
static void InvalidateCallRetStack(uint64_t Base, uint64_t End, uint64_t Start) {
  struct WorkingSetExInfo {
    void* VirtualAddress;
    uintptr_t Attributes; // Bit 0: Valid (resident)
  };
  constexpr ULONG MemoryWorkingSetExInformation = 4;
  constexpr size_t ChunkPages = 16;
  constexpr uint64_t PageSize = FEXCore::Utils::FEX_PAGE_SIZE;

  auto Decommit = [](uint64_t Address, uint64_t Size) {
    if (Size) {
      Allocator::VirtualDontNeed(reinterpret_cast<void*>(Address), Size);
    }
  };

  // Clears [Address, Address + Pages * PageSize): zeroes its resident pages and decommits runs of the others.
  // Returns how many were resident, or -1 on failure.
  auto ClearChunk = [&Decommit](uint64_t Address, size_t Pages) -> int {
    WorkingSetExInfo Info[ChunkPages];
    for (size_t i = 0; i < Pages; i++) {
      Info[i] = {reinterpret_cast<void*>(Address + i * PageSize), 0};
    }
    if (NtQueryVirtualMemory(GetCurrentProcess(), nullptr, MemoryWorkingSetExInformation, Info, Pages * sizeof(Info[0]), nullptr)) {
      return -1;
    }
    int Resident = 0;
    size_t RunStart = 0;
    for (size_t i = 0; i < Pages; i++) {
      if (!(Info[i].Attributes & 1)) {
        continue;
      }
      Decommit(Address + RunStart * PageSize, (i - RunStart) * PageSize);
      RunStart = i + 1;
      Resident++;
      // Entries are {guest RIP, host address} pairs.
      auto Entry = reinterpret_cast<uint64_t*>(Info[i].VirtualAddress);
      for (size_t j = 0; j < PageSize / sizeof(uint64_t); j += 2) {
        std::atomic_ref<uint64_t>(Entry[j]).store(0, std::memory_order_relaxed);
      }
    }
    Decommit(Address + RunStart * PageSize, (Pages - RunStart) * PageSize);
    return Resident;
  };

  Start &= ~(PageSize - 1);
  // Downwards from Start (pushes), then upwards from it (pops past the start).
  uint64_t Address = Start + PageSize;
  while (Address > Base) {
    const auto Low = std::max(Base, Address - ChunkPages * PageSize);
    const int Resident = ClearChunk(Low, (Address - Low) / PageSize);
    if (Resident < 0) {
      Allocator::VirtualDontNeed(reinterpret_cast<void*>(Base), End - Base);
      return;
    }
    Address = Low;
    if (!Resident) {
      break;
    }
  }
  Decommit(Base, Address - Base);
  Address = Start + PageSize;
  while (Address < End) {
    const auto High = std::min(End, Address + ChunkPages * PageSize);
    const int Resident = ClearChunk(Address, (High - Address) / PageSize);
    if (Resident < 0) {
      Allocator::VirtualDontNeed(reinterpret_cast<void*>(Base), End - Base);
      return;
    }
    Address = High;
    if (!Resident) {
      break;
    }
  }
  Decommit(Address, End - Address);
}
#endif

void ContextImpl::InvalidateThreadCachedCodeRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Start, uint64_t Length) {
  LOGMAN_THROW_A_FMT(CodeInvalidationMutex.try_lock() == false, "CodeInvalidationMutex needs to be unique_locked here");

  // Ensures now-modified mappings aren't cached as being in their previous non-executable state.
  // Accessing FrontendDecoder is safe as the thread's code invalidation mutex must be locked here.
  Thread->FrontendDecoder->ResetExecutableRangeCache();

  if (Thread->LookupCache->InvalidateCacheRange(Start, Length)) {
    FEXCORE_PROFILE_SCOPED("InvalidateCallRet");

#ifdef _WIN32
    // The call-ret stack starts a quarter of the way up (see FEX::Windows::CallRetStack::GetInfoThread).
    const auto Base = reinterpret_cast<uint64_t>(Thread->CallRetStackBase);
    InvalidateCallRetStack(Base, Base + FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE,
                           Base + FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE / 4);
#else
    // This may cause access violations in the thread on Windows as zeroing is not atomic, this is handled by the frontend
    Allocator::VirtualDontNeed(Thread->CallRetStackBase, FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE);
#endif
  }
}

void ContextImpl::ThreadRemoveCodeEntryFromJit(FEXCore::Core::CpuStateFrame* Frame, uint64_t GuestRIP) {
  static_cast<ContextImpl*>(Frame->Thread->CTX)->SyscallHandler->InvalidateGuestCodeRange(Frame->Thread, GuestRIP, 1);
}

std::optional<CustomIRResult>
ContextImpl::AddCustomIREntrypoint(uintptr_t Entrypoint, CustomIREntrypointHandler Handler, void* Creator, void* Data) {
  LOGMAN_THROW_A_FMT(Config.Is64BitMode || !(Entrypoint >> 32), "64-bit Entrypoint in 32-bit mode {:x}", Entrypoint);

  std::unique_lock lk(CustomIRMutex);

  auto InsertedIterator = CustomIRHandlers.emplace(Entrypoint, CustomIRHandlerEntry {Handler, Creator, Data});
  HasCustomIRHandlers = true;

  if (!InsertedIterator.second) {
    const auto& [fn, Creator, Data] = InsertedIterator.first->second;
    return CustomIRResult(Creator, Data);
  }

  return std::nullopt;
}

void ContextImpl::AddThunkTrampolineIRHandler(uintptr_t Entrypoint, uintptr_t GuestThunkEntrypoint) {
  LOGMAN_THROW_A_FMT(Entrypoint, "Tried to link null pointer address to guest function");
  LOGMAN_THROW_A_FMT(GuestThunkEntrypoint, "Tried to link address to null pointer guest function");
  if (!Config.Is64BitMode) {
    LOGMAN_THROW_A_FMT((Entrypoint >> 32) == 0, "Tried to link 64-bit address in 32-bit mode");
    LOGMAN_THROW_A_FMT((GuestThunkEntrypoint >> 32) == 0, "Tried to link 64-bit address in 32-bit mode");
  }

  LogMan::Msg::DFmt("Thunks: Adding guest trampoline from address {:#x} to guest function {:#x}", Entrypoint, GuestThunkEntrypoint);

  auto Result = AddCustomIREntrypoint(
    Entrypoint,
    [this, GuestThunkEntrypoint](uintptr_t Entrypoint, FEXCore::IR::IREmitter* emit) {
      auto IRHeader = emit->_IRHeader(emit->Invalid(), Entrypoint, 0, 0, 0, 0);
      auto Block = emit->CreateCodeNode(true, 0);
      IRHeader.first->Blocks = emit->WrapNode(Block);
      emit->SetCurrentCodeBlock(Block);

      const auto GPRSize = this->Config.Is64BitMode ? IR::OpSize::i64Bit : IR::OpSize::i32Bit;

      // Thunk entry-points don't get cached, don't need to be padded.
      if (GPRSize == IR::OpSize::i64Bit) {
        IR::Ref R = emit->_StoreRegister(emit->Constant(Entrypoint), GPRSize);
        R->Reg = IR::PhysicalRegister(IR::RegClass::GPRFixed, X86State::REG_R11).Raw;
      } else {
        emit->_StoreContextFPR(GPRSize, emit->_VCastFromGPR(IR::OpSize::i64Bit, IR::OpSize::i64Bit, emit->Constant(Entrypoint)),
                               offsetof(Core::CPUState, mm[0][0]));
      }
      emit->_ExitFunction(IR::OpSize::i64Bit, emit->Constant(GuestThunkEntrypoint), IR::BranchHint::None, emit->Invalid(), emit->Invalid());
    },
    ThunkHandler, (void*)GuestThunkEntrypoint);

  if (Result.has_value()) {
    if (Result->Creator != ThunkHandler) {
      ERROR_AND_DIE_FMT("Input address for AddThunkTrampoline is already linked by another module");
    }
    if (Result->Data != (void*)GuestThunkEntrypoint) {
      // NOTE: This may happen in Vulkan thunks if the Vulkan driver resolves two different symbols
      //       to the same function (e.g. vkGetPhysicalDeviceFeatures2/vkGetPhysicalDeviceFeatures2KHR)
      LogMan::Msg::EFmt("Input address for AddThunkTrampoline is already linked elsewhere");
    }
  }
}

void ContextImpl::AddForceTSOInformation(const IntervalList<uint64_t>& ValidRanges, fextl::set<uint64_t>&& Instructions) {
  LogMan::Throw::AFmt(CodeInvalidationMutex.try_lock() == false, "CodeInvalidationMutex needs to be unique_locked here");
  ForceTSOValidRanges.Insert(ValidRanges);
  ForceTSOInstructions.merge(std::move(Instructions));
}

void ContextImpl::RemoveForceTSOInformation(uint64_t Address, uint64_t Size) {
  LogMan::Throw::AFmt(CodeInvalidationMutex.try_lock() == false, "CodeInvalidationMutex needs to be unique_locked here");

  ForceTSOValidRanges.Remove({Address, Address + Size});
  TSODisabledRanges.Remove({Address, Address + Size});
  ForceTSOInstructions.erase(ForceTSOInstructions.lower_bound(Address), ForceTSOInstructions.upper_bound(Address + Size));
}

void ContextImpl::MarkMonoBackpatcherBlock(uint64_t BlockEntry) {
  MonoBackpatcherBlock.store(BlockEntry, std::memory_order_relaxed);
}

void ContextImpl::RemoveCustomIREntrypoint(FEXCore::Core::InternalThreadState* Thread, uintptr_t Entrypoint) {
  LOGMAN_THROW_A_FMT(Config.Is64BitMode || !(Entrypoint >> 32), "64-bit Entrypoint in 32-bit mode {:x}", Entrypoint);

  std::scoped_lock lk(CustomIRMutex);

  CustomIRHandlers.erase(Entrypoint);
  HasCustomIRHandlers = !CustomIRHandlers.empty();
  SyscallHandler->InvalidateGuestCodeRange(Thread, Entrypoint, 1);
}

void ContextImpl::MonoBackpatcherWrite(FEXCore::Core::CpuStateFrame* Frame, uint8_t Size, uint64_t Address, uint64_t Value) {
  auto Thread = Frame->Thread;
  auto CTX = static_cast<ContextImpl*>(Thread->CTX);
  {
    auto lk = GuardSignalDeferringSection(CTX->CodeInvalidationMutex, Thread);

    if (Size == 8) {
      *reinterpret_cast<uint64_t*>(Address) = Value;
    } else if (Size == 4) {
      *reinterpret_cast<uint32_t*>(Address) = Value;
    } else {
      ERROR_AND_DIE_FMT("Unexpected write size for backpatcher: {}", Size);
    }
  }

  CTX->SyscallHandler->InvalidateGuestCodeRange(Thread, Address, Size);
}

void ContextImpl::ConfigureAOTGen(FEXCore::Core::InternalThreadState* Thread, fextl::set<uint64_t>* ExternalBranches, uint64_t SectionMaxAddress) {
  Thread->FrontendDecoder->SetExternalBranches(ExternalBranches);
}
} // namespace FEXCore::Context
