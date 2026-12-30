// SPDX-License-Identifier: MIT
/*
$info$
tags: Bin|ARM64EC
desc: Implements the ARM64EC BT module API using FEXCore
$end_info$
*/

#include <FEXCore/fextl/fmt.h>
#include <atomic>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <FEXCore/Core/X86Enums.h>
#include <FEXCore/Core/SignalDelegator.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Core/DiskCacheFileMapper.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <FEXCore/Config/Config.h>
#include <FEXCore/Utils/Allocator.h>
#include <FEXCore/Utils/GuestCodeRead.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/Threads.h>
#include <FEXCore/Utils/Profiler.h>
#include <FEXCore/Utils/SHMStats.h>
#include <FEXCore/Utils/EnumOperators.h>
#include <FEXCore/Utils/EnumUtils.h>
#include <FEXCore/Utils/FPState.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/MathUtils.h>
#include <FEXCore/Utils/TypeDefines.h>
#include <FEXCore/Utils/SignalScopeGuards.h>

#include "Windows/Common/Allocator.h"
#include "Windows/Common/Arm64ECFPCRState.h"
#include "Windows/Common/EnvironmentVariablesHandling.h"
#include "Windows/Common/FEXUnixLib.h"
#include "Common/CallRetStack.h"
#include "Common/JITGuardPage.h"
#include "Common/Config.h"
#include "Common/Exception.h"
#include "Common/ImageTracker.h"
#include "Common/InvalidationTracker.h"
#include "Common/Threads.h"
#include "Common/OvercommitTracker.h"
#include "Common/TSOHandlerConfig.h"
#include "Common/CPUFeatures.h"
#include "Common/Logging.h"
#include "Common/Module.h"
#include "Common/CRT/CRT.h"
#include "Common/PortabilityInfo.h"
#include "Common/Handle.h"
#include "DummyHandlers.h"
#include "BTInterface.h"
#include "Windows/Common/SHMStats.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <type_traits>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <utility>
#include <ntstatus.h>
#include <windef.h>
#include <winternl.h>
#include <winnt.h>
#include <wine/debug.h>

namespace Exception {
class ECSyscallHandler;
}

extern "C" {
extern IMAGE_DOS_HEADER __ImageBase; // Provided by the linker

extern void* ExitFunctionEC;
extern void* CheckCall;
extern void* ExitFunctionSuspendPoint;
extern void* ExitFunctionSuspendResumePoint;
extern uint64_t SyscallTable[];
extern uint64_t SyscallTableEnd[];

static_assert((offsetof(FEXCore::Core::InternalThreadState, InterruptFaultPage.InternalData.SuspendDoorbell) - offsetof(FEXCore::Core::InternalThreadState, BaseFrameState)) == 7888, "Module.S ExitFunctionEC SuspendDoorbell offset mismatch");
static_assert(offsetof(FEXCore::Core::CpuStateFrame, AFPActive) == 0x668, "Module.S ExitFunctionEC AFPActive offset mismatch");

void* X64ReturnInstr; // See Module.S
uintptr_t NtDllBase;

// Exports on ARM64EC point to x64 fast forward sequences to allow for redirecting to the JIT if functions are hotpatched. This LUT is from their addresses to the relative addresses of the native code exports.
uint32_t* NtDllRedirectionLUT;
uint32_t NtDllRedirectionLUTSize;

// Wine doesn't support issuing direct system calls with SVC, and like Windows it also doesn't have 'stable' syscall numbers
void* WineSyscallDispatcher;
uint64_t WineNtContinueSyscallId;
uint64_t WineNtAllocateVirtualMemorySyscallId;
uint64_t WineNtProtectVirtualMemorySyscallId;
uint64_t WineNtRaiseExceptionSyscallId;

NTSTATUS NtContinueNative(ARM64_NT_CONTEXT* NativeContext, BOOLEAN Alert);
NTSTATUS NtAllocateVirtualMemoryNative(HANDLE, PVOID*, ULONG_PTR, SIZE_T*, ULONG, ULONG);
NTSTATUS NtProtectVirtualMemoryNative(HANDLE, PVOID*, SIZE_T*, ULONG, ULONG*);
NTSTATUS NtRaiseExceptionNative(EXCEPTION_RECORD*, ARM64_NT_CONTEXT*, BOOL);
static fextl::string AppConfigName {};

[[noreturn]]
void JumpSetStack(uintptr_t PC, uintptr_t SP);
}

struct ThreadCPUArea {
  static constexpr size_t TEBCPUAreaOffset = 0x1788;
  CHPE_V2_CPU_AREA_INFO* Area;

  explicit ThreadCPUArea(_TEB* TEB)
    : Area(*reinterpret_cast<CHPE_V2_CPU_AREA_INFO**>(reinterpret_cast<uintptr_t>(TEB) + TEBCPUAreaOffset)) {}

  uint64_t& EmulatorStackLimit() const {
    return Area->EmulatorStackLimit;
  }

  uint64_t& EmulatorStackBase() const {
    return Area->EmulatorStackBase;
  }

  ARM64EC_NT_CONTEXT& ContextAmd64() const {
    return *Area->ContextAmd64;
  }

  FEXCore::Core::CpuStateFrame*& StateFrame() const {
    return reinterpret_cast<FEXCore::Core::CpuStateFrame*&>(Area->EmulatorData[0]);
  }

  FEXCore::Core::InternalThreadState*& ThreadState() const {
    return reinterpret_cast<FEXCore::Core::InternalThreadState*&>(Area->EmulatorData[1]);
  }

  uint64_t& DispatcherLoopTopEnterEC() const {
    return reinterpret_cast<uint64_t&>(Area->EmulatorData[2]);
  }

  uint64_t& DispatcherLoopTopEnterECFillSRA() const {
    return reinterpret_cast<uint64_t&>(Area->EmulatorData[3]);
  }
};

struct FrontendThreadData {
  bool InLockedRWXRead {};
};

namespace {
fextl::unique_ptr<FEXCore::Context::Context> CTX;
fextl::unique_ptr<FEX::DummyHandlers::DummySignalDelegator> SignalDelegator;
fextl::unique_ptr<Exception::ECSyscallHandler> SyscallHandler;
fextl::unique_ptr<FEX::Windows::StatAlloc> StatAllocHandler;
std::optional<FEX::Windows::InvalidationTracker> InvalidationTracker;
std::optional<FEX::Windows::CPUFeatures> CPUFeatures;
std::optional<FEX::Windows::OvercommitTracker> OvercommitTracker;
std::optional<FEX::Windows::ImageTracker> ImageTracker;

std::recursive_mutex ThreadCreationMutex;
// Map of TIDs to their FEX thread state, `ThreadCreationMutex` must be locked when accessing
std::unordered_map<DWORD, FEXCore::Core::InternalThreadState*> Threads;

// MetalSharp: every address any thread has set an instruction breakpoint on. Code there is compiled with a check of
// the running thread's debug registers. Addresses stay listed once added; checking an unused one costs little.
alignas(16) std::shared_mutex BreakpointLock;
alignas(16) std::set<uint64_t> BreakpointAddresses;
alignas(16) std::atomic<uint64_t> AnyBreakpoints {0};
struct DebugRegisters {
  uint64_t Dr[FEXCore::Core::CPUState::NUM_DEBUG_ADDRESSES];
  uint64_t Dr6;
  uint64_t Dr7;
};
// Set on threads that haven't started in FEX yet (created suspended), applied in ThreadInit. `ThreadCreationMutex`.
std::unordered_map<DWORD, DebugRegisters> PendingDebugRegisters;
static void ApplyPendingDebugRegisters(FEXCore::Core::InternalThreadState* Thread, DWORD Tid);
// MetalSharp: every thread's debug registers as last set, under a lock of their own. Protection code suspends a thread
// and reads its context, debug registers included; a thread suspended while it holds `ThreadCreationMutex` (in a
// fault on a code page, say) would leave that read waiting for it forever, and the thread is resumed only after the
// read. Reads that can't take `ThreadCreationMutex` at once come from here instead.
std::mutex DebugShadowLock;
std::unordered_map<DWORD, DebugRegisters> DebugShadow;
static bool DebugRegistersClear(const DebugRegisters& Regs) {
  return !Regs.Dr7 && !Regs.Dr[0] && !Regs.Dr[1] && !Regs.Dr[2] && !Regs.Dr[3];
}

std::pair<NTSTATUS, ThreadCPUArea> GetThreadCPUArea(HANDLE Thread) {
  THREAD_BASIC_INFORMATION Info;
  const NTSTATUS Err = NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), nullptr);
  return {Err, ThreadCPUArea(reinterpret_cast<_TEB*>(Info.TebBaseAddress))};
}

ThreadCPUArea GetCPUArea() {
  return ThreadCPUArea(NtCurrentTeb());
}

FrontendThreadData* GetFrontendThreadData(FEXCore::Core::InternalThreadState* Thread) {
  return static_cast<FrontendThreadData*>(Thread->FrontendPtr);
}

bool IsEmulatorStackAddress(const ThreadCPUArea CPUArea, uint64_t Address) {
  return Address <= CPUArea.EmulatorStackBase() && Address >= CPUArea.EmulatorStackLimit();
}

bool IsDispatcherAddress(uint64_t Address) {
  const auto& Config = SignalDelegator->GetConfig();
  return Address >= Config.DispatcherBegin && Address < Config.DispatcherEnd;
}


void FillNtDllLUTs(HMODULE NtDll) {
  ULONG Size;
  const auto* LoadConfig =
    reinterpret_cast<_IMAGE_LOAD_CONFIG_DIRECTORY64*>(RtlImageDirectoryEntryToData(NtDll, true, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, &Size));
  const auto* CHPEMetadata = reinterpret_cast<IMAGE_ARM64EC_METADATA*>(LoadConfig->CHPEMetadataPointer);
  const auto* RedirectionTableBegin = reinterpret_cast<IMAGE_ARM64EC_REDIRECTION_ENTRY*>(NtDllBase + CHPEMetadata->RedirectionMetadata);
  const auto* RedirectionTableEnd = RedirectionTableBegin + CHPEMetadata->RedirectionMetadataCount;

  NtDllRedirectionLUTSize = std::prev(RedirectionTableEnd)->Source + 1;

  SIZE_T AllocSize = NtDllRedirectionLUTSize * sizeof(uint32_t);
  NtAllocateVirtualMemoryNative(NtCurrentProcess(), reinterpret_cast<void**>(&NtDllRedirectionLUT), 0, &AllocSize, MEM_COMMIT | MEM_RESERVE,
                                PAGE_READWRITE);
  for (auto It = RedirectionTableBegin; It != RedirectionTableEnd; It++) {
    NtDllRedirectionLUT[It->Source] = It->Destination;
  }
}

template<typename T>
void WriteModuleRVA(HMODULE Module, LONG RVA, T Data) {
  if (!RVA) {
    return;
  }

  void* Address = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(Module) + RVA);
  void* ProtAddress = Address;
  SIZE_T ProtSize = sizeof(T);
  ULONG Prot;
  NtProtectVirtualMemoryNative(NtCurrentProcess(), &ProtAddress, &ProtSize, PAGE_READWRITE, &Prot);
  *reinterpret_cast<T*>(Address) = Data;
  NtProtectVirtualMemoryNative(NtCurrentProcess(), &ProtAddress, &ProtSize, Prot, nullptr);
}

void PatchCallChecker() {
  // See the comment for CheckCall in Module.S for why this is necessary
  const auto Module = reinterpret_cast<HMODULE>(&__ImageBase);
  ULONG Size;
  const auto* LoadConfig =
    reinterpret_cast<_IMAGE_LOAD_CONFIG_DIRECTORY64*>(RtlImageDirectoryEntryToData(Module, true, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, &Size));
  const auto* CHPEMetadata = reinterpret_cast<IMAGE_ARM64EC_METADATA*>(LoadConfig->CHPEMetadataPointer);
  WriteModuleRVA(Module, CHPEMetadata->__os_arm64x_dispatch_call, &CheckCall);
  WriteModuleRVA(Module, CHPEMetadata->__os_arm64x_dispatch_icall, &CheckCall);
  WriteModuleRVA(Module, CHPEMetadata->__os_arm64x_dispatch_icall_cfg, &CheckCall);
}

