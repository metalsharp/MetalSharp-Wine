// SPDX-License-Identifier: MIT

#include <FEXCore/Utils/GuestCodeRead.h>
#include <FEXCore/Utils/LogManager.h>
#include <FEXCore/Utils/MathUtils.h>
#include <FEXCore/Utils/TypeDefines.h>
#include <FEXCore/Utils/SignalScopeGuards.h>
#include <FEXCore/Core/Context.h>
#include <FEXCore/Config/Config.h>
#include <FEXCore/Debug/InternalThreadState.h>
#include "InvalidationTracker.h"
#include <FEXCore/Utils/SpinWaitLock.h>
#include <windef.h>
#include <winternl.h>

extern "C" NTSTATUS WINAPI NtCompareObjects(HANDLE, HANDLE);

namespace FEX::Windows {
InvalidationTracker::InvalidationTracker(FEXCore::Context::Context& CTX, const std::unordered_map<DWORD, FEXCore::Core::InternalThreadState*>& Threads)
  : CTX {CTX}
  , Threads {Threads} {
  FEX_CONFIG_OPT(SMCChecks, SMCCHECKS);
  // Full checking validates every block's code before it runs, so it needs no
  // page traps; leaving the pages writable also lets system calls write to them.
  SMCDetectionDisabled = (SMCChecks != FEXCore::Config::CONFIG_SMC_MTRACK);

  MEMORY_BASIC_INFORMATION Info;
  uint64_t Address = 0;

  while (VirtualQuery(reinterpret_cast<LPCVOID>(Address), &Info, sizeof(Info))) {
    uint64_t BaseAddress = reinterpret_cast<uint64_t>(Info.BaseAddress);
    if (Info.State == MEM_COMMIT) {
      HandleMemoryProtectionNotification(BaseAddress, Info.RegionSize, Info.Protect);
    }

    Address = BaseAddress + Info.RegionSize;
  }
}

static bool ProtHasExec(ULONG Prot) {
  return (Prot & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

static bool ProtIsReadable(ULONG Prot) {
  return (Prot & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                  PAGE_EXECUTE_WRITECOPY)) != 0;
}

static bool ProtIsWritable(ULONG Prot) {
  return (Prot & (PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
}

// Themida keeps data that its protected code writes, and passes to system calls, on the same writable pages as that
// code. System calls fail rather than fault when they write to a trapped page, so code on these pages is validated
// inline instead.
static bool IsInlineSMCCheckSection(const IMAGE_SECTION_HEADER& Section) {
  const std::string_view Name(reinterpret_cast<const char*>(Section.Name),
                              strnlen(reinterpret_cast<const char*>(Section.Name), IMAGE_SIZEOF_SHORT_NAME));
  return Name == ".themida";
}

bool InvalidationTracker::InsertIfExecutableLocked(FEXCore::IntervalList<uint64_t>::Interval ProtInterval, ULONG Prot) {
  const bool HasExec = ProtHasExec(Prot);
  const bool EffectiveExec = HasExec || (DEPDisabled && ProtIsReadable(Prot));
  const bool EffectiveRWX = EffectiveExec && ProtIsWritable(Prot);

  if (!EffectiveExec) {
    return false;
  }

  XIntervals.Insert(ProtInterval);
  if (EffectiveRWX) {
    LogMan::Msg::DFmt("Add SMC interval: {:X} - {:X}", ProtInterval.Offset, ProtInterval.End);
    RWXIntervals.Insert(ProtInterval);
  } else {
    RWXIntervals.Remove(ProtInterval);
  }
  if (DEPDisabled && !HasExec) {
    DEPPromotedIntervals.Insert(ProtInterval);
  }
  else {
    // Asked for execute outright: trapping it for writes has to keep execute.
    DEPPromotedIntervals.Remove(ProtInterval);
  }
  return true;
}

void InvalidationTracker::HandleMemoryProtectionNotification(uint64_t Address, uint64_t Size, ULONG Prot) {
  const auto AlignedBase = Address & FEXCore::Utils::FEX_PAGE_MASK;
  const auto AlignedSize = (Address - AlignedBase + Size + FEXCore::Utils::FEX_PAGE_SIZE - 1) & FEXCore::Utils::FEX_PAGE_MASK;

  // The guest has just set this protection itself, so it is what the guest should see from now on.
  ForgetTrapped(AlignedBase, AlignedSize);

  const bool NeedsInvalidate = [&]() {
    std::unique_lock Lock(IntervalsLock);

    FEXCore::IntervalList<uint64_t>::Interval ProtInterval {AlignedBase, AlignedBase + AlignedSize};

    if (InsertIfExecutableLocked(ProtInterval, Prot)) {
      return true;
    } else if (XIntervals.Intersect(ProtInterval)) {
      XIntervals.Remove(ProtInterval);
      RWXIntervals.Remove(ProtInterval);
      InlineSMCIntervals.Remove(ProtInterval);
      ClearRWXPageFaultCountsLocked(AlignedBase, AlignedBase + AlignedSize);
      if (DEPDisabled) {
        DEPPromotedIntervals.Remove(ProtInterval);
      }
      return true;
    }

    return false;
  }();

  // Protection changes must reset decoder permissions, including for volatile pages. Ordinary cached entry
  // instructions can also span into a volatile page, so their translations must be invalidated here.
  if (NeedsInvalidate) {
    // IntervalsLock cannot be held during invalidation
    InvalidateIntervalInternal(AlignedBase, AlignedSize);
  }
}

void InvalidationTracker::HandleProcessExecuteFlagsChange(ULONG Flags) {
  const bool DisableDEP = (Flags & MEM_EXECUTE_OPTION_ENABLE) != 0;

  std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
  std::unique_lock Lock(IntervalsLock);

  if (DisableDEP == DEPDisabled) {
    return;
  }

  DEPDisabled = DisableDEP;

  if (DisableDEP) {
    DEPPromotedIntervals.Clear();

    MEMORY_BASIC_INFORMATION Info;
    uint64_t Address = 0;

    while (VirtualQuery(reinterpret_cast<LPCVOID>(Address), &Info, sizeof(Info))) {
      uint64_t BaseAddress = reinterpret_cast<uint64_t>(Info.BaseAddress);
      if (Info.State == MEM_COMMIT && ProtIsReadable(Info.Protect) && !ProtHasExec(Info.Protect)) {
        const auto AlignedBase = BaseAddress & FEXCore::Utils::FEX_PAGE_MASK;
        const auto AlignedSize = (BaseAddress - AlignedBase + Info.RegionSize + FEXCore::Utils::FEX_PAGE_SIZE - 1) & FEXCore::Utils::FEX_PAGE_MASK;
        FEXCore::IntervalList<uint64_t>::Interval ProtInterval {AlignedBase, AlignedBase + AlignedSize};

        XIntervals.Insert(ProtInterval);
        if (ProtIsWritable(Info.Protect)) {
          RWXIntervals.Insert(ProtInterval);
        }
        DEPPromotedIntervals.Insert(ProtInterval);
      }

      Address = BaseAddress + Info.RegionSize;
    }
  } else {
    for (const auto& Interval : DEPPromotedIntervals) {
      XIntervals.Remove(Interval);
      RWXIntervals.Remove(Interval);
    }
    DEPPromotedIntervals.Clear();
  }

  // Invalidate all cached code: previously-compiled blocks may contain NoExec stubs for addresses
  // that are now executable (or reference regions whose executability just changed).
  InvalidateIntervalInternalLocked(0, std::numeric_limits<uint64_t>::max());
}

void InvalidationTracker::HandleImageMap(std::string_view Name, uint64_t Address) {
  auto* Nt = RtlImageNtHeader(reinterpret_cast<HMODULE>(Address));
  auto* SectionsBegin = IMAGE_FIRST_SECTION(Nt);
  auto* SectionsEnd = SectionsBegin + Nt->FileHeader.NumberOfSections;
  uint64_t LastExecutableSectionEnd = 0;

  for (auto* Section = SectionsBegin; Section != SectionsEnd; Section++) {
    if (Section->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
      std::unique_lock Lock(IntervalsLock);

      uint64_t SectionBase = Address + Section->VirtualAddress;
      uint64_t SectionEnd = SectionBase + Section->Misc.VirtualSize;
      XIntervals.Insert({SectionBase, SectionEnd});
      LastExecutableSectionEnd = std::max(LastExecutableSectionEnd, SectionEnd);
      if (Section->Characteristics & IMAGE_SCN_MEM_WRITE) {
        LogMan::Msg::DFmt("Add image SMC interval: {:X} - {:X}", SectionBase, SectionBase + Section->Misc.VirtualSize);
        RWXIntervals.Insert({SectionBase, SectionBase + Section->Misc.VirtualSize});
        if (IsInlineSMCCheckSection(*Section)) {
          const auto InlineBase = SectionBase & FEXCore::Utils::FEX_PAGE_MASK;
          const auto InlineEnd = FEXCore::AlignUp(SectionEnd, FEXCore::Utils::FEX_PAGE_SIZE);
          LogMan::Msg::DFmt("Add inline SMC check interval: {:X} - {:X}", InlineBase, InlineEnd);
          InlineSMCIntervals.Insert({InlineBase, InlineEnd});
        }
      }
    }
  }

  FEX_CONFIG_OPT(MonoHacks, MONOHACKS);
  if (MonoHacks && (Name == "mono-2.0-bdwgc.dll" || Name == "mono.dll")) {
    FEX_CONFIG_OPT(MaxInst, MAXINST);
    FEX_CONFIG_OPT(Multiblock, MULTIBLOCK);
    if (Multiblock && MaxInst() >= 500) {
      // Require these settings to ensure we can safely hook all SMC sites in a single block
      CTX.MarkMonoDetected();
      MonoBackpatcherDetectionPending = true;
      MonoBase = Address;
      MonoEnd = LastExecutableSectionEnd;
    } else {
      LogMan::Msg::IFmt("Not applying mono hacks, Multiblock with MaxInst >= 500 required");
    }
  }
}

InvalidationTracker::InvalidateContainingSectionResult InvalidationTracker::InvalidateContainingSection(uint64_t Address, bool Free) {
  MEMORY_BASIC_INFORMATION Info;
  if (NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(Address), MemoryBasicInformation, &Info, sizeof(Info), nullptr)) {
    return {Address, 0};
  }

  const auto SectionBase = reinterpret_cast<uint64_t>(Info.AllocationBase);
  auto SectionSize = reinterpret_cast<uint64_t>(Info.BaseAddress) + Info.RegionSize - SectionBase;

  while (!NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(SectionBase + SectionSize), MemoryBasicInformation, &Info,
                               sizeof(Info), nullptr) &&
         reinterpret_cast<uint64_t>(Info.AllocationBase) == SectionBase) {
    SectionSize += Info.RegionSize;
  }

  // Drop the intervals before invalidating and under the same lock, so a racing compile can't cache code from the range
  // once it has been invalidated. Until EndSectionUnmap, QueryExecutableRange must not learn the view again either.
  std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
  if (Free) {
    ForgetTrapped(SectionBase, SectionSize);
    CTX.RemoveVolatileCode(SectionBase, SectionBase + SectionSize);
    std::unique_lock Lock(IntervalsLock);
    XIntervals.Remove({SectionBase, SectionBase + SectionSize});
    RWXIntervals.Remove({SectionBase, SectionBase + SectionSize});
    InlineSMCIntervals.Remove({SectionBase, SectionBase + SectionSize});
    DEPPromotedIntervals.Remove({SectionBase, SectionBase + SectionSize});
    ClearRWXPageFaultCountsLocked(SectionBase, SectionBase + SectionSize);
    UnmappingSections[GetCurrentThreadId()] = {SectionBase, SectionBase + SectionSize};
  }
  InvalidateIntervalInternalLocked(SectionBase, SectionSize);

  return {SectionBase, SectionSize};
}

void InvalidationTracker::EndSectionUnmap() {
  std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
  FEXCore::IntervalList<uint64_t>::Interval Section {};
  {
    std::unique_lock Lock(IntervalsLock);
    if (auto It = UnmappingSections.find(GetCurrentThreadId()); It != UnmappingSections.end()) {
      Section = It->second;
      UnmappingSections.erase(It);
    }
  }
  // Drop the NoExec blocks compiled while the view was refused: they are wrong for whatever is mapped here next,
  // and for the view itself if the unmap failed.
  if (Section.End != Section.Offset) {
    InvalidateIntervalInternalLocked(Section.Offset, Section.End - Section.Offset);
  }
}

void InvalidationTracker::InvalidateAlignedInterval(uint64_t Address, uint64_t Size, bool Free) {
  if (!Address) {
    // Match the Windows behaviour when passed a NULL base address.
    Size = std::numeric_limits<uint64_t>::max();
  }

  const auto AlignedBase = Address & FEXCore::Utils::FEX_PAGE_MASK;
  const auto AlignedSize = std::max(Size, (Address - AlignedBase + Size + FEXCore::Utils::FEX_PAGE_SIZE - 1) & FEXCore::Utils::FEX_PAGE_MASK);

  {
    // Code is only ever translated from executable intervals, and leaving them invalidates it, so a range that
    // doesn't overlap one has nothing to invalidate. This keeps file reads and frees of data memory from taking the
    // code invalidation lock, which waits for every compile in progress.
    std::shared_lock Lock(IntervalsLock);
    if (!XIntervals.Intersect({AlignedBase, AlignedBase + AlignedSize}) && !(Free && CTX.IsVolatileCode(AlignedBase, AlignedSize))) {
      return;
    }
  }

  // Drop the intervals before invalidating and under the same lock, so a racing compile can't cache code from the range.
  std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
  if (Free) {
    ForgetTrapped(AlignedBase, AlignedSize);
    CTX.RemoveVolatileCode(AlignedBase, AlignedBase + AlignedSize);
    std::unique_lock Lock(IntervalsLock);
    XIntervals.Remove({AlignedBase, AlignedBase + AlignedSize});
    RWXIntervals.Remove({AlignedBase, AlignedBase + AlignedSize});
    // Memory allocated here later starts fresh: left promoted, a page allocated executable would be trapped
    // for writes without its execute permission (Mono's JIT reuses freed pages this way).
    DEPPromotedIntervals.Remove({AlignedBase, AlignedBase + AlignedSize});
    InlineSMCIntervals.Remove({AlignedBase, AlignedBase + AlignedSize});
    ClearRWXPageFaultCountsLocked(AlignedBase, AlignedBase + AlignedSize);
  }
  InvalidateIntervalInternalLocked(AlignedBase, AlignedSize);
}

void InvalidationTracker::BeginFree(uint64_t Address, uint64_t Size) {
  auto Base = Address & FEXCore::Utils::FEX_PAGE_MASK;
  auto End = (Address + Size + FEXCore::Utils::FEX_PAGE_SIZE - 1) & FEXCore::Utils::FEX_PAGE_MASK;

  if (!Size) {
    // The whole allocation. Anything but its base address makes the system call fail.
    End = Base;
    MEMORY_BASIC_INFORMATION Info;
    while (Base && !NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(End), MemoryBasicInformation, &Info, sizeof(Info), nullptr) &&
           Info.State != MEM_FREE && reinterpret_cast<uint64_t>(Info.AllocationBase) == Base) {
      End = reinterpret_cast<uint64_t>(Info.BaseAddress) + Info.RegionSize;
    }
  }

  const FEXCore::IntervalList<uint64_t>::Interval Range {Base, End};
  const bool Tracked = [&]() {
    std::shared_lock Lock(IntervalsLock);
    return Base < End && (XIntervals.Intersect(Range) || CTX.IsVolatileCode(Base, End - Base));
  }();

  FreeingRange Freeing;
  if (Tracked) {
    // As in InvalidateAlignedInterval: drop the intervals before invalidating, under the same lock.
    std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
    {
      std::unique_lock Lock(IntervalsLock);
      const auto Take = [&](auto& List, FreeingRange::Intervals& Taken) {
        for (const auto& Interval : List) {
          const auto Start = std::max(Interval.Offset, Range.Offset);
          const auto Stop = std::min(Interval.End, Range.End);
          if (Start < Stop) {
            Taken.push_back({Start, Stop});
          }
        }
        List.Remove(Range);
      };
      Take(XIntervals, Freeing.X);
      Take(RWXIntervals, Freeing.RWX);
      Take(InlineSMCIntervals, Freeing.InlineSMC);
      Take(DEPPromotedIntervals, Freeing.DEPPromoted);
      ClearRWXPageFaultCountsLocked(Base, End);
    }
    ForgetTrapped(Base, End - Base);
    CTX.RemoveVolatileCode(Base, End);
    InvalidateIntervalInternalLocked(Base, End - Base);
  }

  // Last, as invalidation can free memory of its own.
  std::unique_lock Lock(IntervalsLock);
  FreeingRanges.insert_or_assign(GetCurrentThreadId(), std::move(Freeing));
}

void InvalidationTracker::EndFree(uint64_t Address, uint64_t Size, bool Success) {
  FreeingRange Freeing;
  bool Begun = false;
  {
    std::unique_lock Lock(IntervalsLock);
    if (auto It = FreeingRanges.find(GetCurrentThreadId()); It != FreeingRanges.end()) {
      Freeing = std::move(It->second);
      FreeingRanges.erase(It);
      Begun = true;
    }
    if (Begun && !Success) {
      const auto Restore = [](auto& List, const FreeingRange::Intervals& Taken) {
        for (const auto& Interval : Taken) {
          List.Insert(Interval);
        }
      };
      Restore(XIntervals, Freeing.X);
      Restore(RWXIntervals, Freeing.RWX);
      Restore(InlineSMCIntervals, Freeing.InlineSMC);
      Restore(DEPPromotedIntervals, Freeing.DEPPromoted);
    }
  }

  if (!Begun) {
    // Another process freed it, and this thread only saw the second of the two notifications.
    if (Success) {
      InvalidateAlignedInterval(Address, Size, true);
    }
  } else if (!Success) {
    // Drop the NoExec blocks compiled while the range wasn't tracked.
    for (const auto& Interval : Freeing.X) {
      InvalidateIntervalInternal(Interval.Offset, Interval.End - Interval.Offset);
    }
  }
}

void InvalidationTracker::ReprotectRWXIntervals(uint64_t Address, uint64_t Size) {
  ProtectRWXIntervalsInternal(Address, Size, false);
}

void InvalidationTracker::ClearRWXPageFaultCountsLocked(uint64_t Begin, uint64_t End) {
  for (auto It = RWXPageFaultCounts.begin(); It != RWXPageFaultCounts.end();) {
    if (It->first >= Begin && It->first < End) {
      It = RWXPageFaultCounts.erase(It);
    } else {
      ++It;
    }
  }
}

bool InvalidationTracker::HandleRWXAccessViolation(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPc, uint64_t FaultAddress) {
  const uint64_t PageBase = FaultAddress & FEXCore::Utils::FEX_PAGE_MASK;
  bool Repeated = false;
  const auto [NeedsInvalidate, UntrapProt] = [&](uint64_t Address) -> std::pair<bool, ULONG> {
    std::unique_lock Lock(IntervalsLock);
    if (!RWXIntervals.Query(Address).Enclosed) {
      return {false, 0};
    }
    if (!SMCDetectionDisabled && !InlineSMCIntervals.Query(PageBase).Enclosed) {
      auto& Faults = RWXPageFaultCounts[PageBase];
      auto Place = Faults.Written[(Address - PageBase) / 16];
      if (!Place) {
        Place = true;
      } else if (Repeated = true; ++Faults.Repeats >= kInlineSMCPromotionThreshold) {
        InlineSMCIntervals.Insert({PageBase, PageBase + FEXCore::Utils::FEX_PAGE_SIZE});
        RWXPageFaultCounts.erase(PageBase);
        LogMan::Msg::IFmt("Promoting thrashing RWX page {:X} to inline SMC checks", PageBase);
      }
    }
    return {true, GetUntrapProt(Address)};
  }(FaultAddress);

  if (NeedsInvalidate) {
    // IntervalsLock cannot be held during invalidation
    {
      std::scoped_lock Lock(CTX.GetCodeInvalidationMutex());

      InvalidateIntervalInternalLocked(PageBase, FEXCore::Utils::FEX_PAGE_SIZE);

      // Invalidate, then unprotect the faulting page with the compilation lock held to ensure that any racing invalidations are not dropped.
      ULONG TmpProt;
      void* TmpAddress = reinterpret_cast<void*>(FaultAddress);
      SIZE_T TmpSize = 1;
      if (!NtProtectVirtualMemory(NtCurrentProcess(), &TmpAddress, &TmpSize, UntrapProt, &TmpProt)) {
        ForgetTrapped(reinterpret_cast<uint64_t>(TmpAddress), TmpSize);
      }
      // A JIT that fills a page with new functions faults as often as code that is rewritten, but its code stays: count only
      // writes to a place that was written before.
      // Code that rewrites its own block (an unpacker, a loop patching itself) needs the write trap to see its new bytes.
      if (Repeated && (!CTX.IsAddressInCodeBuffer(Thread, HostPc) || !CTX.IsAddressInCurrentBlock(Thread, HostPc, FaultAddress, 16))) {
        DetectVolatileRegion(FaultAddress);
      }
    }
    DetectMonoBackpatcherBlock(Thread, HostPc);
    return true;
  }
  return false;
}

void InvalidationTracker::DetectVolatileRegion(uint64_t FaultAddress) {
  const uint64_t Page = FaultAddress & FEXCore::Utils::FEX_PAGE_MASK;
  if (CTX.IsVolatileCode(Page)) {
    return;
  }
  const size_t Idx = (Page >> 12) & 1023;
  const uint64_t Now = FEXCore::Utils::SpinWaitLock::GetCycleCounter();
  if (VolatileFaultPage[Idx] != Page) {
    VolatileFaultPage[Idx] = Page;
    VolatileFaultCount[Idx] = 0;
    VolatileFaultStart[Idx] = Now;
  }
  if (++VolatileFaultCount[Idx] < 16) {
    return;
  }
  if (Now - VolatileFaultStart[Idx] > FEXCore::Utils::SpinWaitLock::CycleCounterFrequency) {
    // Slower than 16 faults in a second: start counting again.
    VolatileFaultCount[Idx] = 0;
    VolatileFaultStart[Idx] = Now;
    return;
  }

  MEMORY_BASIC_INFORMATION Info;
  if (NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(Page), MemoryBasicInformation, &Info, sizeof(Info), nullptr)) {
    return;
  }
  if (Info.Type != MEM_PRIVATE) {
    // A page of an image (or a mapping) that takes 16 write faults within one second becomes a volatile
    // code page on its own: no write trap, its blocks compiled on every visit and cached by RIP and content.
    CTX.AddVolatileCodeRegion(Page, FEXCore::Utils::FEX_PAGE_SIZE, true);
    if (!CTX.IsVolatileCode(Page)) {
      return;
    }
    LogMan::Msg::IFmt("Volatile code page: {:X}", Page);
    // The fault handler already gave the guest its write permission back on this page.
    InvalidateIntervalInternalLocked(Page, FEXCore::Utils::FEX_PAGE_SIZE);
    return;
  }
  const uint64_t Base = reinterpret_cast<uint64_t>(Info.AllocationBase);
  uint64_t Size = reinterpret_cast<uint64_t>(Info.BaseAddress) + Info.RegionSize - Base;
  while (!NtQueryVirtualMemory(NtCurrentProcess(), reinterpret_cast<void*>(Base + Size), MemoryBasicInformation, &Info, sizeof(Info), nullptr) &&
         reinterpret_cast<uint64_t>(Info.AllocationBase) == Base) {
    Size += Info.RegionSize;
  }
  if (Size > 64ULL * 1024 * 1024) {
    return;
  }

