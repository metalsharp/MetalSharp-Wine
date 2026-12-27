// SPDX-License-Identifier: MIT
#include "Interface/Core/LookupCache.h"
#include "Interface/Core/SharedCodeBufferManager.h"

#include <atomic>

#include <FEXCore/Config/Config.h>
#include <FEXCore/fextl/memory.h>
#include <FEXCore/Utils/AllocatorHooks.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/MathUtils.h>

#include <algorithm>

#ifndef _WIN32
#include <FEXCore/Utils/PrctlUtils.h>
#endif

namespace FEXCore::CPU {
// MaxCodeBufferSize, 1 GiB by default. Code in a buffer of more than 128 MiB can be out of direct branch range of
// other code there: block links then go through the link record's host code pointer (see Arm64JITCore's
// ExitFunctionLink), and the dispatcher and other shared routines are always reached through pointers. With multiblock,
// Overwatch's hot code alone took more than 128 MiB, so it was all discarded and compiled again hundreds of times
// during startup (minutes before its window, against 28 seconds with 1 GiB).
static size_t MaxCodeSize() {
  static const size_t Size = [] {
    FEX_CONFIG_OPT(MaxCodeBufferSize, MAXCODEBUFFERSIZE);
    return std::max<size_t>(MaxCodeBufferSize(), 128) * 1024 * 1024;
  }();
  return Size;
}

CodeBuffer::BlockStartBitmap::~BlockStartBitmap() {
  Destroy();
}

void CodeBuffer::BlockStartBitmap::Init(uintptr_t BaseAddr, size_t UsableSizeBytes) {
  Destroy();
  Base = BaseAddr;
  UsableSize = UsableSizeBytes;
  const size_t NumSlots = (UsableSize + Granularity - 1) >> GranularityShift;
  WordCount = (NumSlots + 63) >> 6;
  if (WordCount == 0) {
    return;
  }
  AllocSize = FEXCore::AlignUp(WordCount * sizeof(uint64_t), FEXCore::Utils::FEX_PAGE_SIZE);
  Words = static_cast<uint64_t*>(FEXCore::Allocator::VirtualAlloc(AllocSize, false));
  LOGMAN_THROW_A_FMT(!!Words, "Couldn't allocate BlockStartBitmap");
}

void CodeBuffer::BlockStartBitmap::Destroy() {
  if (Words) {
    FEXCore::Allocator::VirtualFree(Words, AllocSize);
    Words = nullptr;
    AllocSize = 0;
    WordCount = 0;
    Base = 0;
    UsableSize = 0;
  }
}

void CodeBuffer::BlockStartBitmap::Reset(size_t UsedBytes) {
  if (!Words || UsedBytes == 0) {
    return;
  }
  const size_t ClampedUsed = std::min(UsedBytes, UsableSize);
  const size_t MaxSlots = (ClampedUsed + Granularity - 1) >> GranularityShift;
  const size_t MaxWords = std::min(WordCount, (MaxSlots + 63) >> 6);
  for (size_t i = 0; i < MaxWords; ++i) {
    std::atomic_ref<uint64_t>(Words[i]).store(0, std::memory_order_relaxed);
  }
}

static constexpr size_t PMD_SIZE_4K = 1024ULL * 1024 * 2;
static constexpr size_t PMD_SIZE_16K = 1024ULL * 1024 * 32;
#ifndef _WIN32
static constexpr size_t INITIAL_CODE_SIZE_4K = 1024ULL * 1024 * 16;
#endif
static constexpr size_t INITIAL_CODE_SIZE_16K = 1024ULL * 1024 * 32;

static size_t GetCodeBufferPMDSize() {
#ifdef _WIN32
  // Windows/Wine GetSystemInfo() always reports 4 KB pages even on 16 KB ARM64 Linux hosts.
  // Aligning to 32 MB satisfies both 16 KB ARM64 HPAGE_PMD_SIZE (32 MB) and 4 KB PMD (2 MB).
  return PMD_SIZE_16K;
#else
  return FEXCore::Allocator::GetHostPageSize() >= 16384 ? PMD_SIZE_16K : PMD_SIZE_4K;
#endif
}

static size_t GetInitialCodeBufferSize() {
#ifdef _WIN32
  return INITIAL_CODE_SIZE_16K;
#else
  return FEXCore::Allocator::GetHostPageSize() >= 16384 ? INITIAL_CODE_SIZE_16K : INITIAL_CODE_SIZE_4K;
#endif
}

static size_t GetCodeBufferGuardSize() {
#ifdef _WIN32
  // 64 KB matches Windows allocation granularity and is a multiple of 4 KB, 16 KB, and 64 KB host pages,
  // ensuring the trailing PROT_NONE guard never splits the preceding PMD-aligned RWX VMA.
  return 64ULL * 1024;
#else
  return std::max<size_t>(FEXCore::Allocator::GetHostPageSize(), FEXCore::Utils::FEX_PAGE_SIZE);
#endif
}


CodeBuffer::CodeBuffer(size_t Size, bool ShouldBeNamed) {
  const size_t GuardSize = GetCodeBufferGuardSize();
  const size_t PMDSize = GetCodeBufferPMDSize();

  UsableBytes = FEXCore::AlignUp(Size, GuardSize);
  AllocatedSize = UsableBytes + GuardSize;

  const size_t Alignment = UsableBytes >= PMDSize ? PMDSize : (UsableBytes >= PMD_SIZE_4K ? PMD_SIZE_4K : FEXCore::Utils::FEX_PAGE_SIZE);
  Ptr = static_cast<uint8_t*>(FEXCore::Allocator::VirtualAllocAligned(AllocatedSize, Alignment, true));
  LOGMAN_THROW_A_FMT(!!Ptr, "Couldn't allocate code buffer");

  // Protect the trailing guard region after the PMD-aligned RWX body to trigger SIGSEGV on overflow
  // without shrinking or splitting the executable huge-page VMA.
  void* GuardAddr = Ptr + UsableBytes;
  if (!FEXCore::Allocator::VirtualProtect(GuardAddr, GuardSize, FEXCore::Allocator::ProtectOptions::None)) {
    LogMan::Msg::EFmt("Failed to mprotect guard page of code buffer.");
  }

  if (ShouldBeNamed) {
    FEXCore::Allocator::VirtualName("FEXMemJIT", Ptr, UsableBytes);
  }

  // Huge-pages reduce the amount of iTLB misses dramatically when it works.
  FEXCore::Allocator::VirtualTHPControl(Ptr, UsableBytes, FEXCore::Allocator::THPControl::Enable);

  LookupCache = fextl::make_unique<GuestToHostMap>();

  CodeBufferEnd = Ptr + UsableSize();
  CodeBufferOffset = Ptr;
  BlockStarts.Init(reinterpret_cast<uintptr_t>(Ptr), UsableSize());
}

CodeBuffer::~CodeBuffer() {
  FEXCore::Allocator::VirtualFree(Ptr, AllocatedSize);
}

SharedCodeBufferManager::SharedCodeBufferManager() {
  FEX_CONFIG_OPT(GlobalJITNaming, GLOBALJITNAMING);
  FEX_CONFIG_OPT(LibraryJITNaming, LIBRARYJITNAMING);
  FEX_CONFIG_OPT(BlockJITNaming, BLOCKJITNAMING);

  // Only name the JIT buffers if perf JIT naming is disabled.
  // `perf top` prefers VMA names over the JIT symbols file for some reason.
  // Breaks memory tracking when naming is enabled, but it's a debug feature so it isn't expected to be enabled by default.
  NameJITBuffers = !(GlobalJITNaming || LibraryJITNaming || BlockJITNaming);
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::AllocateNewLocked(size_t Size, std::unique_lock<std::mutex>& lk) {
#ifndef _WIN32
  // MDWE (Memory-Deny-Write-Execute) is a new Linux 6.3 feature.
  // It's equivalent to systemd's `MemoryDenyWriteExecute` but implemented entirely in the kernel.
  //
  // MDWE prevents applications from creating RWX memory mappings.
  // This prevents FEX from doing anything JIT related, as FEX uses RWX for JIT memory mappings.
  //
  // A potential workaround to make FEX work with MDWE is to call mprotect every time we need to write or modify code.
  // Alternatively, FEX could use a memory mirror where one half is mapped as RW and the other is RX.
  //
  // Once MDWE is enabled with the prctl, the feature is sealed and it can /NOT/ be turned off.
  //
  // Status of MDWE is queried through prctl using `PR_GET_MDWE`:
  // -1: The kernel doesn't support MDWE
  // 0: MDWE is supported but disabled
  // >0: MDWE is enabled, hence prohibiting RWX mappings
  int MDWE = ::prctl(PR_GET_MDWE, 0, 0, 0, 0);
  if (MDWE != -1 && MDWE != 0) {
    LogMan::Msg::EFmt("MDWE was set to 0x{:x} which means FEX can't allocate executable memory", MDWE);
  }
#endif

  auto Buffer = fextl::make_shared<CodeBuffer>(Size, NameJITBuffers);
  static std::atomic<uint64_t> NextGeneration {1};
  Buffer->Generation = NextGeneration.fetch_add(1, std::memory_order_relaxed);

  // Replacing an existing generation: ask for the older generations to be retired at the next safe point.
  const bool Replacing = !!Latest;

  Latest = Buffer;

  if (Replacing) {
    RetirePending.store(true, std::memory_order_release);
  }

  lk.unlock();
  OnCodeBufferAllocated(Buffer);

  return Buffer;
}


fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::GetLatest() {
  std::unique_lock lk {LatestMutex};
  if (!Latest) {
    return AllocateNewLocked(GetInitialCodeBufferSize(), lk);
  }
  return Latest;
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::StartLargerCodeBuffer(const fextl::shared_ptr<CodeBuffer>& ExpectedCurrent) {
  std::unique_lock lk {LatestMutex};
  if (!Latest) {
    return AllocateNewLocked(GetInitialCodeBufferSize(), lk);
  }
  if (Latest != ExpectedCurrent) {
    return Latest;
  }

  auto NewCodeBufferSize = Latest->UsableSize();
  NewCodeBufferSize = std::min<size_t>(NewCodeBufferSize * 2, MaxCodeSize());
  return AllocateNewLocked(NewCodeBufferSize, lk);
}

fextl::shared_ptr<CodeBuffer> SharedCodeBufferManager::StartMaximalCodeBuffer() {
  std::unique_lock lk {LatestMutex};
  return AllocateNewLocked(MaxCodeSize(), lk);
}

} // namespace FEXCore::CPU