// Fills in the syscall numbers necessary to call *Native variants of syscalls from FEX under wine.
void ParseWineSyscallNumbers(HMODULE NtDll) {
  ULONG Size;
  const auto* Exports = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(RtlImageDirectoryEntryToData(NtDll, true, IMAGE_DIRECTORY_ENTRY_EXPORT, &Size));
  const auto* NameTable = reinterpret_cast<uint32_t*>(NtDllBase + Exports->AddressOfNames);
  const auto* FunctionTable = reinterpret_cast<uint32_t*>(NtDllBase + Exports->AddressOfFunctions);
  const auto* OrdinalTable = reinterpret_cast<uint16_t*>(NtDllBase + Exports->AddressOfNameOrdinals);
  struct SyscallEntry {
    const char* Name;
    uint32_t RVA;

    bool operator<(const SyscallEntry& Other) const {
      return RVA < Other.RVA;
    }
  };

  // Cannot use any syscalls at this stage, so rely on a stack-allocated array
  std::array<SyscallEntry, 0x200> SyscallTable;
  auto SyscallTableEnd = SyscallTable.begin();

  // Windows/Wine orders syscalls in memory by their ID, take advantage of that to find the syscall indices for those
  // which we need to manually issue. Note that all functions starting with Nt besides NtGetTickCount are syscalls.
  for (uint32_t Idx = 0; Idx < Exports->NumberOfNames; Idx++) {
    const char* Name = reinterpret_cast<const char*>(NtDllBase + NameTable[Idx]);
    if (Name[0] == 'N' && Name[1] == 't' && strcmp(Name, "NtGetTickCount") != 0) {
      *SyscallTableEnd++ = {Name, FunctionTable[OrdinalTable[Idx]]};
    }
  }

  // Sort such that index 0 is now syscall 0, etc
  std::sort(SyscallTable.begin(), SyscallTableEnd);

  for (auto it = SyscallTable.begin(); it != SyscallTableEnd; it++) {
    uint32_t CurSyscallId = static_cast<uint32_t>(std::distance(SyscallTable.begin(), it));
    if (strcmp(it->Name, "NtContinue") == 0) {
      WineNtContinueSyscallId = CurSyscallId;
    } else if (strcmp(it->Name, "NtAllocateVirtualMemory") == 0) {
      WineNtAllocateVirtualMemorySyscallId = CurSyscallId;
    } else if (strcmp(it->Name, "NtProtectVirtualMemory") == 0) {
      WineNtProtectVirtualMemorySyscallId = CurSyscallId;
    } else if (strcmp(it->Name, "NtRaiseException") == 0) {
      WineNtRaiseExceptionSyscallId = CurSyscallId;
    }
  }
}

uint64_t GetNTSyscallNo(HMODULE NtDll, const char* ExportName) {
  ULONG LoadConfigSize;
  const _IMAGE_LOAD_CONFIG_DIRECTORY64* NtDllLoadConfig = reinterpret_cast<_IMAGE_LOAD_CONFIG_DIRECTORY64*>(
    RtlImageDirectoryEntryToData(NtDll, true, IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG, &LoadConfigSize));

  const IMAGE_ARM64EC_METADATA* NtDllARM64ECMetadata = reinterpret_cast<IMAGE_ARM64EC_METADATA*>(NtDllLoadConfig->CHPEMetadataPointer);

  // This redirection table stores a mapping from x64 entry points for fast forward sequences,
  // to the real ARM64EC implementation of the function.
  const IMAGE_ARM64EC_REDIRECTION_ENTRY* RedirectionTableBegin =
    reinterpret_cast<IMAGE_ARM64EC_REDIRECTION_ENTRY*>(NtDllBase + NtDllARM64ECMetadata->RedirectionMetadata);
  const IMAGE_ARM64EC_REDIRECTION_ENTRY* RedirectionTableEnd = RedirectionTableBegin + NtDllARM64ECMetadata->RedirectionMetadataCount;

  // Walk through the table until we find an entry matching the x64 FFS.
  const uintptr_t x64FFS = reinterpret_cast<uintptr_t>(GetProcAddress(NtDll, ExportName)) - NtDllBase;
  uintptr_t ARM64ECImplementation = 0;
  for (const IMAGE_ARM64EC_REDIRECTION_ENTRY* RedirectionEntry = RedirectionTableBegin; RedirectionEntry != RedirectionTableEnd;
       RedirectionEntry++) {
    if (RedirectionEntry->Source == x64FFS) {
      ARM64ECImplementation = NtDllBase + RedirectionEntry->Destination;
      break;
    }
  }

  // Now walk through the syscall FFS table and find which entry points to the ARM64EC implementation
  // we found in the previous table. The index of this entry in that table will be the syscall number.
  const uintptr_t* SyscallImplementationTable = reinterpret_cast<uintptr_t*>(GetProcAddress(NtDll, "__arm64ec_syscall_ffs"));
  const uint32_t* SyscallImplementationCount = reinterpret_cast<uint32_t*>(GetProcAddress(NtDll, "__arm64ec_syscall_ffs_size"));
  if (!ARM64ECImplementation || !SyscallImplementationTable || !SyscallImplementationCount) {
    return -1;
  }

  for (uint64_t SyscallNo = 0; SyscallNo < *SyscallImplementationCount; SyscallNo++) {
    if (SyscallImplementationTable[SyscallNo] == ARM64ECImplementation) {
      return SyscallNo;
    }
  }
  return -1;
}

// Syscall thunks may have been patched before FEX has loaded, the default call checker installed by ntdll into FEX will
// try to invoke the JIT when calling such patched syscalls but this obviously doesn't work before FEX is initalised.
// This function parses ntdll and sets up a custom call checker to prevent this, as such it must avoid using any syscall
// thunks itself.
bool InitSyscalls() {
  // The ntdll exports called by GetModuleHandle/GetProcAddress aren't known to be patched before JIT init by any current
  // software so are safe to call, but if that changes the loader structures in the PEB could be parsed manually.
  const auto NtDll = GetModuleHandleW(L"ntdll.dll");
  NtDllBase = reinterpret_cast<uintptr_t>(NtDll);

  const auto WineSyscallDispatcherPtr = reinterpret_cast<void**>(GetProcAddress(NtDll, "__wine_syscall_dispatcher"));
  if (WineSyscallDispatcherPtr) {
    WineSyscallDispatcher = *WineSyscallDispatcherPtr;
    ParseWineSyscallNumbers(NtDll);
  } else {
    // NT syscall numbers may change between versions, so we need to find the numbers
    // for the syscalls we need ahead of time.
    WineNtContinueSyscallId = GetNTSyscallNo(NtDll, "NtContinue");
    WineNtAllocateVirtualMemorySyscallId = GetNTSyscallNo(NtDll, "NtAllocateVirtualMemory");
    WineNtProtectVirtualMemorySyscallId = GetNTSyscallNo(NtDll, "NtProtectVirtualMemory");
    WineNtRaiseExceptionSyscallId = GetNTSyscallNo(NtDll, "NtRaiseException");

    // Fail if the syscall number we found is beyond the bounds
    // of our static table. This is almost certainly not going
    // to happen, but failing here will make debugging easier later on.
    const uint64_t SyscallTableSize = SyscallTableEnd - SyscallTable;
    if (std::max({WineNtContinueSyscallId, WineNtAllocateVirtualMemorySyscallId, WineNtProtectVirtualMemorySyscallId,
                  WineNtRaiseExceptionSyscallId}) >= SyscallTableSize) {
      return false;
    }
  }

  FillNtDllLUTs(NtDll);
  PatchCallChecker();
  return true;
}

void HandleImageMap(uint64_t Address, bool MainImage = false) {
  fextl::string ModulePath = FEX::Windows::GetSectionFilePath(Address);
  fextl::string ModuleName = fextl::string {FEX::Windows::BaseName(ModulePath)};
  InvalidationTracker->HandleImageMap(ModuleName, Address);
  ImageTracker->HandleImageMap(ModulePath, Address, MainImage);
}

void HandleImageUnmap(uint64_t Address, uint64_t Size) {
  ImageTracker->HandleImageUnmap(Address, Size);
}

struct FastLeafEntry {
  uint64_t NativeECAddr {};
  uint64_t FFSAddr {};
  uint32_t VerifiedBodySize {};
  FEXCore::HLE::Arm64ECFastLeafKind Kind {FEXCore::HLE::Arm64ECFastLeafKind::None};
  std::atomic<bool> Active {false};
};

constexpr size_t MAX_ARM64EC_FAST_LEAVES = 32;
std::array<FastLeafEntry, MAX_ARM64EC_FAST_LEAVES> FastLeafEntries {};
std::atomic<size_t> FastLeafCount {0};
std::atomic<uint64_t> WineQpcArm64InfoPtr {0};
std::atomic<uint64_t> FastQPCNativeECAddr {0};
std::atomic<uint8_t> RevokedFastLeafMask {0};

bool IsPageExecuteRead(uintptr_t Addr, size_t* AvailRegionBytes = nullptr) {
  MEMORY_BASIC_INFORMATION Info {};
  if (!::VirtualQuery(reinterpret_cast<LPCVOID>(Addr), &Info, sizeof(Info))) {
    return false;
  }
  if (Info.State != MEM_COMMIT || (Info.Protect & 0xFF) != PAGE_EXECUTE_READ) {
    return false;
  }
  if (AvailRegionBytes) {
    const uintptr_t RegionEnd = reinterpret_cast<uintptr_t>(Info.BaseAddress) + Info.RegionSize;
    *AvailRegionBytes = RegionEnd > Addr ? (RegionEnd - Addr) : 0;
  }
  return true;
}

bool IsPcInRegisteredDirectLeaf(uint64_t Pc, uint64_t TargetNativeECAddr) {
  const size_t Count = FastLeafCount.load(std::memory_order_acquire);
  for (size_t i = 0; i < Count; ++i) {
    const auto& Entry = FastLeafEntries[i];
    if ((Entry.Kind == FEXCore::HLE::Arm64ECFastLeafKind::Direct0Arg || Entry.Kind == FEXCore::HLE::Arm64ECFastLeafKind::Direct1Arg) &&
        Entry.NativeECAddr == TargetNativeECAddr && Entry.VerifiedBodySize != 0 && Pc >= Entry.NativeECAddr &&
        Pc < Entry.NativeECAddr + Entry.VerifiedBodySize) {
      return true;
    }
  }
  return false;
}

bool RegisterNtDllFastLeaf(HMODULE NtDll, const char* Name, FEXCore::HLE::Arm64ECFastLeafKind Kind) {
  const bool IsDirectLeaf =
    Kind == FEXCore::HLE::Arm64ECFastLeafKind::Direct0Arg || Kind == FEXCore::HLE::Arm64ECFastLeafKind::Direct1Arg;
  const auto FailRegistration = [&]() {
    if (!IsDirectLeaf) {
      RevokedFastLeafMask.fetch_or(static_cast<uint8_t>(1U << FEXCore::ToUnderlying(Kind)), std::memory_order_release);
    }
    return false;
  };

  if (!NtDllRedirectionLUT || NtDllRedirectionLUTSize == 0) {
    return FailRegistration();
  }

  const uintptr_t FFS = reinterpret_cast<uintptr_t>(GetProcAddress(NtDll, Name));
  if (!FFS || FFS < NtDllBase || (FFS - NtDllBase) >= NtDllRedirectionLUTSize) {
    return FailRegistration();
  }

  const uint32_t DestRVA = NtDllRedirectionLUT[FFS - NtDllBase];
  if (!DestRVA) {
    return FailRegistration();
  }
  const uintptr_t NativeEC = NtDllBase + DestRVA;
  if (NativeEC >= (1ULL << 47) || !RtlIsEcCode(NativeEC)) {
    return FailRegistration();
  }

  size_t NativeAvailBytes = 0;
  if (!IsPageExecuteRead(FFS) || !IsPageExecuteRead(NativeEC, &NativeAvailBytes)) {
    return FailRegistration();
  }

  // Verify unmodified 14-byte ARM64EC .hexpthk fast-forward sequence:
  //   48 8b c4          mov rax, rsp
  //   48 89 58 20       mov [rax + 0x20], rbx
  //   55                push rbp
  //   5d                pop rbp
  //   e9 <rel32>        jmp NativeEC
  static constexpr uint8_t ExpectedFFS[10] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x5D, 0xE9};
  if (std::memcmp(reinterpret_cast<const void*>(FFS), ExpectedFFS, sizeof(ExpectedFFS)) != 0) {
    return FailRegistration();
  }
  int32_t Rel32 {};
  std::memcpy(&Rel32, reinterpret_cast<const void*>(FFS + sizeof(ExpectedFFS)), sizeof(Rel32));
  if (static_cast<uint64_t>(static_cast<int64_t>(FFS + 14) + static_cast<int64_t>(Rel32)) != NativeEC) {
    return FailRegistration();
  }

  uint32_t VerifiedBodySize = 0;
  if (IsDirectLeaf) {
    if ((NativeEC & 3U) != 0) {
      return false;
    }
    const size_t MaxInsns = std::min<size_t>(64, NativeAvailBytes / sizeof(uint32_t));
    const size_t BodyBytes = FEXCore::VerifyArm64ECPureLeaf(reinterpret_cast<const uint32_t*>(NativeEC), MaxInsns);
    if (BodyBytes == 0) {
      LogMan::Msg::DFmt("FEX: Rejecting ARM64EC direct leaf {} (failed pure-leaf instruction verifier)", Name);
      return false;
    }
    VerifiedBodySize = static_cast<uint32_t>(BodyBytes);
  }

  const size_t Idx = FastLeafCount.load(std::memory_order_relaxed);
  if (Idx >= MAX_ARM64EC_FAST_LEAVES) {
    return false;
  }
  FastLeafEntries[Idx].NativeECAddr = NativeEC;
  FastLeafEntries[Idx].FFSAddr = FFS;
  FastLeafEntries[Idx].VerifiedBodySize = VerifiedBodySize;
  FastLeafEntries[Idx].Kind = Kind;
  FastLeafEntries[Idx].Active.store(true, std::memory_order_release);
  FastLeafCount.store(Idx + 1, std::memory_order_release);
  if (Kind == FEXCore::HLE::Arm64ECFastLeafKind::FastQPC) {
    FastQPCNativeECAddr.store(NativeEC, std::memory_order_release);
  }
  return true;
}