  CTX.AddVolatileCodeRegion(Base, Size);
  if (!CTX.IsVolatileCode(Page)) {
    return;
  }
  LogMan::Msg::IFmt("Volatile code region: {:X} - {:X}", Base, Base + Size);
  {
    // Checked on entry from now on, not by each instruction.
    std::unique_lock Lock(IntervalsLock);
    InlineSMCIntervals.Remove({Base, Base + Size});
  }

  // Drop the code compiled there, then give the guest its write permission back on every page FEX trapped.
  InvalidateIntervalInternalLocked(Base, Size);
  for (uint64_t Addr = Base; Addr < Base + Size;) {
    FEXCore::IntervalList<uint64_t>::QueryResult Query;
    {
      std::scoped_lock TLock(TrappedLock);
      Query = TrappedIntervals.Query(Addr);
    }
    if (!Query.Size) {
      break;
    }
    const uint64_t End = std::min(Base + Size, Addr + Query.Size);
    if (Query.Enclosed) {
      ULONG Prot;
      {
        std::shared_lock Lock(IntervalsLock);
        Prot = GetUntrapProt(Addr);
      }
      void* TmpAddress = reinterpret_cast<void*>(Addr);
      SIZE_T TmpSize = End - Addr;
      ULONG TmpProt;
      if (!NtProtectVirtualMemory(NtCurrentProcess(), &TmpAddress, &TmpSize, Prot, &TmpProt)) {
        ForgetTrapped(Addr, End - Addr);
      }
    }
    Addr = End;
  }
}

