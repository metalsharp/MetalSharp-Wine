// SPDX-License-Identifier: MIT
#pragma once

#include <bitset>
#include <FEXCore/Utils/IntervalList.h>
#include <FEXCore/HLE/SyscallHandler.h>
#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>
#include <string_view>

namespace FEXCore::Core {
struct InternalThreadState;
}

namespace FEXCore::Context {
class Context;
}

namespace FEX::Windows {
/**
 * @brief Handles SMC and regular code invalidation
 */
class InvalidationTracker {
public:
  InvalidationTracker(FEXCore::Context::Context& CTX, const std::unordered_map<DWORD, FEXCore::Core::InternalThreadState*>& Threads);
  void HandleMemoryProtectionNotification(uint64_t Address, uint64_t Size, ULONG Prot);

  // MetalSharp: guards the thread map passed in. Code invalidation walks it without `ThreadCreationMutex`, so the
  // frontends take this one, exclusively, around adding and removing threads. Taken last: nothing is locked under it.
  std::shared_mutex ThreadsLock;
  void HandleProcessExecuteFlagsChange(ULONG Flags);
  void HandleImageMap(std::string_view Name, uint64_t Address);
  struct InvalidateContainingSectionResult {
    uint64_t SectionStart;
    uint64_t SectionSize;
  };
  // With Free set, the section is being unmapped: call EndSectionUnmap once the unmap has returned.
  InvalidateContainingSectionResult InvalidateContainingSection(uint64_t Address, bool Free);
  void EndSectionUnmap();
  void InvalidateAlignedInterval(uint64_t Address, uint64_t Size, bool Free);
  // Called around NtFreeVirtualMemory where frees aren't serialised with the rest of the process (ARM64EC). The range
  // stops being tracked before the system call: once that returns, another thread may have the same addresses
  // allocated, executable and tracked already. EndFree tracks the range again if the free failed.
  void BeginFree(uint64_t Address, uint64_t Size);
  void EndFree(uint64_t Address, uint64_t Size, bool Success);
  void ReprotectRWXIntervals(uint64_t Address, uint64_t Size);
  bool HandleRWXAccessViolation(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC, uint64_t FaultAddress);

  // Unprotects any RWX intervals in the input interval and invalidates code
  // NOTE: CodeInvalidationMutex must be locked when calling this, and if true is returned, kept locked until the write ends.
  bool BeginUntrackedWriteLocked(uint64_t Address, uint64_t Size);

  FEXCore::HLE::ExecutableRangeInfo QueryExecutableRange(uint64_t Address);
  // The address an execute fault at Rip reports: the first byte past the executable memory the instruction starts
  // in, or Rip itself when that isn't executable.
  uint64_t ExecuteFaultAddress(uint64_t Rip);

  // Views of one data section share their pages, so a write through one view changes code translated from another
  // without a fault or protection change FEX sees. FEX records the views and checks the bytes of code it runs from a
  // view whose section has another view mapped before each instruction, so rewritten code is translated again.
  void HandleDataSectionMap(HANDLE Section, uint64_t Address, uint64_t Size, uint64_t Offset);
  void HandleDataSectionUnmap(uint64_t Address);

private:
  // QueryExecutableRange with IntervalsLock held.
  FEXCore::HLE::ExecutableRangeInfo QueryExecutableRangeLocked(uint64_t Address);

  // Inserts Interval with the protection Prot if that makes it executable, returns false otherwise.
  // NOTE: Must be called with IntervalsLock held.
  bool InsertIfExecutableLocked(FEXCore::IntervalList<uint64_t>::Interval ProtInterval, ULONG Prot);

  void DetectMonoBackpatcherBlock(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC);
  void DisableSMCDetection();
  void InvalidateIntervalInternal(uint64_t Address, uint64_t Size);
  // NOTE: This assumed CodeInvalidationMutex is locked by the caller
  void InvalidateIntervalInternalLocked(uint64_t Address, uint64_t Size);

  // NOTE: If ForWriteLocked is true then this assumes CodeInvalidationMutex is locked by the caller,
  // and any code in the range will be invalidated before protection as RWX, otherwise protects as RX if false.
  bool ProtectRWXIntervalsInternal(uint64_t Address, uint64_t Size, bool ForWriteLocked);