void InitArm64ECFastLeaves(HMODULE NtDll) {
  const auto* QpcInfo = reinterpret_cast<const FEXCore::Core::WineQpcArm64Info*>(GetProcAddress(NtDll, "__wine_qpc_arm64_info"));
  if (QpcInfo && QpcInfo->version == FEXCore::Core::WineQpcArm64Info::EXPECTED_VERSION) {
    WineQpcArm64InfoPtr.store(reinterpret_cast<uint64_t>(QpcInfo), std::memory_order_release);
    RegisterNtDllFastLeaf(NtDll, "RtlQueryPerformanceCounter", FEXCore::HLE::Arm64ECFastLeafKind::FastQPC);
  } else {
    RevokedFastLeafMask.fetch_or(static_cast<uint8_t>(1U << FEXCore::ToUnderlying(FEXCore::HLE::Arm64ECFastLeafKind::FastQPC)),
                                 std::memory_order_release);
  }

  // FastEnterCS / FastLeaveCS assume Wine's RTL_CRITICAL_SECTION.LockCount
  // encoding (-1 unlocked -> 0 uncontended locked); native Windows uses bit 0
  // (-1 -> -2). Restrict these synthetic paths to Wine runtimes.
  if (GetProcAddress(NtDll, "wine_get_version") != nullptr) {
    RegisterNtDllFastLeaf(NtDll, "RtlEnterCriticalSection", FEXCore::HLE::Arm64ECFastLeafKind::FastEnterCS);
    RegisterNtDllFastLeaf(NtDll, "RtlLeaveCriticalSection", FEXCore::HLE::Arm64ECFastLeafKind::FastLeaveCS);
  }

  static constexpr const char* Direct0ArgExports[] = {
    "NtGetTickCount",
    "RtlGetLastWin32Error",
    "RtlSetLastWin32Error",
    "RtlGetLastNtStatus",
  };
  for (const char* Name : Direct0ArgExports) {
    RegisterNtDllFastLeaf(NtDll, Name, FEXCore::HLE::Arm64ECFastLeafKind::Direct0Arg);
  }

  static constexpr const char* Direct1ArgExports[] = {
    "RtlQueryPerformanceFrequency",
    "RtlTryEnterCriticalSection",
    "RtlIsCriticalSectionLocked",
    "RtlIsCriticalSectionLockedByThread",
    "RtlTryAcquireSRWLockExclusive",
    "RtlTryAcquireSRWLockShared",
    "RtlInitializeSRWLock",
    "RtlInitializeConditionVariable",
  };
  for (const char* Name : Direct1ArgExports) {
    RegisterNtDllFastLeaf(NtDll, Name, FEXCore::HLE::Arm64ECFastLeafKind::Direct1Arg);
  }

  LogMan::Msg::IFmt("FEX: Registered {} ARM64EC fast-leaf ntdll exports (qpc_info={})", FastLeafCount.load(std::memory_order_relaxed),
                    WineQpcArm64InfoPtr.load(std::memory_order_relaxed) != 0);
}

FEXCore::HLE::Arm64ECFastLeafKind ClassifyArm64ECFastLeaf(uint64_t NativeECAddress) {
  const uint8_t Revoked = RevokedFastLeafMask.load(std::memory_order_acquire);
  const size_t Count = FastLeafCount.load(std::memory_order_acquire);
  for (size_t i = 0; i < Count; ++i) {
    const auto& Entry = FastLeafEntries[i];
    if (Entry.NativeECAddr == NativeECAddress && Entry.Active.load(std::memory_order_acquire)) {
      if (Revoked & static_cast<uint8_t>(1U << FEXCore::ToUnderlying(Entry.Kind))) {
        return FEXCore::HLE::Arm64ECFastLeafKind::None;
      }
      return Entry.Kind;
    }
  }
  return FEXCore::HLE::Arm64ECFastLeafKind::None;
}

void ApplyFastLeafPointersToFrame(FEXCore::Core::CpuStateFrame* Frame) {
  if (!Frame || !SignalDelegator) {
    return;
  }
  const auto& Addrs = SignalDelegator->GetConfig().Arm64ECFastLeaves;
  const uint8_t Revoked = RevokedFastLeafMask.load(std::memory_order_acquire);
  const auto IsRevoked = [&](FEXCore::HLE::Arm64ECFastLeafKind Kind) {
    return (Revoked & static_cast<uint8_t>(1U << FEXCore::ToUnderlying(Kind))) != 0;
  };

  Frame->Pointers.WineQpcArm64Info =
    IsRevoked(FEXCore::HLE::Arm64ECFastLeafKind::FastQPC) ? 0 : WineQpcArm64InfoPtr.load(std::memory_order_acquire);
  if (Addrs.LeafFallbackEC) {
    Frame->Pointers.DirectCallECLeaf0Arg =
      IsRevoked(FEXCore::HLE::Arm64ECFastLeafKind::Direct0Arg) ? Addrs.LeafFallbackEC : Addrs.DirectCallECLeaf0Arg;
    Frame->Pointers.DirectCallECLeaf1Arg =
      IsRevoked(FEXCore::HLE::Arm64ECFastLeafKind::Direct1Arg) ? Addrs.LeafFallbackEC : Addrs.DirectCallECLeaf1Arg;
    Frame->Pointers.FastLeafQPC =
      (IsRevoked(FEXCore::HLE::Arm64ECFastLeafKind::FastQPC) || !Frame->Pointers.WineQpcArm64Info) ? Addrs.LeafFallbackEC : Addrs.FastLeafQPC;
    Frame->Pointers.FastLeafEnterCS =
      IsRevoked(FEXCore::HLE::Arm64ECFastLeafKind::FastEnterCS) ? Addrs.LeafFallbackEC : Addrs.FastLeafEnterCS;
    Frame->Pointers.FastLeafLeaveCS =
      IsRevoked(FEXCore::HLE::Arm64ECFastLeafKind::FastLeaveCS) ? Addrs.LeafFallbackEC : Addrs.FastLeafLeaveCS;
  }
}

void RevokeArm64ECFastLeavesInRangeLocked(uint64_t Address, uint64_t Size) {
  const size_t Count = FastLeafCount.load(std::memory_order_acquire);
  if (Count == 0 || Size == 0) {
    return;
  }

  const uint64_t RangeStart = Address & FEXCore::Utils::FEX_PAGE_MASK;
  const uint64_t RangeEnd = FEXCore::AlignUp(Address + Size, FEXCore::Utils::FEX_PAGE_SIZE);
  bool AnyRevoked = false;

  for (size_t i = 0; i < Count; ++i) {
    auto& Entry = FastLeafEntries[i];
    if (!Entry.Active.load(std::memory_order_acquire)) {
      continue;
    }
    const uint64_t NativePage = Entry.NativeECAddr & FEXCore::Utils::FEX_PAGE_MASK;
    const uint64_t FFSPage = Entry.FFSAddr & FEXCore::Utils::FEX_PAGE_MASK;
    if ((NativePage >= RangeStart && NativePage < RangeEnd) || (FFSPage >= RangeStart && FFSPage < RangeEnd)) {
      Entry.Active.store(false, std::memory_order_release);
      RevokedFastLeafMask.fetch_or(static_cast<uint8_t>(1U << FEXCore::ToUnderlying(Entry.Kind)), std::memory_order_release);
      AnyRevoked = true;
      if (InvalidationTracker) {
        InvalidationTracker->InvalidateAlignedInterval(FFSPage, FEXCore::Utils::FEX_PAGE_SIZE, false);
        InvalidationTracker->InvalidateAlignedInterval(NativePage, FEXCore::Utils::FEX_PAGE_SIZE, false);
      }
    }
  }

  if (AnyRevoked) {
    // `ThreadsLock` is taken last, after the code invalidation above (which takes it itself), as where threads are added.
    std::unique_lock ThreadsMapLock(InvalidationTracker->ThreadsLock);
    for (auto& [TID, Thread] : Threads) {
      ApplyFastLeafPointersToFrame(Thread->CurrentFrame);
    }
  }
}
} // namespace