bool InvalidationTracker::BeginUntrackedWriteLocked(uint64_t Address, uint64_t Size) {
  return ProtectRWXIntervalsInternal(Address, Size, true);
}

uint64_t InvalidationTracker::ExecuteFaultAddress(uint64_t Rip) {
  constexpr uint64_t MaxInstSize = 15;
  {
    std::shared_lock Lock(IntervalsLock);
    const auto XResult = XIntervals.Query(Rip);
    if (!XResult.Enclosed) {
      return Rip;
    }
    if (XResult.Interval.End - Rip < MaxInstSize) {
      return XResult.Interval.End;
    }
  }

  // All of the instruction is executable by now. Either another thread unlocked its page after this one faulted, and the
  // fault was at RIP (not at the end of the executable range, a page that has nothing to do with it), or another thread is
  // just locking its page, which the intervals don't show until that is done: name the page that can't be read.
  // The lock isn't held for this, as the read can fault.
  uint8_t Byte;
  const uint64_t LastPage = (Rip + MaxInstSize - 1) & FEXCore::Utils::FEX_PAGE_MASK;
  if (LastPage > Rip && FEXCore::GuestCodeRead::Read(&Byte, reinterpret_cast<const void*>(Rip), 1) &&
      !FEXCore::GuestCodeRead::Read(&Byte, reinterpret_cast<const void*>(LastPage), 1)) {
    return LastPage;
  }
  return Rip;
}