  // Returns the correct protection for trapping (removing write) or untrapping (restoring write) an RWX interval.
  // For DEP-promoted regions (originally non-exec), uses PAGE_READONLY/PAGE_READWRITE instead of PAGE_EXECUTE_READ/PAGE_EXECUTE_READWRITE.
  // NOTE: Must be called with IntervalsLock held.
  ULONG GetTrapProt(uint64_t Address) const;
  ULONG GetUntrapProt(uint64_t Address) const;

  // Narrows Range around Address so that it either lies within an inline SMC check interval or doesn't overlap one.
  // NOTE: Must be called with IntervalsLock held.
  FEXCore::HLE::ExecutableRangeInfo ClipToInlineSMCIntervals(uint64_t Address, FEXCore::HLE::ExecutableRangeInfo Range) const;

  // Removes per-page RWX fault counters overlapping [Begin, End). Must be called with IntervalsLock held exclusively.
  void ClearRWXPageFaultCountsLocked(uint64_t Begin, uint64_t End);

  // Write faults on a page with code. A JIT fills a page once, writing each place a single time, and its code is slower
  // with inline checks, so only the faults on a place that was written before count towards them.
  struct RWXPageFaults {
    std::bitset<FEXCore::Utils::FEX_PAGE_SIZE / 16> Written;
    uint32_t Repeats {};
  };

  static constexpr uint32_t kInlineSMCPromotionThreshold = 32;

  FEXCore::IntervalList<uint64_t> XIntervals;
  FEXCore::IntervalList<uint64_t> RWXIntervals;
  // Writable code ranges that are never trapped, code from them is validated inline instead.
  FEXCore::IntervalList<uint64_t> InlineSMCIntervals;
  std::unordered_map<uint64_t, RWXPageFaults> RWXPageFaultCounts; // Protected by IntervalsLock
  std::shared_mutex IntervalsLock;
  FEXCore::Context::Context& CTX;
  const std::unordered_map<DWORD, FEXCore::Core::InternalThreadState*>& Threads;
  bool SMCDetectionDisabled {false};                    // Protected by IntervalsLock
  bool DEPDisabled {false};                             // Protected by IntervalsLock
  FEXCore::IntervalList<uint64_t> DEPPromotedIntervals; // Protected by IntervalsLock
  // The sections in-flight NtUnmapViewOfSection calls remove, by the thread unmapping each: ARM64EC doesn't serialise
  // unmaps, so two threads may each be between InvalidateContainingSection and EndSectionUnmap. Protected by IntervalsLock
  std::unordered_map<DWORD, FEXCore::IntervalList<uint64_t>::Interval> UnmappingSections;

  // What BeginFree stopped tracking, by the thread freeing it. Protected by IntervalsLock
  struct FreeingRange {
    using Intervals = std::vector<FEXCore::IntervalList<uint64_t>::Interval>;
    Intervals X, RWX, InlineSMC, DEPPromoted;
  };
  std::unordered_map<DWORD, FreeingRange> FreeingRanges;

  struct SectionView {
    uint64_t Base;
    uint64_t Size;
    HANDLE Section;
    uint64_t Group;
  };
  std::vector<SectionView> SectionViews; // Protected by IntervalsLock
  uint64_t NextSectionGroup {1};         // Protected by IntervalsLock

  // Pages whose write permission FEX itself removed (and has not restored), recorded only when the page really was
  // writable before the trap. Any guest protection change, untrap or free removes the record.
  FEXCore::IntervalList<uint64_t> TrappedIntervals; // Protected by TrappedLock
  std::mutex TrappedLock;
  void RecordTrapped(uint64_t Address, uint64_t Size);
  void ForgetTrapped(uint64_t Address, uint64_t Size);

  // Volatile code region detection. NOTE: called with CodeInvalidationMutex held.
  void DetectVolatileRegion(uint64_t FaultAddress);
  uint64_t VolatileFaultPage[1024] {};
  uint32_t VolatileFaultCount[1024] {};
  // When the first of the counted faults on a page happened (cycle counter).
  uint64_t VolatileFaultStart[1024] {};

  bool MonoBackpatcherDetectionPending {false};
  uint64_t MonoBase {0};
  uint64_t MonoEnd {0};
};
} // namespace FEX::Windows