namespace Exception {
static std::optional<FEX::Windows::TSOHandlerConfig> HandlerConfig;
static uintptr_t KiUserExceptionDispatcher;

struct alignas(16) KiUserExceptionDispatcherStackLayout {
  ARM64_NT_CONTEXT Context;
  uint64_t Pad[4]; // Only present on newer Windows versions, likely for SVE.
  EXCEPTION_RECORD Rec;
  uint64_t Align;
  uint64_t Redzone[2];
};

static bool HandleUnalignedAccess(const ThreadCPUArea CPUArea, ARM64_NT_CONTEXT& Context, bool IsJIT) {
  auto Thread = CPUArea.ThreadState();
  FEXCORE_PROFILE_INSTANT_INCREMENT(Thread, AccumulatedSIGBUSCount, 1);
  const auto Result =
    FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(Thread, HandlerConfig->GetUnalignedHandlerType(), Context.Pc, &Context.X0, IsJIT);
  Context.Pc += Result.value_or(0);
  return Result.has_value();
}

static void LoadStateFromECContext(FEXCore::Core::InternalThreadState* Thread, CONTEXT& Context) {
  auto& State = Thread->CurrentFrame->State;

  if ((Context.ContextFlags & CONTEXT_INTEGER) == CONTEXT_INTEGER) {
    // General register state
    State.gregs[FEXCore::X86State::REG_RAX] = Context.Rax;
    State.gregs[FEXCore::X86State::REG_RCX] = Context.Rcx;
    State.gregs[FEXCore::X86State::REG_RDX] = Context.Rdx;
    State.gregs[FEXCore::X86State::REG_RBX] = Context.Rbx;

    State.gregs[FEXCore::X86State::REG_RSI] = Context.Rsi;
    State.gregs[FEXCore::X86State::REG_RDI] = Context.Rdi;
    State.gregs[FEXCore::X86State::REG_R8] = Context.R8;
    State.gregs[FEXCore::X86State::REG_R9] = Context.R9;
    State.gregs[FEXCore::X86State::REG_R10] = Context.R10;
    State.gregs[FEXCore::X86State::REG_R11] = Context.R11;
    State.gregs[FEXCore::X86State::REG_R12] = Context.R12;
    State.gregs[FEXCore::X86State::REG_R13] = Context.R13;
    State.gregs[FEXCore::X86State::REG_R14] = Context.R14;
    State.gregs[FEXCore::X86State::REG_R15] = Context.R15;
  }

  if ((Context.ContextFlags & CONTEXT_CONTROL) == CONTEXT_CONTROL) {
    State.rip = Context.Rip;
    State.gregs[FEXCore::X86State::REG_RSP] = Context.Rsp;
    State.gregs[FEXCore::X86State::REG_RBP] = Context.Rbp;
    CTX->SetFlagsFromCompactedEFLAGS(Thread, Context.EFlags);
  }

  if ((Context.ContextFlags & CONTEXT_SEGMENTS) == CONTEXT_SEGMENTS) {
    State.es_idx = Context.SegEs & 0xffff;
    State.cs_idx = Context.SegCs & 0xffff;
    State.ss_idx = Context.SegSs & 0xffff;
    State.ds_idx = Context.SegDs & 0xffff;
    State.fs_idx = Context.SegFs & 0xffff;
    State.gs_idx = Context.SegGs & 0xffff;

    // The TEB is the only populated GDT entry by default
    const auto TEB = reinterpret_cast<uint64_t>(NtCurrentTeb());
    auto GDT = State.GetSegmentFromIndex(State, (Context.SegGs & 0xffff));
    State.SetGDTBase(GDT, TEB);
    State.SetGDTLimit(GDT, 0xF'FFFFU);
    State.gs_cached = TEB;
    State.fs_cached = 0;
    State.es_cached = 0;
    State.cs_cached = 0;
    State.ss_cached = 0;
    State.ds_cached = 0;
  }

  if ((Context.ContextFlags & CONTEXT_FLOATING_POINT) == CONTEXT_FLOATING_POINT) {
    // Floating-point register state
    if ((Context.ContextFlags & CONTEXT_XSTATE) == CONTEXT_XSTATE) {
      const auto* Ymm = RtlLocateExtendedFeature(reinterpret_cast<CONTEXT_EX*>(&Context + 1), XSTATE_AVX, nullptr);
      CTX->SetXMMRegistersFromState(Thread, reinterpret_cast<const __uint128_t*>(Context.FltSave.XmmRegisters),
                                    reinterpret_cast<const __uint128_t*>(Ymm));
    } else {
      CTX->SetXMMRegistersFromState(Thread, reinterpret_cast<const __uint128_t*>(Context.FltSave.XmmRegisters), nullptr);
    }
    memcpy(State.mm, Context.FltSave.FloatRegisters, sizeof(State.mm));

    State.FCW = Context.FltSave.ControlWord;
    State.flags[FEXCore::X86State::X87FLAG_IE_LOC] = Context.FltSave.StatusWord & 1;
    State.flags[FEXCore::X86State::X87FLAG_C0_LOC] = (Context.FltSave.StatusWord >> 8) & 1;
    State.flags[FEXCore::X86State::X87FLAG_C1_LOC] = (Context.FltSave.StatusWord >> 9) & 1;
    State.flags[FEXCore::X86State::X87FLAG_C2_LOC] = (Context.FltSave.StatusWord >> 10) & 1;
    State.flags[FEXCore::X86State::X87FLAG_C3_LOC] = (Context.FltSave.StatusWord >> 14) & 1;
    State.flags[FEXCore::X86State::X87FLAG_TOP_LOC] = (Context.FltSave.StatusWord >> 11) & 0b111;
    State.AbridgedFTW = Context.FltSave.TagWord;
  }
}

static void ReconstructThreadState(FEXCore::Core::InternalThreadState* Thread, ARM64_NT_CONTEXT& Context) {
  const auto& Config = SignalDelegator->GetConfig();
  auto& State = Thread->CurrentFrame->State;

  State.rip = CTX->RestoreRIPFromHostPC(Thread, Context.Pc);

  // Spill all SRA GPRs
  for (size_t i = 0; i < Config.SRAGPRCount; i++) {
    State.gregs[i] = Context.X[Config.SRAGPRMapping[i]];
  }

  // Spill all SRA FPRs
  for (size_t i = 0; i < Config.SRAFPRCount; i++) {
    memcpy(State.xmm.sse.data[i], &Context.V[Config.SRAFPRMapping[i]], sizeof(__uint128_t));
  }

  // Spill EFlags
  uint32_t EFlags = CTX->ReconstructCompactedEFLAGS(Thread, true, Context.X, Context.Cpsr);
  CTX->SetFlagsFromCompactedEFLAGS(Thread, EFlags);
}

// Reconstructs an x64 context from the input thread's state, packed into a regular ARM64 context following the ARM64EC register mapping
static ARM64_NT_CONTEXT StoreStateToPackedECContext(FEXCore::Core::InternalThreadState* Thread, uint32_t FPCR, uint32_t FPSR) {
  ARM64_NT_CONTEXT ECContext {};

  ECContext.ContextFlags = CONTEXT_ARM64_FULL;

  auto& State = Thread->CurrentFrame->State;

  ECContext.X8 = State.gregs[FEXCore::X86State::REG_RAX];
  ECContext.X0 = State.gregs[FEXCore::X86State::REG_RCX];
  ECContext.X1 = State.gregs[FEXCore::X86State::REG_RDX];
  ECContext.X27 = State.gregs[FEXCore::X86State::REG_RBX];
  ECContext.Sp = State.gregs[FEXCore::X86State::REG_RSP];
  ECContext.Fp = State.gregs[FEXCore::X86State::REG_RBP];
  ECContext.X25 = State.gregs[FEXCore::X86State::REG_RSI];
  ECContext.X26 = State.gregs[FEXCore::X86State::REG_RDI];
  ECContext.X2 = State.gregs[FEXCore::X86State::REG_R8];
  ECContext.X3 = State.gregs[FEXCore::X86State::REG_R9];
  ECContext.X4 = State.gregs[FEXCore::X86State::REG_R10];
  ECContext.X5 = State.gregs[FEXCore::X86State::REG_R11];
  ECContext.X19 = State.gregs[FEXCore::X86State::REG_R12];
  ECContext.X20 = State.gregs[FEXCore::X86State::REG_R13];
  ECContext.X21 = State.gregs[FEXCore::X86State::REG_R14];
  ECContext.X22 = State.gregs[FEXCore::X86State::REG_R15];

  ECContext.Pc = State.rip;

  CTX->ReconstructXMMRegisters(Thread, reinterpret_cast<__uint128_t*>(&ECContext.V[0]), reinterpret_cast<__uint128_t*>(&ECContext.V[16]));

  ECContext.Lr = State.mm[0][0];
  ECContext.X6 = State.mm[1][0];
  ECContext.X7 = State.mm[2][0];
  ECContext.X9 = State.mm[3][0];
  ECContext.X16 = (State.mm[3][1] & 0xffff) << 48 | (State.mm[2][1] & 0xffff) << 32 | (State.mm[1][1] & 0xffff) << 16 | (State.mm[0][1] & 0xffff);
  ECContext.X10 = State.mm[4][0];
  ECContext.X11 = State.mm[5][0];
  ECContext.X12 = State.mm[6][0];
  ECContext.X15 = State.mm[7][0];
  ECContext.X17 = (State.mm[7][1] & 0xffff) << 48 | (State.mm[6][1] & 0xffff) << 32 | (State.mm[5][1] & 0xffff) << 16 | (State.mm[4][1] & 0xffff);

  // Zero all disallowed registers
  ECContext.X13 = 0;
  ECContext.X14 = 0;
  ECContext.X18 = 0;
  ECContext.X23 = 0;
  ECContext.X24 = 0;
  ECContext.X28 = 0;

  // NZCV+SS will be converted into EFlags by ntdll, the rest are lost during exception handling.
  // See HandleGuestException
  uint32_t EFlags = CTX->ReconstructCompactedEFLAGS(Thread, false, nullptr, 0);
  ECContext.Cpsr = 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_TF_RAW_LOC)) ? (1U << 21) : 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_OF_RAW_LOC)) ? (1U << 28) : 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_CF_RAW_LOC)) ? (1U << 29) : 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_ZF_RAW_LOC)) ? (1U << 30) : 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_SF_RAW_LOC)) ? (1U << 31) : 0;
  // DF, AF and PF have no NZCV equivalent; Wine carries them in the RES0 CPSR bits 16, 17 and 18, with bit 19 saying
  // they are valid. Without PF, a handler that continues the thread (decrypt-on-execute protections do this for every
  // page) brought it back as 0.
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_DF_RAW_LOC)) ? (1U << 16) : 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_AF_RAW_LOC)) ? (1U << 17) : 0;
  ECContext.Cpsr |= (EFlags & (1U << FEXCore::X86State::RFLAG_PF_RAW_LOC)) ? (1U << 18) : 0;
  ECContext.Cpsr |= 1U << 19;

  // Clear FEX's internal AFP bits (NEP/AH) so native ARM64EC handlers and exception
  // dispatchers never observe FEX's modified scalar/NaN semantics.
  ECContext.Fpcr = FEX::Windows::ARM64EC::ClearAFPBits(FPCR);
  Thread->CurrentFrame->AFPActive = 0;
  ECContext.Fpsr = FPSR;

  return ECContext;
}

static void RaiseException(FEXCore::Core::InternalThreadState* Thread, const EXCEPTION_RECORD& Rec, ARM64_NT_CONTEXT& GuestContext) {
  auto& Fault = Thread->CurrentFrame->SynchronousFaultData;

  // X64 Windows always clears TF, DF and AF when handling an exception, restoring after.
  // Current ARM64EC windows can only restore NZCV+SS when returning from an exception and other flags are left untouched from the handler context.
  // TODO: Can extend wine to support this by mapping the remaining EFlags into reserved cpsr members.
  uint32_t EFlags = CTX->ReconstructCompactedEFLAGS(Thread, false, nullptr, 0);
  EFlags &= ~(1 << FEXCore::X86State::RFLAG_TF_RAW_LOC);
  CTX->SetFlagsFromCompactedEFLAGS(Thread, EFlags);

  BOOL FirstChance = TRUE;
  EXCEPTION_RECORD GuestRec = FEX::Windows::HandleGuestException(Fault, Rec, GuestContext.Pc, GuestContext.X8, GuestContext.X0, FirstChance);
  if (GuestRec.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && GuestRec.NumberParameters >= 2 &&
      GuestRec.ExceptionInformation[0] == EXCEPTION_EXECUTE_FAULT && GuestRec.ExceptionInformation[1] == GuestContext.Pc) {
    // MetalSharp: an instruction that starts in executable memory and runs into memory that isn't faults there, as on
    // Windows. Decrypt-on-execute protections unlock the page the fault names; naming RIP's own, already unlocked page
    // makes them retry it forever.
    GuestRec.ExceptionInformation[1] = InvalidationTracker->ExecuteFaultAddress(GuestContext.Pc);
  }
  if (GuestRec.ExceptionCode == EXCEPTION_SINGLE_STEP) {
    GuestContext.Cpsr &= ~(1 << 21); // PSTATE.SS
  } else if (GuestRec.ExceptionCode == EXCEPTION_BREAKPOINT) {
    // INT3 will set RIP to the instruction following it, undo this (any edge cases with multibyte instructions that trigger breakpoints are bugs present in Windows also)
    GuestContext.Pc -= 1;
  }

  NtRaiseExceptionNative(&GuestRec, &GuestContext, FirstChance);
}

static void RethrowGuestException(FEXCore::Core::InternalThreadState* Thread, const EXCEPTION_RECORD& Rec, ARM64_NT_CONTEXT& HostContext) {
  LogMan::Msg::DFmt("Reconstructing context");
  if (!IsDispatcherAddress(HostContext.Pc)) {
    ReconstructThreadState(Thread, HostContext);
  }
  auto GuestContext = StoreStateToPackedECContext(Thread, HostContext.Fpcr, HostContext.Fpsr);
  LogMan::Msg::DFmt("pc: {:X} rip: {:X}", HostContext.Pc, GuestContext.Pc);

  RaiseException(Thread, Rec, GuestContext);
}

[[noreturn]]
static void SynchronousExceptionHandler(FEXCore::Context::Context* CTX, FEXCore::Core::CpuStateFrame* Frame) {
  // Coming in to this function, the guest state is synchronized and the host thread is in a safe location.
  auto Thread = Frame->Thread;
  auto& Fault = Thread->CurrentFrame->SynchronousFaultData;

  uint64_t FPCR, FPSR;
  __asm volatile("mrs %[fpcr], fpcr" : [fpcr] "=r"(FPCR));
  __asm volatile("mrs %[fpsr], fpsr" : [fpsr] "=r"(FPSR));

  auto Context = StoreStateToPackedECContext(Thread, static_cast<uint32_t>(FPCR), static_cast<uint32_t>(FPSR));
  // MetalSharp: the same translation as WOW64. The list that was here had no FAULT_SIGFPE, so every divide error of an
  // x64 program (protections divide by zero on purpose) ended in the assert below instead of the program's handler.
  EXCEPTION_RECORD Record = FEX::Windows::ReconstructExceptionRecordFromSynchronousFault(Fault);

  RaiseException(Thread, Record, Context);
  ERROR_AND_DIE_FMT("This should always noreturn");
}

class ECSyscallHandler : public FEXCore::HLE::SyscallHandler, public FEXCore::Allocator::FEXAllocOperators {
public:
  ECSyscallHandler() = default;

  void HandleSyscall(FEXCore::Core::CpuStateFrame* Frame) override {
    ProcessPendingCrossProcessEmulatorWork();

    // Manually raise an exeption with the current JIT state packed into a native context, ntdll handles this and
    // reenters the JIT (see dlls/ntdll/signal_arm64ec.c in wine).
    uint64_t FPCR, FPSR;
    __asm volatile("mrs %[fpcr], fpcr" : [fpcr] "=r"(FPCR));
    __asm volatile("mrs %[fpsr], fpsr" : [fpsr] "=r"(FPSR));

    auto* Thread = GetCPUArea().ThreadState();
    KiUserExceptionDispatcherStackLayout DispatchArgs {
      .Context = StoreStateToPackedECContext(Thread, static_cast<uint32_t>(FPCR), static_cast<uint32_t>(FPSR)),
      .Rec = {.ExceptionCode = STATUS_EMULATION_SYSCALL}};
    // PC is expected to hold the return address after the thunk, so skip over the INT 2E/SYSCALL instruction.
    DispatchArgs.Context.Pc += 2;
    JumpSetStack(KiUserExceptionDispatcher, reinterpret_cast<uintptr_t>(&DispatchArgs));
  }