FEXCore::HLE::ExecutableRangeInfo InvalidationTracker::QueryExecutableRange(uint64_t Address) {
  {
    std::shared_lock Lock(IntervalsLock);
    if (XIntervals.Query(Address).Enclosed) {
      return QueryExecutableRangeLocked(Address);
    }
  }

  // Mapping a view of a non-image section raises no protection notification, so an executable view (for example
  // code written through a second, writable view of the same section) is learnt from its page protection here.
  // Query under the lock: a protection change notifies under it after changing the pages, so it can't be lost in between.
  // A view that is being unmapped is still visible here, so it is refused until EndSectionUnmap.
  // A guard page is refused so the decoder never trips the guard itself; the guest's fetch faults instead.
  // Writes through another, non-executable view of the section are not seen by SMC detection.
  std::unique_lock Lock(IntervalsLock);
  if (XIntervals.Query(Address).Enclosed) {
    return QueryExecutableRangeLocked(Address);
  }
  for (const auto& [TID, Section] : UnmappingSections) {
    if (Address >= Section.Offset && Address < Section.End) {
      return {};
    }
  }
  MEMORY_BASIC_INFORMATION Info;
  if (!VirtualQuery(reinterpret_cast<LPCVOID>(Address), &Info, sizeof(Info)) || Info.State != MEM_COMMIT || Info.Type != MEM_MAPPED ||
      (Info.Protect & PAGE_GUARD)) {
    return {};
  }

  const auto Base = reinterpret_cast<uint64_t>(Info.BaseAddress);
  if (!InsertIfExecutableLocked({Base, Base + Info.RegionSize}, Info.Protect)) {
    return {};
  }
  return QueryExecutableRangeLocked(Address);
}

FEXCore::HLE::ExecutableRangeInfo InvalidationTracker::QueryExecutableRangeLocked(uint64_t Address) {
  const auto XResult = XIntervals.Query(Address);
  if (!XResult.Enclosed) {
    return {};
  }
  FEXCore::HLE::ExecutableRangeInfo Info;
  const auto RWXResult = RWXIntervals.Query(Address);
  if (RWXResult.Enclosed) {
    Info = {RWXResult.Interval.Offset, RWXResult.Interval.End - RWXResult.Interval.Offset, true};
  } else if (RWXResult.Size && RWXResult.Size < XResult.Size) {
    Info = {XResult.Interval.Offset, RWXResult.Interval.Offset - XResult.Interval.Offset, false};
  } else {
    Info = {XResult.Interval.Offset, XResult.Interval.End - XResult.Interval.Offset, false};
  }

  Info = ClipToInlineSMCIntervals(Address, Info);

  // Code in a view of a data section that has another view mapped: check its bytes as it runs, and keep the range
  // to the view so code outside it isn't checked.
  for (const auto& View : SectionViews) {
    if (Address < View.Base || Address >= View.Base + View.Size) {
      continue;
    }
    bool Shared = false;
    for (const auto& Other : SectionViews) {
      if (&Other != &View && Other.Group == View.Group) {
        Shared = true;
        break;
      }
    }
    const auto Base = std::max(Info.Base, View.Base);
    const auto End = std::min(Info.Base + Info.Size, View.Base + View.Size);
    Info.Base = Base;
    Info.Size = End - Base;
    Info.Validate = Shared;
    return Info;
  }
  // Keep a range that starts before a view from running into it unchecked.
  for (const auto& View : SectionViews) {
    if (View.Base > Address && View.Base < Info.Base + Info.Size) {
      Info.Size = View.Base - Info.Base;
    }
  }
  return Info;
}