  std::optional<FEXCore::ExecutableFileSectionInfo> LookupExecutableFileSection(FEXCore::Core::InternalThreadState*, uint64_t Address) override {
    return ImageTracker->LookupExecutableFileSection(Address);
  }

  void MarkGuestExecutableRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Start, uint64_t Length) override {
    InvalidationTracker->ReprotectRWXIntervals(Start, Length);
  }

  void InvalidateGuestCodeRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Start, uint64_t Length) override {
    InvalidationTracker->InvalidateAlignedInterval(Start, Length, false);
  }

  void MarkOvercommitRange(uint64_t Start, uint64_t Length) override {
    OvercommitTracker->MarkRange(Start, Length);
  }

  void UnmarkOvercommitRange(uint64_t Start, uint64_t Length) override {
    OvercommitTracker->UnmarkRange(Start, Length);
  }

  FEXCore::HLE::ExecutableRangeInfo QueryGuestExecutableRange(FEXCore::Core::InternalThreadState* Thread, uint64_t Address) override {
    return InvalidationTracker->QueryExecutableRange(Address);
  }

  void PreCompile() override {
    ProcessPendingCrossProcessEmulatorWork();
  }

  FEXCore::HLE::Arm64ECFastLeafKind ClassifyArm64ECFastLeaf(uint64_t NativeECAddress) const override {
    return ::ClassifyArm64ECFastLeaf(NativeECAddress);
  }

  bool IsGuestBreakpointAddress(uint64_t Address) override {
    std::shared_lock Lock(BreakpointLock);
    return BreakpointAddresses.contains(Address);
  }

  bool HasGuestBreakpoints() override {
    return AnyBreakpoints.load(std::memory_order_relaxed) != 0;
  }
};
} // namespace Exception

extern "C" void SyncThreadContext(CONTEXT* Context) {
  ProcessPendingCrossProcessEmulatorWork();
  auto* Thread = GetCPUArea().ThreadState();
  Thread->CurrentFrame->AFPActive = 0;
  // All other EFlags bits are lost when converting to/from an ARM64EC context, so merge them in from the current JIT state.
  // This is advisable over dropping their values as thread suspend/resume uses this function, and that can happen at any point in guest code.
  static constexpr uint32_t ECValidEFlagsMask {(1U << FEXCore::X86State::RFLAG_OF_RAW_LOC) | (1U << FEXCore::X86State::RFLAG_CF_RAW_LOC) |
                                               (1U << FEXCore::X86State::RFLAG_ZF_RAW_LOC) | (1U << FEXCore::X86State::RFLAG_SF_RAW_LOC) |
                                               (1U << FEXCore::X86State::RFLAG_TF_RAW_LOC) | (1U << FEXCore::X86State::RFLAG_AF_RAW_LOC)};
  // DF is reported in exception contexts but merged back from the JIT state: Wine's NtContinue path
  // only preserves the architectural CPSR bits, so a context's DF can't be trusted on the way in.

  // MetalSharp: Wine sets the reserved EFLAGS bit 3 when the context's PF and DF are valid too, which they are when it
  // was converted from an x64 context or packed by us (CPSR bits 16-19). Code an exception handler resumed then
  // continues with its own PF, rather than the handler's, as on Windows: decrypt-on-execute protection branched on PF
  // set before the fault (Overwatch, when loading into a match). Paths that keep only architectural CPSR bits don't
  // set it, and those keep the JIT state's as before.
  uint32_t ValidMask = ECValidEFlagsMask;
  if (Context->EFlags & 0x8) {
    ValidMask |= (1U << FEXCore::X86State::RFLAG_PF_RAW_LOC) | (1U << FEXCore::X86State::RFLAG_DF_RAW_LOC);
    Context->EFlags &= ~0x8U;
  }
  uint32_t StateEFlags = CTX->ReconstructCompactedEFLAGS(Thread, false, nullptr, 0);
  Context->EFlags = (Context->EFlags & ValidMask) | (StateEFlags & ~ValidMask);

  // The x87 control, status and tag words are lost the same way: an ARM64EC context has no room for them, so a context
  // converted from one (every exception a guest handler continues from, through NtContinue) carries zeros. Loading those
  // set the guest's FCW to 0 after each handled exception, which protection code that faults on purpose and checks its
  // x87 state then caught (Age of Empires II: Definitive Edition quit before its menu). Keep the JIT state's.
  auto& State = Thread->CurrentFrame->State;
  const auto FCW = State.FCW;
  const auto FTW = State.AbridgedFTW;
  const uint8_t X87Flags[] = {State.flags[FEXCore::X86State::X87FLAG_IE_LOC], State.flags[FEXCore::X86State::X87FLAG_C0_LOC],
                              State.flags[FEXCore::X86State::X87FLAG_C1_LOC], State.flags[FEXCore::X86State::X87FLAG_C2_LOC],
                              State.flags[FEXCore::X86State::X87FLAG_C3_LOC], State.flags[FEXCore::X86State::X87FLAG_TOP_LOC]};
  Exception::LoadStateFromECContext(Thread, *Context);
  State.FCW = FCW;
  State.AbridgedFTW = FTW;
  State.flags[FEXCore::X86State::X87FLAG_IE_LOC] = X87Flags[0];
  State.flags[FEXCore::X86State::X87FLAG_C0_LOC] = X87Flags[1];
  State.flags[FEXCore::X86State::X87FLAG_C1_LOC] = X87Flags[2];
  State.flags[FEXCore::X86State::X87FLAG_C2_LOC] = X87Flags[3];
  State.flags[FEXCore::X86State::X87FLAG_C3_LOC] = X87Flags[4];
  State.flags[FEXCore::X86State::X87FLAG_TOP_LOC] = X87Flags[5];
}

FEX_DEFINE_WINE_APFLG_CPSR_PROBE(ProbeWineAPFLGCPSR, "\"#NtContinueNative\"")

NTSTATUS ProcessInit() {
  if (!InitSyscalls()) {
    return STATUS_NOT_SUPPORTED;
  }

  FEX::Windows::InitCRTProcess();
  FEX::Windows::SetupThreadHandlers();
  const auto ExecutablePath = FEX::Windows::GetExecutableFilePath();
  AppConfigName = FEX::Windows::BaseName(ExecutablePath);
  FEX::Config::LoadConfig(AppConfigName, _environ, FEX::ReadPortabilityInformation());
  FEXCore::Config::ReloadMetaLayer();
  FEX::Windows::Logging::Init();
  FEXCore::Config::Set(FEXCore::Config::CONFIG_APP_FILENAME, ExecutablePath);
  FEXCore::Config::Set(FEXCore::Config::CONFIG_APP_CONFIG_NAME, AppConfigName);

  FEXCore::Config::Set(FEXCore::Config::CONFIG_IS64BIT_MODE, "1");

  FEXCore::Profiler::Init("", "");

  SignalDelegator = fextl::make_unique<FEX::DummyHandlers::DummySignalDelegator>();
  SyscallHandler = fextl::make_unique<Exception::ECSyscallHandler>();

  const auto NtDll = GetModuleHandleW(L"ntdll.dll");
  // MetalSharp Wine's ntdll can hide wine_get_version from programs that refuse to run under Wine
  // (HideWineExports); metalsharp_get_version is the same function and always visible.
  const bool IsWine = GetProcAddress(NtDll, "metalsharp_get_version") || GetProcAddress(NtDll, "wine_get_version");
  OvercommitTracker.emplace(IsWine);

  FEX::Windows::SetupEnvironmentVariableValues(NtDll);

  FEX::Windows::Allocator::SetupHooks(NtDll);
  FEX::Windows::UnixLib::Init(NtDll);
  if (FEX::Windows::UnixLib::Available()) {
    // MetalSharp: MAP_JIT code buffers on macOS, before anything allocates one. METALSHARP_NO_MAPJIT=1 keeps
    // Wine's W+X emulation (for comparison).
    const char* NoMapJit = getenv("METALSHARP_NO_MAPJIT");
    if (!(NoMapJit && *NoMapJit == '1') && FEX::Windows::UnixLib::TryEnableMapJit()) {
      FEXCore::Allocator::JITWriteProtect = FEX::Windows::UnixLib::JITWriteProtect;
    }
    FEXCore::DiskCache::SetFileMapper(FEX::Windows::UnixLib::MapFile);
  }

  bool SupportsAPFLG = false;
  {
    auto HostFeatures = FEX::Windows::CPUFeatures::FetchHostFeatures(IsWine, FEXCore::HostFeatures::HostTypeEnum::Arm64ec,
                                                                     FEX::Windows::UnixLib::GetPID(), ProbeWineAPFLGCPSR);
    SupportsAPFLG = HostFeatures.SupportsAPFLG;
    FEX_CONFIG_OPT(TSOEnabled, TSOENABLED);
    if (TSOEnabled() && FEX::Windows::UnixLib::TryEnableHardwareTSO()) {
      HostFeatures.SupportsHardwareTSO = true;
      LogMan::Msg::IFmt("FEX: Hardware TSO enabled!");
    }
    CTX = FEXCore::Context::Context::CreateNewContext(HostFeatures);
  }

  CTX->SetSignalDelegator(SignalDelegator.get());
  CTX->SetSyscallHandler(SyscallHandler.get());
  CTX->InitCore();
  Exception::HandlerConfig.emplace(*CTX);
  InvalidationTracker.emplace(*CTX, Threads);
  ImageTracker.emplace(*CTX, false);

  auto MainModule = reinterpret_cast<__TEB*>(NtCurrentTeb())->Peb->ImageBaseAddress;
  HandleImageMap(reinterpret_cast<uint64_t>(MainModule), true);

  HandleImageMap(NtDllBase);

  InitArm64ECFastLeaves(NtDll);

  CPUFeatures.emplace(*CTX, SupportsAPFLG);

  X64ReturnInstr = ::VirtualAlloc(nullptr, FEXCore::Utils::FEX_PAGE_SIZE, MEM_COMMIT | MEM_TOP_DOWN, PAGE_EXECUTE_READWRITE);
  InvalidationTracker->HandleMemoryProtectionNotification(reinterpret_cast<uint64_t>(X64ReturnInstr), FEXCore::Utils::FEX_PAGE_SIZE,
                                                          PAGE_EXECUTE_READ);
  *reinterpret_cast<uint8_t*>(X64ReturnInstr) = 0xc3;

  const uintptr_t KiUserExceptionDispatcherFFS = reinterpret_cast<uintptr_t>(GetProcAddress(NtDll, "KiUserExceptionDispatcher"));
  Exception::KiUserExceptionDispatcher = NtDllRedirectionLUT[KiUserExceptionDispatcherFFS - NtDllBase] + NtDllBase;

  FEX_CONFIG_OPT(ProfileStats, PROFILESTATS);
  FEX_CONFIG_OPT(StartupSleep, STARTUPSLEEP);
  FEX_CONFIG_OPT(StartupSleepProcName, STARTUPSLEEPPROCNAME);

  if (IsWine && ProfileStats()) {
    StatAllocHandler = fextl::make_unique<FEX::Windows::StatAlloc>(FEXCore::SHMStats::AppType::WIN_ARM64EC);
  }

  if (StartupSleep() && (StartupSleepProcName().empty() || AppConfigName == StartupSleepProcName())) {
    LogMan::Msg::IFmt("[{}][{}] Sleeping for {} seconds", GetCurrentProcessId(), AppConfigName, StartupSleep());
    std::this_thread::sleep_for(std::chrono::seconds(StartupSleep()));
  }

  return STATUS_SUCCESS;
}

void ProcessTerm(HANDLE Handle, BOOL After, NTSTATUS Status) {
  if (!After && CTX) {
    CTX->FinishDiskCacheWrites();
    std::scoped_lock Lock(CTX->GetCodeInvalidationMutex());
    CTX->FlushAndCloseCodeMap();
  }
}

class ScopedCallbackDisable {
private:
  bool Prev;

public:
  ScopedCallbackDisable() {
    const auto CPUArea = GetCPUArea();
    Prev = CPUArea.Area->InSyscallCallback;
    CPUArea.Area->InSyscallCallback = true;
  }

  ~ScopedCallbackDisable() {
    GetCPUArea().Area->InSyscallCallback = Prev;
  }
};