FEXCore::HLE::ExecutableRangeInfo InvalidationTracker::ClipToInlineSMCIntervals(uint64_t Address, FEXCore::HLE::ExecutableRangeInfo Range) const {
  const auto End = Range.Base + Range.Size;
  if (SMCDetectionDisabled || !InlineSMCIntervals.Intersect({Range.Base, End})) {
    return Range;
  }

  // The decoder applies the result to the whole range, so it must either need inline checks throughout or nowhere.
  const auto InlineResult = InlineSMCIntervals.Query(Address);
  if (InlineResult.Enclosed && Range.Writable) {
    const auto ClippedBase = std::max(Range.Base, InlineResult.Interval.Offset);
    const auto ClippedEnd = std::min(End, InlineResult.Interval.End);
    return {ClippedBase, ClippedEnd - ClippedBase, true, Range.Validate, true};
  }

  // A non-writable range may begin below writable pages that precede Address, so start at Address.
  const auto ClippedEnd = (!InlineResult.Enclosed && InlineResult.Size) ? std::min(End, Address + InlineResult.Size) : End;
  return {Address, ClippedEnd - Address, Range.Writable, Range.Validate, false};
}

void InvalidationTracker::HandleDataSectionMap(HANDLE Section, uint64_t Address, uint64_t Size, uint64_t Offset) {
  if (!Section || !Address || !Size) {
    return;
  }
  HANDLE Dup {};
  if (NtDuplicateObject(NtCurrentProcess(), Section, NtCurrentProcess(), &Dup, 0, 0, DUPLICATE_SAME_ACCESS)) {
    return;
  }
  const auto Base = Address & FEXCore::Utils::FEX_PAGE_MASK;
  const auto AlignedSize = (Address - Base + Size + FEXCore::Utils::FEX_PAGE_SIZE - 1) & FEXCore::Utils::FEX_PAGE_MASK;

  std::vector<HANDLE> Stale;
  std::vector<std::pair<uint64_t, uint64_t>> Recheck;
  {
    std::unique_lock Lock(IntervalsLock);
    // Views whose unmap wasn't seen can't overlap a new one.
    for (auto It = SectionViews.begin(); It != SectionViews.end();) {
      if (It->Base < Base + AlignedSize && Base < It->Base + It->Size) {
        Stale.push_back(It->Section);
        It = SectionViews.erase(It);
      } else {
        ++It;
      }
    }
    uint64_t Group = 0;
    for (const auto& View : SectionViews) {
      if (NtCompareObjects(View.Section, Dup) == 0) {
        Group = View.Group;
        break;
      }
    }
    if (Group) {
      // Code already translated from the other views ran unchecked: translate it again with the checks.
      for (const auto& View : SectionViews) {
        if (View.Group == Group) {
          Recheck.emplace_back(View.Base, View.Size);
        }
      }
    } else {
      Group = NextSectionGroup++;
    }
    SectionViews.push_back({Base, AlignedSize, Dup, Group});
  }
  for (auto Handle : Stale) {
    NtClose(Handle);
  }
  for (auto [ViewBase, ViewSize] : Recheck) {
    InvalidateIntervalInternal(ViewBase, ViewSize);
  }
}