// Returns true if exception dispatch should be halted and the execution context restored to NativeContext
bool ResetToConsistentStateImpl(const ThreadCPUArea CPUArea, EXCEPTION_RECORD* Exception, CONTEXT* GuestContext, ARM64_NT_CONTEXT* NativeContext) {
  auto Thread = CPUArea.ThreadState();
  FEXCORE_PROFILE_ACCUMULATION(Thread, AccumulatedSignalTime);
  LogMan::Msg::DFmt("Exception: Code: {:X} Address: {:X}", Exception->ExceptionCode, reinterpret_cast<uintptr_t>(Exception->ExceptionAddress));

  if (NativeContext->Pc == reinterpret_cast<uint64_t>(&ExitFunctionSuspendPoint)) {
    // A suspend interrupt can occur in ExitFunctionEC before InSimulation is unset and set SuspendDoorbell. If this
    // occurs then it is still our duty to cooperatively suspend with an appropriate context. To support this, after
    // unsetting InSimulation a brk #0xCAFE instruction will be raised that we can handle here.
    NativeContext->Pc = reinterpret_cast<uintptr_t>(&ExitFunctionSuspendResumePoint); // Jump to the suspend resume point.
    *CPUArea.Area->SuspendDoorbell = 0;
    return true;
  }

  // MetalSharp: a page of code another thread locked or freed while this one was translating it. The translator takes it
  // as not executable, and the program gets the execute fault it would have had. Passed on, the program's handler ran on
  // top of the translation in progress, on its stack and with its locks held, for a read fault at a RIP in this DLL.
  // Before the lock-taking checks below: this thread already holds the code invalidation lock.
  if ((Exception->ExceptionCode == EXCEPTION_ACCESS_VIOLATION || Exception->ExceptionCode == EXCEPTION_IN_PAGE_ERROR) &&
      FEXCore::GuestCodeRead::HandleFault(&NativeContext->Pc)) {
    return true;
  }

  if (Exception->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
    const auto FaultAddress = static_cast<uint64_t>(Exception->ExceptionInformation[1]);

    if (FEX::Windows::CallRetStack::HandleAccessViolation(Thread, FaultAddress, NativeContext->X17)) {
      return true;
    }

    if (FEX::Windows::JITGuardPage::HandleJITGuardPage(Thread, reinterpret_cast<void*>(FaultAddress), NativeContext->X,
                                                       reinterpret_cast<__uint128_t*>(NativeContext->V), &NativeContext->Pc)) {
      return true;
    }

    if (FEXCore::TryReplayArm64ECFastLeafFault(SignalDelegator->GetConfig().Arm64ECFastLeaves, NativeContext->Pc, NativeContext->Lr,
                                               NativeContext->X0, NativeContext->X9, NativeContext->X17, NativeContext->X13, NativeContext->X14,
                                               Thread->CurrentFrame->State.callret_sp, CPUArea.Area->InSimulation != 0,
                                               IsPcInRegisteredDirectLeaf)) {
      return true;
    }

    if (const uint64_t QpcNativeAddr = FastQPCNativeECAddr.load(std::memory_order_acquire);
        QpcNativeAddr != 0 && CPUArea.Area->InSimulation != 0 && CTX->IsAddressInCodeBuffer(Thread, NativeContext->Pc) &&
        FEXCore::TryReplayArm64ECInlineQPCFault(SignalDelegator->GetConfig().Arm64ECFastLeaves, NativeContext->Pc, NativeContext->X9,
                                                CTX->RestoreRIPFromHostPC(Thread, NativeContext->Pc), QpcNativeAddr, true, true)) {
      return true;
    }

    // MetalSharp: no ThreadCreationMutex for self-modifying code. The tracker has locks of its own and the thread list
    // isn't touched here; holding the mutex while invalidation waited for a compile in progress stalled every thread
    // that needed it (a thread starting, say), and taking it for every access violation inverted the lock order with
    // code invalidation.
    if (InvalidationTracker && InvalidationTracker->HandleRWXAccessViolation(Thread, NativeContext->Pc, FaultAddress)) {
      FEXCORE_PROFILE_INSTANT_INCREMENT(Thread, AccumulatedSMCCount, 1);
      if (CTX->IsAddressInCodeBuffer(Thread, NativeContext->Pc) && !CTX->IsCurrentBlockSingleInst(CPUArea.ThreadState(), NativeContext->Pc) &&
          CTX->IsAddressInCurrentBlock(Thread, NativeContext->Pc, FaultAddress & FEXCore::Utils::FEX_PAGE_MASK, FEXCore::Utils::FEX_PAGE_SIZE)) {
        // If we are not patching ourself (single inst block case) and potentially patching the current block, this is inline SMC. Reconstruct the current context (before the SMC write) then single step the write to reduce it to regular SMC.
        Exception::ReconstructThreadState(Thread, *NativeContext);
        FEX::Windows::ARM64EC::ClearLazyAFPStateOnJITExit(NativeContext->Fpcr, Thread->CurrentFrame->AFPActive);
        LogMan::Msg::DFmt("Handled inline self-modifying code: pc: {:X} rip: {:X} fault: {:X}", NativeContext->Pc,
                          Thread->CurrentFrame->State.rip, FaultAddress);
        NativeContext->Pc = CPUArea.DispatcherLoopTopEnterECFillSRA();
        NativeContext->Sp = CPUArea.EmulatorStackBase();
        NativeContext->X11 = 1;                                        // Set ENTRY_FILL_SRA_SINGLE_INST_REG to force a single step
        NativeContext->X17 = reinterpret_cast<uint64_t>(CPUArea.Area); // Set EC_ENTRY_CPUAREA_REG
      } else {
        LogMan::Msg::DFmt("Handled self-modifying code: pc: {:X} fault: {:X}", NativeContext->Pc, FaultAddress);
      }

      return true;
    }
  }

  bool IsJIT = CTX->IsAddressInCodeBuffer(Thread, NativeContext->Pc);
  if (Exception->ExceptionCode == EXCEPTION_DATATYPE_MISALIGNMENT && Exception::HandleUnalignedAccess(CPUArea, *NativeContext, IsJIT)) {
    LogMan::Msg::DFmt("Handled unaligned atomic: new pc: {:X}", NativeContext->Pc);
    return true;
  }

  if (!FEX::Windows::ARM64EC::ShouldClearLazyAFPOnExceptionExit(IsJIT, IsDispatcherAddress(NativeContext->Pc))) {
    LogMan::Msg::DFmt("Passing through exception");
    return false;
  }

  // The JIT (in CompileBlock) emits code to check the suspend doorbell at the start of every block, and run the following instruction if it is set:
  static constexpr uint32_t SuspendTrapMagic {0xD4395FC0}; // brk #0xCAFE
  if (Exception->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION && *reinterpret_cast<uint32_t*>(NativeContext->Pc) == SuspendTrapMagic) {
    Exception::ReconstructThreadState(Thread, *NativeContext);
    *NativeContext = Exception::StoreStateToPackedECContext(Thread, NativeContext->Fpcr, NativeContext->Fpsr);
    LogMan::Msg::DFmt("Suspending: RIP: {:X} SP: {:X}", NativeContext->Pc, NativeContext->Sp);
    CPUArea.Area->InSimulation = 0;
    *CPUArea.Area->SuspendDoorbell = 0;
    return true;
  }

  if (IsEmulatorStackAddress(CPUArea, reinterpret_cast<uint64_t>(__builtin_frame_address(0)))) {
    Exception::RethrowGuestException(Thread, *Exception, *NativeContext);
    LogMan::Msg::DFmt("Rethrowing onto guest stack: {:X}", NativeContext->Sp);
    return true;
  } else {
    // Exiting JIT/dispatcher simulation on unexpected exception: clear FEX's AFP bits and tracking flag.
    FEX::Windows::ARM64EC::ClearLazyAFPStateOnJITExit(NativeContext->Fpcr, Thread->CurrentFrame->AFPActive);
    LogMan::Msg::EFmt("Unexpected exception in JIT code on guest stack");
    return false;
  }
}

NTSTATUS ResetToConsistentState(EXCEPTION_RECORD* Exception, CONTEXT* GuestContext, ARM64_NT_CONTEXT* NativeContext) {
  if (FEX::Windows::CPUFeatures::HandleAPFLGProbeException(
        Exception, NativeContext, [](ARM64_NT_CONTEXT* Context, BOOLEAN Alert) { return NtContinueNative(Context, Alert); })) {
    return STATUS_SUCCESS;
  }

  bool Cont {};
  if (Exception->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
    const auto FaultAddress = static_cast<uint64_t>(Exception->ExceptionInformation[1]);

    if (OvercommitTracker) {
      {
        ScopedCallbackDisable guard;
        Cont = OvercommitTracker->HandleAccessViolation(FaultAddress);
      }
      if (Cont) {
        NtContinueNative(NativeContext, false);
      }
    }
  }

  const auto CPUArea = GetCPUArea();
  if (!CPUArea.ThreadState()) {
    return STATUS_SUCCESS;
  }

  if (GuestContext) {
    // MetalSharp: handlers see the thread's debug registers (Dr6 says which breakpoint hit), and continuing with the
    // context applies the ones they set.
    const auto& State = CPUArea.ThreadState()->CurrentFrame->State;
    GuestContext->Dr0 = State.Dr[0];
    GuestContext->Dr1 = State.Dr[1];
    GuestContext->Dr2 = State.Dr[2];
    GuestContext->Dr3 = State.Dr[3];
    GuestContext->Dr6 = State.Dr6;
    GuestContext->Dr7 = State.Dr7;
    GuestContext->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
  }

  {
    ScopedCallbackDisable guard;
    Cont = ResetToConsistentStateImpl(CPUArea, Exception, GuestContext, NativeContext);
  }

  if (Cont) {
    NtContinueNative(NativeContext, false);
  }

  CPUArea.Area->InSimulation = false;
  CPUArea.Area->InSyscallCallback = false;
  return STATUS_SUCCESS;
}

void NotifyMemoryAlloc(void* Address, SIZE_T Size, ULONG Type, ULONG Prot, BOOL After, NTSTATUS Status) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  // MetalSharp: no ThreadCreationMutex here. The tracker has locks of its own, and this notification doesn't touch the
  // thread list the mutex guards. Holding it across the system call (as FEX did) or around the tracker update
  // deadlocked: FEX's own protection changes while compiling (holding the code invalidation lock) notify here too,
  // while a thread holding ThreadCreationMutex waited in code invalidation for that compile.
  if (!After) {
    return;
  }
  // MEM_RESET(_UNDO) ignores the passed permissions.
  // MEM_RESERVE doesn't actually allow anything to use the memory.
  const bool WasSuccess = Status == STATUS_SUCCESS;
  const bool IsNotReset = (Type & (MEM_RESET | MEM_RESET_UNDO)) == 0;
  // (Type & MEM_COMMIT) = Need to track
  // (Type & (MEM_COMMIT | MEM_RESERVE)) = Need to track
  // (TYPE & MEM_RESERVE) = No need to track
  const bool IsNotReserveWithoutCommit = (Type & (MEM_COMMIT | MEM_RESERVE)) != MEM_RESERVE;
  if (WasSuccess && IsNotReset && IsNotReserveWithoutCommit) {
    InvalidationTracker->HandleMemoryProtectionNotification(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), Prot);
  }
}

void NotifyMemoryFree(void* Address, SIZE_T Size, ULONG FreeType, BOOL After, NTSTATUS Status) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  // MetalSharp: no ThreadCreationMutex here. The tracker has locks of its own, and this notification doesn't touch the
  // thread list the mutex guards. Holding it across the system call (as FEX did) or around the tracker update
  // deadlocked: FEX's own protection changes while compiling (holding the code invalidation lock) notify here too,
  // while a thread holding ThreadCreationMutex waited in code invalidation for that compile.
  // Without it frees and allocations of other threads run in between, so the range is dropped before the call.
  if (!After) {
    InvalidationTracker->BeginFree(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size));
  } else {
    InvalidationTracker->EndFree(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), Status == STATUS_SUCCESS);
  }
}

void NotifyMemoryProtect(void* Address, SIZE_T Size, ULONG NewProt, BOOL After, NTSTATUS Status) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  // MetalSharp: no ThreadCreationMutex here. The tracker has locks of its own, and this notification doesn't touch the
  // thread list the mutex guards. Holding it across the system call (as FEX did) or around the tracker update
  // deadlocked: FEX's own protection changes while compiling (holding the code invalidation lock) notify here too,
  // while a thread holding ThreadCreationMutex waited in code invalidation for that compile.
  if (!After) {
    return;
  }
  if (!Status) {
    const ULONG BaseProt = NewProt & 0xFF;
    if (BaseProt == PAGE_READWRITE || BaseProt == PAGE_WRITECOPY || BaseProt == PAGE_EXECUTE_READWRITE ||
        BaseProt == PAGE_EXECUTE_WRITECOPY) {
      RevokeArm64ECFastLeavesInRangeLocked(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size));
    }
    InvalidationTracker->HandleMemoryProtectionNotification(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), NewProt);
  }
}

namespace {
// Wine's ARM64EC DLLs export many functions as a bare x64 `jmp [rip+disp32]` (FF 25), which some x64 programs do not
// accept at the start of an export. Rewrite each as 48 FF 25, the REX.W form of the same jump.
void RewriteExportThunks(uint64_t Address) {
  if (reinterpret_cast<IMAGE_DOS_HEADER*>(Address)->e_magic != IMAGE_DOS_SIGNATURE) {
    return;
  }
  auto* Nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(Address + reinterpret_cast<IMAGE_DOS_HEADER*>(Address)->e_lfanew);
  if (Nt->Signature != IMAGE_NT_SIGNATURE || Nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
    return;
  }
  bool HasThunks = false;
  const auto* Section = IMAGE_FIRST_SECTION(Nt);
  for (int i = 0; i < Nt->FileHeader.NumberOfSections; i++, Section++) {
    if (!memcmp(Section->Name, ".hexpthk", 8)) {
      HasThunks = true;
    }
  }
  const auto& Dir = Nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT];
  if (!HasThunks || !Dir.VirtualAddress || !Dir.Size) {
    return;
  }
  const auto* Exports = reinterpret_cast<IMAGE_EXPORT_DIRECTORY*>(Address + Dir.VirtualAddress);
  const auto* Functions = reinterpret_cast<const uint32_t*>(Address + Exports->AddressOfFunctions);
  for (uint32_t i = 0; i < Exports->NumberOfFunctions; i++) {
    const uint32_t Rva = Functions[i];
    if (!Rva || (Rva >= Dir.VirtualAddress && Rva < Dir.VirtualAddress + Dir.Size) || Rva >= Nt->OptionalHeader.SizeOfImage) {
      continue;
    }
    auto* Code = reinterpret_cast<uint8_t*>(Address + Rva);
    if (Code[0] != 0xff || Code[1] != 0x25) {
      continue;
    }
    // Only rewrite when the byte after the 6-byte jump is padding, so nothing that follows is overwritten.
    if (Code[6] != 0x00 && Code[6] != 0xcc && Code[6] != 0x90) {
      continue;
    }
    // The longer form must also stay inside an executable section: FEX only runs code within a section's
    // VirtualSize, and the last thunk of a section can end exactly there (kernelbase .text does).
    bool InSection = false;
    Section = IMAGE_FIRST_SECTION(Nt);
    for (int j = 0; j < Nt->FileHeader.NumberOfSections; j++, Section++) {
      if ((Section->Characteristics & IMAGE_SCN_MEM_EXECUTE) && Rva >= Section->VirtualAddress &&
          Rva + 7 <= Section->VirtualAddress + Section->Misc.VirtualSize) {
        InSection = true;
      }
    }
    if (!InSection) {
      continue;
    }
    int32_t Disp;
    memcpy(&Disp, Code + 2, sizeof(Disp));
    Disp -= 1;
    uint8_t New[7] = {0x48, 0xff, 0x25};
    memcpy(New + 3, &Disp, sizeof(Disp));
    void* ProtAddress = Code;
    SIZE_T ProtSize = sizeof(New);
    ULONG Prot;
    if (NtProtectVirtualMemoryNative(NtCurrentProcess(), &ProtAddress, &ProtSize, PAGE_EXECUTE_READWRITE, &Prot)) {
      continue;
    }
    memcpy(Code, New, sizeof(New));
    NtProtectVirtualMemoryNative(NtCurrentProcess(), &ProtAddress, &ProtSize, Prot, &Prot);
  }
}

void RewriteLoadedExportThunks() {
  auto* Ldr = reinterpret_cast<__TEB*>(NtCurrentTeb())->Peb->LdrData;
  auto* Head = &Ldr->InMemoryOrderModuleList;
  for (auto* Entry = Head->Flink; Entry != Head; Entry = Entry->Flink) {
    const auto Base = reinterpret_cast<uint64_t>(CONTAINING_RECORD(Entry, LDR_DATA_TABLE_ENTRY, InMemoryOrderLinks)->DllBase);
    RewriteExportThunks(Base);
  }
}
} // namespace

NTSTATUS NotifyMapViewOfSection(void* Unk1, void* Address, void* Unk2, SIZE_T Size, ULONG AllocType, ULONG Prot) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return STATUS_SUCCESS;
  }

  {
    std::scoped_lock Lock(ThreadCreationMutex);
    if (Unk1) {
      // MetalSharp: Wine passes the section handle and view offset for data sections, so views of one section can
      // be told apart from other memory and kept coherent with the code translated from them.
      InvalidationTracker->HandleDataSectionMap(Unk1, reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size),
                                                reinterpret_cast<uint64_t>(Unk2));
    } else {
      HandleImageMap(reinterpret_cast<uint64_t>(Address));
      // Images only: a file mapped as data has no export at its RVA.
      static bool LoadedImagesDone = false;
      if (!std::exchange(LoadedImagesDone, true)) {
        RewriteLoadedExportThunks();
      }
      RewriteExportThunks(reinterpret_cast<uint64_t>(Address));
    }
  }


  return STATUS_SUCCESS;
}

void NotifyUnmapViewOfSection(void* Address, BOOL After, NTSTATUS Status) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  // MetalSharp: as for the memory notifications, the mutex is released before the system call, not after it.
  if (!After) {
    std::scoped_lock Lock(ThreadCreationMutex);
    auto [Start, Size] = InvalidationTracker->InvalidateContainingSection(reinterpret_cast<uint64_t>(Address), true);
    if (Size) {
      HandleImageUnmap(Start, Size);
    }
    InvalidationTracker->HandleDataSectionUnmap(reinterpret_cast<uint64_t>(Address));
  } else {
    InvalidationTracker->EndSectionUnmap();
  }
}

void FlushInstructionCacheHeavy(const void* Address, SIZE_T Size) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  std::scoped_lock Lock(ThreadCreationMutex);
  RevokeArm64ECFastLeavesInRangeLocked(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size));
  InvalidationTracker->InvalidateAlignedInterval(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), false);
}

void BTCpu64FlushInstructionCache(const void* Address, SIZE_T Size) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  std::scoped_lock Lock(ThreadCreationMutex);
  RevokeArm64ECFastLeavesInRangeLocked(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size));
  InvalidationTracker->InvalidateAlignedInterval(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), false);
}

void BTCpu64NotifyMemoryDirty(void* Address, SIZE_T Size) {
  if (!InvalidationTracker || !GetCPUArea().ThreadState()) {
    return;
  }

  std::scoped_lock Lock(ThreadCreationMutex);
  RevokeArm64ECFastLeavesInRangeLocked(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size));
  InvalidationTracker->InvalidateAlignedInterval(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), false);
}

void BTCpu64NotifyReadFile(HANDLE Handle, void* Address, SIZE_T Size, BOOL After, NTSTATUS Status) {
  auto* ThreadState = GetCPUArea().ThreadState();
  if (!InvalidationTracker || !ThreadState) {
    return;
  }

  // On file read this can cause JIT code invalidations. FEX previously used to hold locks on `CodeInvalidationMutex` and `ThreadCreationMutex` during
  // this. This was a problem that file reads are blocking and may necessarily never return. A simple unit-test that holds a blocking read, then tries
  // to create threads or JIT code would immediately hang.
  //
  // - PhysX msiexec installer (From Dishonored AppID 205100) did exactly this and hung forever.
  //
  // The alternative approach is to let the read progress as normal and only notify invalidation when the read actually returns. This introduces an
  // unavoidable race which by my logic is fine.
  //
  // 1) If a thread is already jitting code from the address range then in a "real" x86 environment it may see old, new, or a combination of both.
  //   - NtReadFile isn't guaranteed to return new data atomically, in order, or anything of the sort.
  // 2) The calling thread only ever sees the before code, and the after code because `NtReadFile` never leaves "kernel" space before invalidation.
  //
  // The only "gotcha" is that FEX could have write-protected the memory region when a JIT executed the code, and once the `NtReadFile` tries
  // returning data, it faults. This requires coordination between Wine and FEX in order to handle this edge case.
  //
  // Additionally, async reads are still completely untracked with invalidation, which never worked before anyway.

  if (AppConfigName == "P5R.exe") {
    // Use the locking mechanism for (Persona 5 Royal AppID 1687950) which does exactly the problem described above.
    auto& InLockedRWXRead = GetFrontendThreadData(ThreadState)->InLockedRWXRead;
    if (!After) {
      ThreadCreationMutex.lock();
      CTX->GetCodeInvalidationMutex().lock();
      if (InvalidationTracker->BeginUntrackedWriteLocked(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size))) {
        InLockedRWXRead = true;
      } else {
        CTX->GetCodeInvalidationMutex().unlock();
        ThreadCreationMutex.unlock();
      }
    } else {
      if (InLockedRWXRead) {
        InLockedRWXRead = false;
        CTX->GetCodeInvalidationMutex().unlock();
        ThreadCreationMutex.unlock();
      }
    }

    return;
  }

  if (!After) {
    // MetalSharp: open the write-protected code pages of the buffer before the read, without holding the locks
    // through it, or the kernel's write faults and the read fails (ERROR_NOACCESS). Code translated from the range
    // during the read protects it again; that read then fails as before. No ThreadCreationMutex: as for the memory
    // notifications, it guards nothing here and taking it before the code invalidation lock deadlocked.
    std::scoped_lock CodeLock(CTX->GetCodeInvalidationMutex());
    InvalidationTracker->BeginUntrackedWriteLocked(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size));
  } else if (Status == STATUS_SUCCESS) {
    InvalidationTracker->InvalidateAlignedInterval(reinterpret_cast<uint64_t>(Address), static_cast<uint64_t>(Size), false);
  }
}

NTSTATUS ThreadInit() {
  if (CPUFeatures) {
    CPUFeatures->EnableAPFLGForCurrentThread();
  }
  if (CTX && CTX->IsHardwareTSOSupported() && !FEX::Windows::UnixLib::TryEnableHardwareTSO()) {
    ERROR_AND_DIE_FMT("FEX: Failed to enable hardware TSO on guest thread");
  }

  std::scoped_lock Lock(ThreadCreationMutex);
  FEX::Windows::InitCRTThread();
  const auto CPUArea = GetCPUArea();

  static constexpr size_t EmulatorStackSize = 0x40000;
  const uint64_t EmulatorStack =
    reinterpret_cast<uint64_t>(::VirtualAlloc(nullptr, EmulatorStackSize, MEM_COMMIT | MEM_RESERVE | MEM_TOP_DOWN, PAGE_READWRITE));
  CPUArea.EmulatorStackLimit() = EmulatorStack;
  CPUArea.EmulatorStackBase() = EmulatorStack + EmulatorStackSize;

  auto* Thread = CTX->CreateThread();

  // Default segment setup.
  auto Frame = Thread->CurrentFrame;
  auto NewSegments = new FEXCore::Core::CPUState::gdt_segment[32];

  // Setup initial code-segment GDT
  auto& GDT = NewSegments[FEXCore::Core::CPUState::DEFAULT_USER_CS];
  FEXCore::Core::CPUState::SetGDTBase(&GDT, 0);
  FEXCore::Core::CPUState::SetGDTLimit(&GDT, 0xF'FFFFU);
  GDT.L = 1; // L = Long Mode = 64-bit
  GDT.D = 0; // D = Default Operand SIze = Reserved

  Frame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT] = &NewSegments[0];
  // TODO: LDTs are currently unsupported, mirror them to GDT.
  Frame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_LDT] = &NewSegments[0];

  Frame->State.cs_idx = FEXCore::Core::CPUState::DEFAULT_USER_CS << 3;
  Frame->State.cs_cached = FEXCore::Core::CPUState::CalculateGDTBase(GDT);

  FEX::Windows::CallRetStack::InitializeThread(Thread);
  Thread->CurrentFrame->Pointers.ExitFunctionEC = reinterpret_cast<uintptr_t>(&ExitFunctionEC);
  Thread->CurrentFrame->Pointers.SynchronousExceptionHandler = reinterpret_cast<uintptr_t>(&Exception::SynchronousExceptionHandler);
  CPUArea.StateFrame() = Thread->CurrentFrame;

  uint64_t EnterEC = Thread->CurrentFrame->Pointers.DispatcherLoopTopEnterEC;
  CPUArea.DispatcherLoopTopEnterEC() = EnterEC;

  uint64_t EnterECFillSRA = Thread->CurrentFrame->Pointers.DispatcherLoopTopEnterECFillSRA;
  CPUArea.DispatcherLoopTopEnterECFillSRA() = EnterECFillSRA;

  CPUArea.ContextAmd64() = {.ContextFlags = CONTEXT_CONTROL | CONTEXT_SEGMENTS | CONTEXT_INTEGER | CONTEXT_FLOATING_POINT,
                            .AMD64_SegCs = (FEXCore::Core::CPUState::DEFAULT_USER_CS << 3) | 3,
                            .AMD64_SegDs = 0x2b,
                            .AMD64_SegEs = 0x2b,
                            .AMD64_SegFs = 0x53,
                            .AMD64_SegGs = 0x2b,
                            .AMD64_SegSs = 0x2b,
                            .AMD64_EFlags = 0x202,
                            .AMD64_MxCsr = 0x1f80,
                            .AMD64_MxCsr_copy = 0x1f80,
                            .AMD64_ControlWord = 0x27f};
  Exception::LoadStateFromECContext(Thread, CPUArea.ContextAmd64().AMD64_Context);

  Thread->FrontendPtr = new FrontendThreadData();

  {
    auto ThreadTID = GetCurrentThreadId();
    {
      std::unique_lock ThreadsMapLock(InvalidationTracker->ThreadsLock);
      Threads.emplace(ThreadTID, Thread);
      ApplyFastLeafPointersToFrame(Thread->CurrentFrame);
    }
    if (!PendingDebugRegisters.contains(ThreadTID)) {
      // A new thread has no debug registers set, whatever an earlier thread with this TID had.
      std::scoped_lock ShadowLock(DebugShadowLock);
      DebugShadow.erase(ThreadTID);
    }
    ApplyPendingDebugRegisters(Thread, ThreadTID);
    if (StatAllocHandler) {
      Thread->ThreadStats = StatAllocHandler->AllocateSlot(ThreadTID);
    }
  }

  CPUArea.ThreadState() = Thread;
  CPUArea.Area->SuspendDoorbell = reinterpret_cast<ULONG*>(&Thread->InterruptFaultPage.InternalData.SuspendDoorbell);
  return STATUS_SUCCESS;
}