void InvalidationTracker::HandleDataSectionUnmap(uint64_t Address) {
  HANDLE Section {};
  {
    std::unique_lock Lock(IntervalsLock);
    for (auto It = SectionViews.begin(); It != SectionViews.end(); ++It) {
      if (Address >= It->Base && Address < It->Base + It->Size) {
        Section = It->Section;
        SectionViews.erase(It);
        break;
      }
    }
  }
  if (Section) {
    NtClose(Section);
  }
}

void InvalidationTracker::DetectMonoBackpatcherBlock(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPc) {
  if (!MonoBackpatcherDetectionPending) {
    return;
  }

  if (!CTX.IsAddressInCodeBuffer(Thread, HostPc)) {
    return;
  }

  uint64_t RIP = CTX.RestoreRIPFromHostPC(Thread, HostPc);
  if (!RIP || RIP < MonoBase || RIP >= MonoEnd) {
    return;
  }

  static constexpr uint8_t XChgOp = 0x87;
  if (*reinterpret_cast<uint8_t*>(RIP) != XChgOp && *reinterpret_cast<uint8_t*>(RIP + 1) != XChgOp) {
    return;
  }

  uint64_t BlockEntry = CTX.GetGuestBlockEntry(Thread, HostPc);
  LogMan::Msg::DFmt("Detected mono backpatcher at: {:X}", BlockEntry);
  DisableSMCDetection();
  {
    std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
    CTX.MarkMonoBackpatcherBlock(BlockEntry);
  }
  InvalidateAlignedInterval(BlockEntry, FEXCore::Utils::FEX_PAGE_SIZE, false);
}

void InvalidationTracker::DisableSMCDetection() {
  std::unique_lock Lock(IntervalsLock);
  SMCDetectionDisabled = true;
  uint64_t Address = 0;

  // Reprotect all RWX intervals as writable
  FEXCore::IntervalList<uint64_t>::QueryResult Query;
  do {
    Query = RWXIntervals.Query(Address);
    if (Query.Enclosed) {
      void* TmpAddress = reinterpret_cast<void*>(Address);
      SIZE_T TmpSize = static_cast<SIZE_T>(Query.Size);
      ULONG TmpProt;
      NtProtectVirtualMemory(NtCurrentProcess(), &TmpAddress, &TmpSize, GetUntrapProt(Address), &TmpProt);
    }
    Address += Query.Size;
  } while (Query.Size);

  std::scoped_lock TLock(TrappedLock);
  TrappedIntervals.Clear();
}

ULONG InvalidationTracker::GetTrapProt(uint64_t Address) const {
  if (DEPDisabled && DEPPromotedIntervals.Query(Address).Enclosed) {
    return PAGE_READONLY;
  }
  return PAGE_EXECUTE_READ;
}

ULONG InvalidationTracker::GetUntrapProt(uint64_t Address) const {
  if (DEPDisabled && DEPPromotedIntervals.Query(Address).Enclosed) {
    return PAGE_READWRITE;
  }
  return PAGE_EXECUTE_READWRITE;
}

void InvalidationTracker::InvalidateIntervalInternal(uint64_t Address, uint64_t Size) {
  std::scoped_lock CodeLock(CTX.GetCodeInvalidationMutex());
  InvalidateIntervalInternalLocked(Address, Size);
}

void InvalidationTracker::InvalidateIntervalInternalLocked(uint64_t Address, uint64_t Size) {
  // NOTE: This assumes CodeInvalidationMutex is locked by the caller
  CTX.InvalidateCodeBuffersCodeRange(Address, Size);
  // A thread starting or exiting meanwhile would leave this loop on a freed node (a garbage thread state).
  std::shared_lock ThreadsMapLock(ThreadsLock);
  for (auto Thread : Threads) {
    CTX.InvalidateThreadCachedCodeRange(Thread.second, Address, Size);
  }
}

bool InvalidationTracker::ProtectRWXIntervalsInternal(uint64_t Address, uint64_t Size, bool ForWriteLocked) {
  const auto End = Address + Size;
  std::shared_lock Lock(IntervalsLock);

  if (SMCDetectionDisabled) {
    return false;
  }

  bool HitRWXInterval = false;
  do {
    const auto Query = RWXIntervals.Query(Address);
    if (Query.Enclosed) {
      if (!HitRWXInterval) {
        if (ForWriteLocked) {
          // If we are protecting as writable, then the entire range must be invalidated before any protections are
          // applied and the invalidation mutex must be locked throughout.
          // Do this lazily only when an RWX region is actually hit.
          // NOTE: This assumes CodeInvalidationMutex is locked by the caller
          InvalidateIntervalInternalLocked(Address, Size);
        }
        HitRWXInterval = true;
      }
      const auto IntervalEnd = std::min(End, Address + Query.Size);
      for (auto ProtAddress = Address; ProtAddress < IntervalEnd;) {
        // Pages that rely on inline code checks are never trapped
        const auto InlineQuery = ForWriteLocked ? decltype(InlineSMCIntervals)::QueryResult {} : InlineSMCIntervals.Query(ProtAddress);
        const auto ProtEnd = InlineQuery.Size ? std::min(IntervalEnd, ProtAddress + InlineQuery.Size) : IntervalEnd;
        if (ForWriteLocked) {
          void* TmpAddress = reinterpret_cast<void*>(ProtAddress);
          SIZE_T TmpSize = static_cast<SIZE_T>(ProtEnd - ProtAddress);
          ULONG TmpProt;
          if (!NtProtectVirtualMemory(NtCurrentProcess(), &TmpAddress, &TmpSize, GetUntrapProt(ProtAddress), &TmpProt)) {
            ForgetTrapped(reinterpret_cast<uint64_t>(TmpAddress), TmpSize);
          }
        } else if (!InlineQuery.Enclosed) {
          // Trap page by page: the old protection NtProtectVirtualMemory reports is that of the first page only, and a
          // page is only recorded as trapped if the guest really had it writable (it may have set it read-only since).
          for (uint64_t Page = ProtAddress & FEXCore::Utils::FEX_PAGE_MASK; Page < ProtEnd; Page += FEXCore::Utils::FEX_PAGE_SIZE) {
            if (CTX.IsVolatileCode(Page)) {
              continue;
            }
            void* TmpAddress = reinterpret_cast<void*>(Page);
            SIZE_T TmpSize = FEXCore::Utils::FEX_PAGE_SIZE;
            ULONG TmpProt = 0;
            const ULONG TrapProt = GetTrapProt(Page);
            if (!NtProtectVirtualMemory(NtCurrentProcess(), &TmpAddress, &TmpSize, TrapProt, &TmpProt) && (TmpProt & 0xff) != TrapProt &&
                (TmpProt & 0xff) == GetUntrapProt(Page)) {
              RecordTrapped(Page, FEXCore::Utils::FEX_PAGE_SIZE);
            }
          }
        }
        ProtAddress = ProtEnd;
      }
    } else if (!Query.Size) {
      // No more regions past `Address` in the interval list
      break;
    }

    Address += Query.Size;
  } while (Address < End);

  return HitRWXInterval;
}

void InvalidationTracker::RecordTrapped(uint64_t Address, uint64_t Size) {
  std::scoped_lock TLock(TrappedLock);
  TrappedIntervals.Insert({Address, Address + Size});
}

void InvalidationTracker::ForgetTrapped(uint64_t Address, uint64_t Size) {
  std::scoped_lock TLock(TrappedLock);
  TrappedIntervals.Remove({Address, Address + Size});
}

} // namespace FEX::Windows