NTSTATUS ThreadTerm(HANDLE Thread, LONG ExitCode) {
  if (!FEX::Windows::ValidateHandleAccess(Thread, THREAD_TERMINATE)) {
    return STATUS_ACCESS_DENIED;
  }

  auto ThreadDup = FEX::Windows::DupHandle(Thread, THREAD_QUERY_INFORMATION | THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT);

  THREAD_BASIC_INFORMATION Info;
  if (auto Err = NtQueryInformationThread(*ThreadDup, ThreadBasicInformation, &Info, sizeof(Info), nullptr); Err) {
    return Err;
  }

  // Only threads of this process have JIT state here; the TEB of another process's thread is in
  // that process's address space (TerminateThread on a remote thread used to crash here).
  if (reinterpret_cast<uint64_t>(Info.ClientId.UniqueProcess) != GetCurrentProcessId()) {
    return STATUS_SUCCESS;
  }

  const auto ThreadTID = reinterpret_cast<uint64_t>(Info.ClientId.UniqueThread);
  bool Self = ThreadTID == GetCurrentThreadId();
  if (!Self) {
    CONTEXT TmpContext;
    // If we are suspending a thread that isn't ourselves, try to suspend it first so we know internal JIT locks aren't being held.
    NtSuspendThread(*ThreadDup, NULL);
    // This will wait for the thread to be suspended
    TmpContext.ContextFlags = CONTEXT_CONTROL;
    NtGetContextThread(*ThreadDup, &TmpContext);
  }

  const auto [Err, CPUArea] = GetThreadCPUArea(*ThreadDup);
  if (Err) {
    return Err;
  }

  {
    std::scoped_lock Lock(ThreadCreationMutex);
    auto it = Threads.find(ThreadTID);
    if (it == Threads.end()) {
      // Thread already terminated
      return STATUS_SUCCESS;
    }

    {
      std::unique_lock ThreadsMapLock(InvalidationTracker->ThreadsLock);
      Threads.erase(it);
    }
    {
      std::scoped_lock ShadowLock(DebugShadowLock);
      DebugShadow.erase(ThreadTID);
    }
    if (StatAllocHandler) {
      StatAllocHandler->DeallocateSlot(CPUArea.ThreadState()->ThreadStats);
    }
  }
  auto ThreadState = CPUArea.ThreadState();

  delete GetFrontendThreadData(ThreadState);

  // GDT and LDT are mirrored, only free one.
  delete[] ThreadState->CurrentFrame->State.segment_arrays[FEXCore::Core::CPUState::SEGMENT_ARRAY_INDEX_GDT];

  FEX::Windows::CallRetStack::DestroyThread(ThreadState);
  CTX->DestroyThread(ThreadState);
  ::VirtualFree(reinterpret_cast<void*>(CPUArea.EmulatorStackLimit()), 0, MEM_RELEASE);
  if (ThreadTID == GetCurrentThreadId()) {
    FEX::Windows::DeinitCRTThread();
  }

  return STATUS_SUCCESS;
}

BOOLEAN BTCpu64IsProcessorFeaturePresent(UINT Feature) {
  return CPUFeatures->IsFeaturePresent(Feature) ? TRUE : FALSE;
}

void UpdateProcessorInformation(SYSTEM_CPU_INFORMATION* Info) {
  CPUFeatures->UpdateInformation(Info);
}

// MetalSharp: x86 debug registers. Wine's ARM64EC context conversion has nowhere to keep them, so its NtContinue,
// NtSetContextThread and NtGetContextThread pass the x64 context's debug registers here, and FEX keeps them in the
// thread's state.

// The TID of a thread of this process, or 0. Takes no lock.
static DWORD DebugRegisterTid(HANDLE Thread) {
  if (Thread == NtCurrentThread()) {
    return GetCurrentThreadId();
  }
  THREAD_BASIC_INFORMATION Info;
  if (NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), nullptr) ||
      reinterpret_cast<uintptr_t>(Info.ClientId.UniqueProcess) != GetCurrentProcessId()) {
    return 0;
  }
  return static_cast<DWORD>(reinterpret_cast<uintptr_t>(Info.ClientId.UniqueThread));
}

// The thread's FEX state, or null with its TID in `Tid` when it is in this process but not running in FEX yet.
static FEXCore::Core::InternalThreadState* DebugRegisterThread(HANDLE Thread, DWORD& Tid) {
  Tid = 0;
  if (Thread == NtCurrentThread()) {
    return GetCPUArea().ThreadState();
  }
  THREAD_BASIC_INFORMATION Info;
  if (NtQueryInformationThread(Thread, ThreadBasicInformation, &Info, sizeof(Info), nullptr) ||
      reinterpret_cast<uintptr_t>(Info.ClientId.UniqueProcess) != GetCurrentProcessId()) {
    return nullptr;
  }
  if (reinterpret_cast<uintptr_t>(Info.ClientId.UniqueThread) == GetCurrentThreadId()) {
    return GetCPUArea().ThreadState();
  }
  Tid = static_cast<DWORD>(reinterpret_cast<uintptr_t>(Info.ClientId.UniqueThread));
  const auto It = Threads.find(Tid);
  return It == Threads.end() ? nullptr : It->second;
}

// NOTE: `ThreadCreationMutex` must be locked.
static void ApplyDebugRegisters(FEXCore::Core::CPUState& State, const DebugRegisters& Regs, uint64_t Rip, uint64_t EFlags) {
  uint64_t New[FEXCore::Core::CPUState::NUM_DEBUG_ADDRESSES] {};
  bool Resume = false;
  bool Added = false;
  for (size_t i = 0; i < FEXCore::Core::CPUState::NUM_DEBUG_ADDRESSES; ++i) {
    State.Dr[i] = Regs.Dr[i];
    const uint64_t Address = FEXCore::Core::CPUState::IsInstructionBreakpointEnabled(i, Regs.Dr7) ? Regs.Dr[i] : 0;
    State.BreakpointAddress[i] = Address;
    if (!Address) {
      continue;
    }
    // RF (EFLAGS bit 16): resume at a breakpoint without hitting it again.
    Resume |= (EFlags & 0x10000) && Rip == Address;
    std::unique_lock BPLock(BreakpointLock);
    if (BreakpointAddresses.insert(Address).second) {
      New[i] = Address;
      Added = true;
    }
  }
  State.Dr6 = Regs.Dr6;
  State.Dr7 = Regs.Dr7;
  State.BreakpointResumeRIP = Resume ? Rip : 0;

  if (Added) {
    AnyBreakpoints.store(1, std::memory_order_relaxed);
    // Code translated before the breakpoint was set has no check.
    for (auto Address : New) {
      if (Address) {
        InvalidationTracker->InvalidateAlignedInterval(Address, 1, false);
      }
    }
  }
}

extern "C" void MetalSharpSetDebugRegisters(HANDLE Thread, const CONTEXT* Context) {
  if (!Context || (Context->ContextFlags & CONTEXT_DEBUG_REGISTERS) != CONTEXT_DEBUG_REGISTERS || !InvalidationTracker) {
    return;
  }
  const DebugRegisters Regs {{Context->Dr0, Context->Dr1, Context->Dr2, Context->Dr3}, Context->Dr6, Context->Dr7};
  const DWORD ShadowTid = DebugRegisterTid(Thread);
  if (ShadowTid) {
    std::scoped_lock ShadowLock(DebugShadowLock);
    auto It = DebugShadow.find(ShadowTid);
    const bool WasClear = It == DebugShadow.end() || DebugRegistersClear(It->second);
    DebugShadow[ShadowTid] = Regs;
    // Clearing registers that are clear changes nothing in FEX: no breakpoint to remove, nothing to wait for.
    if (WasClear && DebugRegistersClear(Regs)) {
      return;
    }
  }
  std::scoped_lock Lock(ThreadCreationMutex);
  DWORD Tid;
  auto* ThreadState = DebugRegisterThread(Thread, Tid);
  if (ThreadState) {
    ApplyDebugRegisters(ThreadState->CurrentFrame->State, Regs, Context->Rip, Context->EFlags);
  } else if (Tid) {
    PendingDebugRegisters[Tid] = Regs;
  }
}

extern "C" void MetalSharpGetDebugRegisters(HANDLE Thread, CONTEXT* Context) {
  if (!Context || (Context->ContextFlags & CONTEXT_DEBUG_REGISTERS) != CONTEXT_DEBUG_REGISTERS) {
    return;
  }
  std::unique_lock Lock(ThreadCreationMutex, std::try_to_lock);
  if (!Lock.owns_lock()) {
    // Held by another thread, perhaps one the caller has suspended: answer from the shadow rather than wait.
    DebugRegisters Regs {};
    if (const DWORD ShadowTid = DebugRegisterTid(Thread)) {
      std::scoped_lock ShadowLock(DebugShadowLock);
      if (auto It = DebugShadow.find(ShadowTid); It != DebugShadow.end()) {
        Regs = It->second;
      }
    }
    Context->Dr0 = Regs.Dr[0];
    Context->Dr1 = Regs.Dr[1];
    Context->Dr2 = Regs.Dr[2];
    Context->Dr3 = Regs.Dr[3];
    Context->Dr6 = Regs.Dr6;
    Context->Dr7 = Regs.Dr7;
    return;
  }
  DWORD Tid;
  auto* ThreadState = DebugRegisterThread(Thread, Tid);
  if (!ThreadState) {
    const auto It = PendingDebugRegisters.find(Tid);
    if (Tid && It != PendingDebugRegisters.end()) {
      Context->Dr0 = It->second.Dr[0];
      Context->Dr1 = It->second.Dr[1];
      Context->Dr2 = It->second.Dr[2];
      Context->Dr3 = It->second.Dr[3];
      Context->Dr6 = It->second.Dr6;
      Context->Dr7 = It->second.Dr7;
    }
    return;
  }
  const auto& State = ThreadState->CurrentFrame->State;
  Context->Dr0 = State.Dr[0];
  Context->Dr1 = State.Dr[1];
  Context->Dr2 = State.Dr[2];
  Context->Dr3 = State.Dr[3];
  Context->Dr6 = State.Dr6;
  Context->Dr7 = State.Dr7;
}

namespace {
static void ApplyPendingDebugRegisters(FEXCore::Core::InternalThreadState* Thread, DWORD Tid) {
  const auto It = PendingDebugRegisters.find(Tid);
  if (It == PendingDebugRegisters.end()) {
    return;
  }
  ApplyDebugRegisters(Thread->CurrentFrame->State, It->second, 0, 0);
  PendingDebugRegisters.erase(It);
}
} // namespace
