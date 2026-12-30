// SPDX-License-Identifier: MIT
#include "DarwinSignalDelegator.h"
#include "CodeValidation.h"
#include "CrashReport.h"
#include "GuardAlias.h"
#include "GuardedLoadPatch.h"
#include "GuardedLoadStub.h"
#include "GuardedStore.h"
#include "HitchLog.h"
#include "LkdGlue.h"
#include <FEXCore/Utils/GuestBase.h>
#include "DarwinContext.h"
#include "Host.h"
#include "CodeEvents.h"
#include "DarwinSyscallHandler.h"
#include "GuestSignalAbi.h"

#include <FEXCore/Core/CodeInvalidation.h>
#include <FEXCore/Utils/ArchHelpers/Arm64.h>
#include <FEXCore/Utils/LongJump.h>
#include <FEXCore/Utils/SignalScopeGuards.h>
#include <FEXCore/Utils/TypeDefines.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <csignal>
#include <cstring>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <unistd.h>

thread_local GuestThread* CurrentGuestThread = nullptr;

extern "C" uint64_t fexdarwin_lkd_window_size(void);
extern "C" int fexdarwin_lkd_vma_at(uint64_t gva, uint64_t* start, uint64_t* end, uint32_t* prot);
extern "C" int fexdarwin_lkd_code_write_fault(uint64_t gva);
extern "C" int fexdarwin_lkd_code_watched(uint64_t gva);
extern "C" int fexdarwin_lkd_guard_fault(uint64_t gva, int write, uint64_t* page);
extern "C" void fexdarwin_lkd_guard_close(uint64_t page);
extern "C" int fexdarwin_lkd_guard_store(uint64_t gva);
extern "C" int fexdarwin_lkd_guard_read(uint64_t gva, void* dst, unsigned len);
extern "C" void fexdarwin_lkd_guard_close_all(void);
extern "C" int fexdarwin_lkd_guard_aliases(uint64_t gva, const void* alias[4], const uint64_t** gen, uint64_t* gen_now);
extern "C" void fexdarwin_kick_trampoline();

namespace {
// Protection of the guest page holding Addr: negative when unmapped. In LKD mode the VMA table of LKD is the authority.
int GuestProtAt(uint64_t Addr) {
  if (LkdEnabled()) {
    uint64_t S, E;
    uint32_t P;
    return fexdarwin_lkd_vma_at(Addr, &S, &E, &P) == 0 ? static_cast<int>(P) : -1;
  }
  return G->Mem.ProtAt(Addr);
}

// LKD mode only: whether Addr is a guest address at all, inside LKD's guest window. A host pointer outside it (a null
// pointer, the host heap) has no VMA either, so a "no mapping" answer from GuestProtAt alone cannot tell it from a
// guest page that lost its mapping.
bool GuestAddrInWindow(uint64_t Addr) {
  return Addr < fexdarwin_lkd_window_size();
}

// The first byte of the instruction at Rip that x86 cannot fetch, which an instruction fetch fault reports: Rip, or
// the start of the 4 KiB page that an instruction begun in executable memory runs into. A packer that decrypts pages on
// the fault (THEIA in HELLDIVERS 2) decrypts that page, and loops forever when told Rip instead.
uint64_t FirstUnfetchable(uint64_t Rip) {
  constexpr uint64_t MaxInstruction = 15;
  for (uint64_t Page = Rip & ~uint64_t {0xfff}; Page < Rip + MaxInstruction; Page += 0x1000) {
    const int Prot = GuestProtAt(Page);
    if (Prot < 0 || !(Prot & Linux::PROT_EXEC_)) {
      return Page > Rip ? Page : Rip;
    }
  }
  return Rip;
}

} // namespace

namespace {
constexpr size_t HostAltStackSize = 256 * 1024;

void WriteErr(const char* Buf, size_t Len) {
  while (Len) {
    ssize_t R = ::write(2, Buf, Len);
    if (R <= 0) return;
    Buf += R;
    Len -= R;
  }
}
void Say(const char* Fmt, ...) __attribute__((format(printf, 1, 2)));
void Say(const char* Fmt, ...) {
  char Buf[512];
  va_list Ap;
  va_start(Ap, Fmt);
  int N = vsnprintf(Buf, sizeof Buf, Fmt, Ap);
  va_end(Ap);
  if (N > 0) WriteErr(Buf, std::min<size_t>(N, sizeof Buf - 1));
}

// Whether restarting the guest instruction that holds the faulting host store would apply it twice. FEXCore's RIP
// reconstruction returns the start of the guest instruction, and the translation of `pop m` (8F /0) has already moved RSP
// when it stores: x86 computes a destination address based on RSP after the increment, so FEX commits RSP first. A restart
// then pops the next stack slot and moves RSP twice. The store is retried as it is instead, which finishes the pop.
// ELDEN RING's and Halloween's EAC modules keep a virtual machine's registers in the same host page as its code, and use
// `pop [rbx]` to write them.
bool RestartReplaysPop(FEXCore::Core::InternalThreadState* Thread, uint64_t HostPC) {
  uint64_t Boundary;
  if (G->CTX->IsHostPCAtGuestInstructionBoundary(Thread, HostPC, &Boundary)) {
    return false; // nothing of the guest instruction has run
  }
  const uint64_t Rip = G->CTX->RestoreRIPFromHostPC(Thread, HostPC);
  const uint8_t* Code = reinterpret_cast<const uint8_t*>(FEXCore::G2H(Rip));
  size_t I = 0;
  for (; I < 14; ++I) { // legacy prefixes, at most one REX right before the opcode
    const uint8_t B = Code[I];
    if (B == 0x26 || B == 0x2e || B == 0x36 || B == 0x3e || B == 0x64 || B == 0x65 || B == 0x66 || B == 0x67 || B == 0xf0 ||
        B == 0xf2 || B == 0xf3) {
      continue;
    }
    if ((B & 0xf0) == 0x40) {
      ++I;
    }
    break;
  }
  return I < 14 && Code[I] == 0x8f && ((Code[I + 1] >> 3) & 7) == 0;
}
} // namespace

void DarwinSignalDelegator::Install() {
  struct sigaction Sa {};
  Sa.sa_sigaction = &DarwinSignalDelegator::Handler;
  sigemptyset(&Sa.sa_mask);
  // SA_NODEFER is not set: a handler does not take its own signal again. macOS then replays a fault of that signal
  // inside the handler forever, so HandleFault lets SIGBUS through where its own stores may fault. SA_ONSTACK keeps the
  // handler off the (possibly overflowed) guest-thread stack.
  Sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  for (int S : {SIGSEGV, SIGBUS, SIGILL, SIGTRAP, SIGFPE}) {
    if (sigaction(S, &Sa, nullptr) != 0) {
      fprintf(stderr, "[fexdarwin] sigaction(%d) failed: %s\n", S, strerror(errno));
    }
  }
}

void DarwinSignalDelegator::RegisterThread(GuestThread* T) {
  CurrentGuestThread = T;
  T->HostAltStackSize = HostAltStackSize;
  T->HostAltStack = ::mmap(nullptr, HostAltStackSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (T->HostAltStack == MAP_FAILED) {
    // No host memory left: the handlers then run on the thread's own stack.
    T->HostAltStack = nullptr;
    fprintf(stderr, "[fexdarwin] no host memory for the signal stack of tid %d\n", T->Tid);
    return;
  }
  stack_t Ss {};
  Ss.ss_sp = T->HostAltStack;
  Ss.ss_size = HostAltStackSize;
  Ss.ss_flags = 0;
  if (sigaltstack(&Ss, nullptr) != 0) {
    fprintf(stderr, "[fexdarwin] sigaltstack failed: %s\n", strerror(errno));
  }
}

void DarwinSignalDelegator::UnregisterThread(GuestThread* T) {
  // macOS wants ss_size >= MINSIGSTKSZ even with SS_DISABLE (ENOMEM otherwise). With a zero size the call failed and the
  // stack stayed registered while the munmap below took its memory away: the next signal of this thread (a kick racing
  // its exit, a fault) could not get its frame written, and the kernel ended the whole process with SIGILL, without
  // running any handler. A stack that cannot be disabled (the thread is running on it) is kept mapped.
  stack_t Ss {};
  Ss.ss_sp = T->HostAltStack;
  Ss.ss_size = T->HostAltStack ? T->HostAltStackSize : MINSIGSTKSZ;
  Ss.ss_flags = SS_DISABLE;
  const bool Disabled = sigaltstack(&Ss, nullptr) == 0;
  if (T->HostAltStack && Disabled) {
    ::munmap(T->HostAltStack, T->HostAltStackSize);
  }
  T->HostAltStack = nullptr;
  CurrentGuestThread = nullptr;
}

void DarwinSignalDelegator::SpillSRA(FEXCore::Core::InternalThreadState* Thread, ucontext_t* Uc, uint32_t IgnoreMask) {
  auto& State = Thread->CurrentFrame->State;
  State.rip = G->CTX->RestoreRIPFromHostPC(Thread, DarwinCtx::GetPc(Uc));
  for (size_t i = 0; i < Config.SRAGPRCount; i++) {
    const uint8_t Idx = Config.SRAGPRMapping[i];
    if (IgnoreMask & (1U << Idx)) {
      continue; // already spilled
    }
    State.gregs[i] = DarwinCtx::GetReg(Uc, Idx);
  }
  const bool SupportsAVX = G->Features.SupportsAVX();
  const bool SupportsSVE256 = G->Features.SupportsSVE256();
  for (size_t i = 0; i < Config.SRAFPRCount; i++) {
    __uint128_t Fpr = DarwinCtx::GetFpr(Uc, Config.SRAFPRMapping[i]);
    if (SupportsAVX && SupportsSVE256) {
      memcpy(&State.xmm.avx.data[i][0], &Fpr, sizeof(Fpr));
    } else {
      memcpy(&State.xmm.sse.data[i][0], &Fpr, sizeof(Fpr));
    }
  }
  const uint32_t EFlags = G->CTX->ReconstructCompactedEFLAGS(Thread, true, DarwinCtx::GPRs(Uc), DarwinCtx::GetPState(Uc));
  G->CTX->SetFlagsFromCompactedEFLAGS(Thread, EFlags);
}

void DarwinSignalDelegator::InvalidateGuestCodeRange(FEXCore::Core::InternalThreadState* CallingThread, uint64_t Start, uint64_t Len,
                                                     FEXCore::Context::CodeRangeInvalidationFn After) {
  InvalidateGuestCodeRanges(CallingThread, {&Start, 1}, Len, [&] {
    if (After) {
      After(Start, Len);
    }
  });
}

void DarwinSignalDelegator::InvalidateGuestCodeRanges(FEXCore::Core::InternalThreadState* CallingThread, std::span<const uint64_t> Starts,
                                                      uint64_t Len, const std::function<void()>& After) {
  for (const uint64_t Start : Starts) {
    CodeEvents::Note(4, 0, Start, Len);
    // Before any lock: a compilation that runs now must not record its bytes for ReviveTranslations.
    FEXCore::Context::CodeInvalidations.Note(Start, Len);
  }
  std::lock_guard<std::mutex> ThreadsLk(G->ThreadsLock);
  auto Lk = FEXCore::GuardSignalDeferringSectionWithFallback(G->CTX->GetCodeInvalidationMutex(), CallingThread);
  for (const uint64_t Start : Starts) {
    G->CTX->InvalidateCodeBuffersCodeRange(Start, Len);
    for (GuestThread* T : G->Threads) {
      G->CTX->InvalidateThreadCachedCodeRange(T->State, Start, Len);
    }
  }
  if (After) {
    After();
  }
}

bool DarwinSignalDelegator::RedirectFromJit(GuestThread* T, ucontext_t* Uc, uint64_t Target) {
  auto* Th = T->State;
  auto* Frame = Th->CurrentFrame;
  if (!G->CTX->IsAddressInCodeBuffer(Th, DarwinCtx::GetPc(Uc))) {
    return false; // dispatcher or host C++: the guest state is not in the host registers
  }
  if (Frame->State.DeferredSignalRefCount.Load() != 0 || Frame->InSyscallInfo != 0) {
    return false;
  }
  // Only at the entry of a translated block. Anywhere else the translation of an x86 instruction may be half done (a
  // register already written, flags not yet), and FEX's RIP reconstruction ("as close as FEX can get") would restart the
  // instruction after the handler and apply it twice. And at an instruction boundary inside a block, FEX's register cache
  // may still hold values it writes back only at the block's end: the upper halves of AVX registers (no SVE256 here)
  // went back to older values when the thread restarted from the context, which crashed Steam's web helper (Chromium
  // suspends its threads to sample them; Skia's clamped indices kept float upper halves and gathered far out of bounds).
  // Upstream FEX also interrupts only at block entries. The caller retries until the thread is at one (the kick retry
  // thread resends the host signal every millisecond).
  uint64_t BoundaryRip;
  if (!G->CTX->IsHostPCAtGuestBlockEntry(Th, DarwinCtx::GetPc(Uc), &BoundaryRip)) {
    static std::atomic<uint64_t> Reported {0};
    const uint64_t N = FEXCore::Context::BlockEntryRejects.load(std::memory_order_relaxed);
    if (N && (N & (N - 1)) == 0 && Reported.exchange(N) != N) {
      Say("[fexdarwin] restart: %llu redirects refused mid-block at a guest address that also starts a block, pid %d\n",
          (unsigned long long)N, (int)getpid());
    }
    return false;
  }
  SpillSRA(Th, Uc, 0);
  Frame->State.rip = BoundaryRip;
  // The interrupted block is abandoned: restart from the dispatcher's own stack position, like a synchronous fault.
  DarwinCtx::SetSp(Uc, Frame->ReturningStackLocation);
  DarwinCtx::SetReg(Uc, 0, reinterpret_cast<uint64_t>(T));
  DarwinCtx::SetPc(Uc, Target);
  return true;
}

void DarwinSignalDelegator::Handler(int Sig, siginfo_t* Info, void* Uctx) {
  // LKD's fault-safe user copies run on guest threads and on host-only threads: let LKD recover its own faults first
  // (contract of lkd_fault_try_recover in lkd.h; our handler is installed after lkd_init).
  if ((Sig == SIGSEGV || Sig == SIGBUS) && LkdEnabled() && lkd_fault_try_recover(Uctx)) {
    return;
  }
  auto* Self = G->Signals.get();
  auto* Uc = static_cast<ucontext_t*>(Uctx);
  GuestThread* T = CurrentGuestThread;
  if (!T) {
    Say("[fexdarwin] fatal: signal %d at pc=%#llx addr=%p on a thread that is not a guest thread\n", Sig,
        (unsigned long long)DarwinCtx::GetPc(Uc), Info->si_addr);
    CrashReport::Host(Uc, reinterpret_cast<uint64_t>(Info->si_addr), nullptr);
    _exit(128 + Sig);
  }
  if (!Self->HandleFault(T, Sig, Info, Uc)) {
    Self->Crash(T, Sig, Info, Uc, "unhandled fault");
  }
}

bool DarwinSignalDelegator::HandleSmcWrite(GuestThread* T, int Sig, siginfo_t* Info, ucontext_t* Uc) {
  const uint64_t Fault = FEXCore::H2G(Info->si_addr);
  auto* Th = T->State;
  uint64_t PageBase;
  if (LkdEnabled()) {
    // Any fault status: macOS reports a store to a non-resident read-only page as a translation fault (MESURE), so the
    // filter is "data abort with WnR set" (request mm-5).
    const uint32_t Esr = DarwinCtx::GetEsr(Uc);
    const uint32_t Ec = Esr >> 26;
    if (!((Ec == 0x24 || Ec == 0x25) && ((Esr >> 6) & 1))) return false;
    // mm drops the translations of the host page through ops->invalidate_code, restores the write permission and tells
    // us to retry the store.
    HitchLog::Scope Timed(HitchLog::Kind::SmcFault);
    HitchLog::NoteSmcPage(Fault);
    CodeEvents::Note(5, DarwinCtx::GetPc(Uc), Fault, 1);
    PageBase = Fault & ~(FEXCore::Utils::FEX_HOST_PAGE_SIZE - 1);
    // A page whose code keeps being rewritten leaves write tracking (CodeValidation.h): translations made from now on
    // check their bytes, and this invalidation drops the ones made before the mark. LKD's own invalidation below is not
    // enough: another thread may have unwatched the page in between, and a translation that started before the mark
    // may end after it without watching the page.
    if (fexdarwin_lkd_code_watched(Fault) && CodeValidation::NoteWriteFault(PageBase)) {
      CodeEvents::Note(7, 0, PageBase, FEXCore::Utils::FEX_HOST_PAGE_SIZE);
      InvalidateGuestCodeRange(Th, PageBase, FEXCore::Utils::FEX_HOST_PAGE_SIZE);
      if (HitchLog::Enabled() || G->Opt.TraceSignals) {
        Say("[fexdarwin] pid %d: host page %#llx keeps being rewritten while its code runs; its translations now check their bytes\n",
            static_cast<int>(getpid()), (unsigned long long)PageBase);
      }
    }
    if (fexdarwin_lkd_code_write_fault(Fault) != 1) return false;
  } else {
    if (!G->Mem.IsSmcPage(Fault)) {
      return false;
    }
    PageBase = GuestMemory::RoundDown(Fault);
    // Invalidate every translation that came from this host page, then make the page writable again while the locks are
    // held (same order as ThreadManager::InvalidateGuestCodeRange with its callback in FEX/Linux).
    InvalidateGuestCodeRange(Th, PageBase, GuestMemory::PageSize, [&](uint64_t Start, uint64_t Len) { G->Mem.ClearSmcPages(Start, Len); });
  }
  if (G->Opt.TraceSignals) {
    Say("[fexdarwin] SMC write fault at %#llx (page %#llx), translations dropped\n", (unsigned long long)Fault, (unsigned long long)PageBase);
  }

  auto* CTX = G->CTX.get();
  const uint64_t PC = DarwinCtx::GetPc(Uc);
  // Only a store into the running block's own code restarts it. A restart rebuilds the guest state from the static
  // registers and the context at an instruction boundary inside the block, where the register cache may still hold values
  // it writes back at the block's end (flags, AVX upper halves): they are lost. It used to follow any store to the same
  // 16 KiB host page as the block, which V8 does all the time (its compiled code is packed, and patched next to code that
  // runs): Steam's web helper renderers then ran on corrupted registers. The store's cache lines (a store is at most 64
  // bytes; it may straddle two) are what is checked.
  const uint64_t WriteLines = Fault & ~uint64_t {63};
  if (CTX->IsAddressInCodeBuffer(Th, PC) && !CTX->IsCurrentBlockSingleInst(Th) && CTX->IsAddressInCurrentBlock(Th, WriteLines, 128)) {
    // The write may have changed the code of the block that is running right now. Rebuild the guest state and restart at
    // the faulting instruction as a one-instruction block so the change takes effect immediately.
    if (RestartReplaysPop(Th, PC)) {
      return true;
    }
    if (getenv("FEXDARWIN_FAULT_DUMP")) {
      static int N = 0;
      if (N++ < 200) Say("[fexdarwin] restart: smc write %#llx into the running block, pid %d\n", (unsigned long long)Fault, (int)getpid());
    }
    SpillSRA(Th, Uc, Th->CurrentFrame->InSyscallInfo & 0xFFFF);
    DarwinCtx::SetPc(Uc, Config.AbsoluteLoopTopAddressFillSRA);
    DarwinCtx::SetReg(Uc, 1, 1); // ENTRY_FILL_SRA_SINGLE_INST_REG (TMP2 = x1): force a single step
  }
  return true;
}

// A guarded host page (LKD mm, mm_page_guarded) is PROT_NONE on the host because some of its 4 KiB guest pages are
// PROT_NONE next to accessible ones. A fault in one decides per 4 KiB: forbidden accesses stay guest page faults (the
// caller delivers them), allowed ones go through. The page is never opened for the accessing thread, because an open
// host page is open for every thread: another one would read the 4 KiB pieces the guest forbids (a packer's encrypted
// code) without the fault the packer waits for, and jump to its ciphertext. A load of translated code is read from the
// file of the page or through an alias of the host page (GuardAlias), a store of translated code is stored through the
// alias (DecodeGuardedStore), and the decoder reads the code through views (DarwinSyscallHandler::GuardedCodeViews).
// What it cannot decode (an atomic, a store of one vector lane) opens the page as before: a load for ONE guest
// instruction (the guest restarts at that instruction with the trap flag, which FEX turns into a single step, and the
// trap closes the page again, EndGuardStep), a store until its protection changes.
namespace {
// Whether the host page of a guest address allows the access right now.
bool HostAllows(uint64_t GuestAddr, bool Write) {
  mach_vm_address_t A = reinterpret_cast<uint64_t>(FEXCore::G2H(GuestAddr));
  const mach_vm_address_t Want = A;
  mach_vm_size_t Sz = 0;
  vm_region_basic_info_data_64_t Inf;
  mach_msg_type_number_t C = VM_REGION_BASIC_INFO_COUNT_64;
  mach_port_t O;
  if (mach_vm_region(mach_task_self(), &A, &Sz, VM_REGION_BASIC_INFO_64, reinterpret_cast<vm_region_info_t>(&Inf), &C, &O) != KERN_SUCCESS ||
      A > Want) {
    return false;
  }
  return (Inf.protection & (Write ? VM_PROT_WRITE : VM_PROT_READ)) != 0;
}

// The load of translated code that faulted on an open guarded page, run here instead of single-stepping its guest
// instruction: a step costs a restart, a one-instruction compilation and a trap, which made the switch tables THEIA's
// interpreter loops read from code pages (THE FINALS) so slow that the game missed its anti-cheat deadline. Handles the
// loads FEX emits (LDR/LDUR/LDAPUR/LDAR/LDAPR, register offset, pre- and post-index, LDP/LDNP; integer and FP/SIMD
// registers) when the access stays in the 4 KiB guest page that faulted, which the caller found readable; anything else
// is stepped.
struct GuardedLoad {
  GuardedLoadStub::Load L;
  uint32_t Insn;       // as FEX emitted it (GuardedLoadPatch::InstructionAt)
  uint64_t Addr;       // host address of the first element
  int Wb = -1;         // base register of a pre- or post-indexed load, which gets WbValue
  uint64_t WbValue = 0;
};

bool DecodeGuardedLoad(ucontext_t* Uc, uint64_t FaultHost, GuardedLoad& D) {
  D.Insn = GuardedLoadPatch::InstructionAt(DarwinCtx::GetPc(Uc)); // the original load of a patched site
  if (!GuardedLoadStub::DecodeLoad(D.Insn, D.L)) return false;
  const auto& L = D.L;
  const uint64_t* X = DarwinCtx::GPRs(Uc);
  const uint64_t Base = X[L.Rn]; // 31 is SP as a base register
  const uint64_t Offset = static_cast<uint64_t>(L.Offset);
  switch (L.Form) {
  case GuardedLoadStub::Load::RegOff: {
    uint64_t Off = L.Rm == 31 ? 0 : X[L.Rm]; // XZR
    if (L.Option == 2) Off = static_cast<uint32_t>(Off);
    else if (L.Option == 6) Off = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(Off)));
    D.Addr = Base + (Off << L.Shift);
    break;
  }
  case GuardedLoadStub::Load::PostIndex:
  case GuardedLoadStub::Load::PairPostIndex: D.Addr = Base; break;
  default: D.Addr = Base + Offset; break;
  }
  D.Wb = -1;
  if (L.Form == GuardedLoadStub::Load::PreIndex || L.Form == GuardedLoadStub::Load::PostIndex ||
      L.Form == GuardedLoadStub::Load::PairPreIndex || L.Form == GuardedLoadStub::Load::PairPostIndex) {
    D.Wb = static_cast<int>(L.Rn);
    D.WbValue = Base + Offset;
  }
  // The whole access in the 4 KiB guest page that faulted.
  return (D.Addr & ~0xfffull) == (FaultHost & ~0xfffull) &&
         ((D.Addr + L.Bytes() - 1) & ~0xfffull) == (FaultHost & ~0xfffull);
}

// Writes the loaded bytes to the destination registers and moves past the load.
void ApplyGuardedLoad(ucontext_t* Uc, const GuardedLoad& D, const uint8_t* Bytes) {
  uint64_t* X = DarwinCtx::GPRs(Uc);
  const auto& L = D.L;
  const unsigned N = 1u << L.Size;
  auto Put = [&](const uint8_t* Src, unsigned Dest) {
    if (L.Vec) {
      __uint128_t V = 0;
      memcpy(&V, Src, N);
      DarwinCtx::Fprs(Uc)[Dest] = V;
      return;
    }
    uint64_t V = 0;
    memcpy(&V, Src, N);
    if (L.Sign) {
      const unsigned Bits = 8 * N;
      const int64_t S = static_cast<int64_t>(V << (64 - Bits)) >> (64 - Bits);
      V = L.Sign == 32 ? static_cast<uint32_t>(S) : static_cast<uint64_t>(S);
    }
    if (Dest != 31) X[Dest] = V;
  };
  if (L.Form == GuardedLoadStub::Load::Single) {
    // LD1R: the element in every lane of the 64 or 128 bits, the rest zero; LD1: the element in its lane, the rest kept.
    __uint128_t V = DarwinCtx::Fprs(Uc)[L.Rt];
    uint8_t* B = reinterpret_cast<uint8_t*>(&V);
    if (L.Replicate) {
      V = 0;
      for (unsigned Off = 0; Off < (L.Q ? 16u : 8u); Off += N) memcpy(B + Off, Bytes, N);
    } else {
      memcpy(B + L.Lane * N, Bytes, N);
    }
    DarwinCtx::Fprs(Uc)[L.Rt] = V;
  } else {
    Put(Bytes, L.Rt);
    if (L.IsPair()) Put(Bytes + N, L.Rt2);
  }
  if (D.Wb == 31) DarwinCtx::SetSp(Uc, D.WbValue);
  else if (D.Wb >= 0) X[D.Wb] = D.WbValue;
  DarwinCtx::SetPc(Uc, DarwinCtx::GetPc(Uc) + 4);
}

// The store of translated code that faulted on a guarded host page, run here through an alias of the page (GuardAlias)
// instead of opening the page. Handles the stores FEX emits (GuardedStore::DecodeStore) when the access stays in the
// 4 KiB guest page that faulted; anything else opens the page as before.
struct GuardedStoreOp {
  GuardedStore::Store S;
  uint64_t Addr;    // host address of the first element
  int Wb = -1;      // base register of a pre- or post-indexed store, which gets WbValue
  uint64_t WbValue = 0;
};

bool DecodeGuardedStore(ucontext_t* Uc, uint64_t FaultHost, GuardedStoreOp& D) {
  const uint32_t Insn = *reinterpret_cast<const uint32_t*>(DarwinCtx::GetPc(Uc));
  if (!GuardedStore::DecodeStore(Insn, D.S)) return false;
  const auto& S = D.S;
  const uint64_t* X = DarwinCtx::GPRs(Uc);
  const uint64_t Base = X[S.Rn]; // 31 is SP as a base register
  const uint64_t Offset = static_cast<uint64_t>(S.Offset);
  switch (S.Form) {
  case GuardedStore::Store::RegOff: {
    uint64_t Off = S.Rm == 31 ? 0 : X[S.Rm]; // XZR
    if (S.Option == 2) Off = static_cast<uint32_t>(Off);
    else if (S.Option == 6) Off = static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(Off)));
    D.Addr = Base + (Off << S.Shift);
    break;
  }
  case GuardedStore::Store::Release: D.Addr = Base; break;
  case GuardedStore::Store::PostIndex:
  case GuardedStore::Store::PairPostIndex: D.Addr = Base; break;
  default: D.Addr = Base + Offset; break;
  }
  D.Wb = -1;
  if (S.Form == GuardedStore::Store::PreIndex || S.Form == GuardedStore::Store::PostIndex ||
      S.Form == GuardedStore::Store::PairPreIndex || S.Form == GuardedStore::Store::PairPostIndex) {
    D.Wb = static_cast<int>(S.Rn);
    D.WbValue = Base + Offset;
  }
  return (D.Addr & ~0xfffull) == (FaultHost & ~0xfffull) &&
         ((D.Addr + S.Bytes() - 1) & ~0xfffull) == (FaultHost & ~0xfffull);
}

// Stores the registers to Dst, the alias of D.Addr, and moves past the store.
void ApplyGuardedStore(ucontext_t* Uc, const GuardedStoreOp& D, uint8_t* Dst) {
  const uint64_t* X = DarwinCtx::GPRs(Uc);
  const auto& S = D.S;
  const unsigned N = 1u << S.Size;
  uint8_t Data[32];
  auto Get = [&](unsigned Reg, uint8_t* Out) {
    if (S.Vec) {
      const __uint128_t V = DarwinCtx::Fprs(Uc)[Reg];
      memcpy(Out, &V, N);
    } else {
      const uint64_t V = Reg == 31 ? 0 : X[Reg]; // XZR
      memcpy(Out, &V, N);
    }
  };
  Get(S.Rt, Data);
  if (S.IsPair()) Get(S.Rt2, Data + N);
  const unsigned Elements = S.IsPair() ? 2 : 1;
  if (S.IsRelease()) __atomic_thread_fence(__ATOMIC_RELEASE);
  for (unsigned E = 0; E < Elements; E++) {
    uint8_t* To = Dst + E * N;
    const uint8_t* From = Data + E * N;
    switch (N) { // one access of the element's width, as the guest's store is
    case 1: __atomic_store_n(To, *From, __ATOMIC_RELAXED); break;
    case 2: __atomic_store_n(reinterpret_cast<uint16_t*>(To), *reinterpret_cast<const uint16_t*>(From), __ATOMIC_RELAXED); break;
    case 4: __atomic_store_n(reinterpret_cast<uint32_t*>(To), *reinterpret_cast<const uint32_t*>(From), __ATOMIC_RELAXED); break;
    case 8: __atomic_store_n(reinterpret_cast<uint64_t*>(To), *reinterpret_cast<const uint64_t*>(From), __ATOMIC_RELAXED); break;
    default: memcpy(To, From, N); break;
    }
  }
  if (D.Wb == 31) DarwinCtx::SetSp(Uc, D.WbValue);
  else if (D.Wb >= 0) DarwinCtx::GPRs(Uc)[D.Wb] = D.WbValue;
  DarwinCtx::SetPc(Uc, DarwinCtx::GetPc(Uc) + 4);
}
} // namespace

bool DarwinSignalDelegator::ResolveGuardedFault(GuestThread* T, ucontext_t* Uc, uint64_t Addr, bool Write, bool InJit) {
  if (getenv("FEXDARWIN_FAULT_DUMP")) {
    static int N = 0;
    if (N++ < 100) Say("[fexdarwin] guarded: %s %#llx in jit %d pid %d\n", Write ? "store" : "load", (unsigned long long)Addr, (int)InJit,
                       (int)getpid());
  }
  // A load of translated code reads the guarded page's file instead of opening the page: no protection change at all.
  GuardedLoad D {};
  const bool Decoded = InJit && !Write && DecodeGuardedLoad(Uc, reinterpret_cast<uint64_t>(FEXCore::G2H(Addr)), D);
  uint8_t Bytes[32];
  const uint64_t LoadAddr = Decoded ? FEXCore::H2G(reinterpret_cast<void*>(D.Addr)) : 0;
  if (Decoded) {
    const int Read = fexdarwin_lkd_guard_read(LoadAddr, Bytes, D.L.Bytes());
    if (Read == 1) {
      GuardedLoadPatch::NoteFileRead(DarwinCtx::GetPc(Uc), D.Insn, LoadAddr);
      ApplyGuardedLoad(Uc, D, Bytes);
      return true;
    }
    if (Read == 0) {
      // A guarded page the guest allows that has no file view (a private piece): read it through an alias of the host
      // page instead of opening it, which would let every other thread read the pieces the guest forbids.
      const void* Alias[4];
      const uint64_t* Gen;
      uint64_t GenNow;
      constexpr uint64_t HostPageSize = FEXCore::Utils::FEX_HOST_PAGE_SIZE;
      if (fexdarwin_lkd_guard_aliases(LoadAddr, Alias, &Gen, &GenNow) == 1) {
        if (const uint8_t* Mem = GuardAlias::Map(1, LoadAddr & ~(HostPageSize - 1))) {
          memcpy(Bytes, Mem + (LoadAddr & (HostPageSize - 1)), D.L.Bytes());
          ApplyGuardedLoad(Uc, D, Bytes);
          return true;
        }
      }
    }
  }
  if (InJit && Write) {
    // A store of translated code to an allowed piece of a guarded page: through an alias of the host page, which stays
    // closed for the other threads (their loads of the pieces the guest forbids must fault).
    GuardedStoreOp St {};
    if (DecodeGuardedStore(Uc, reinterpret_cast<uint64_t>(FEXCore::G2H(Addr)), St)) {
      const uint64_t StoreAddr = FEXCore::H2G(reinterpret_cast<void*>(St.Addr));
      constexpr uint64_t HostPageSize = FEXCore::Utils::FEX_HOST_PAGE_SIZE;
      if (fexdarwin_lkd_guard_store(StoreAddr) == 1) {
        CodeEvents::Note(6, 0, StoreAddr, 1);
        if (uint8_t* Mem = GuardAlias::Map(1, StoreAddr & ~(HostPageSize - 1))) {
          ApplyGuardedStore(Uc, St, Mem + (StoreAddr & (HostPageSize - 1)));
          fexdarwin_lkd_guard_store(StoreAddr); // a thread that translated the page meanwhile: drop it again
          return true;
        }
      }
    }
  }
  uint64_t Page = 0;
  const int R = fexdarwin_lkd_guard_fault(Addr, Write, &Page);
  if (R == 0) {
    // Not a guarded page. The fault can still have outlived its cause: another thread (THEIA decrypting a page,
    // NtProtectVirtualMemory) changed the page's protection between the access and this handler, and the guest map
    // already allows the access while the host page is not updated yet (or was just updated). The guest map is the
    // truth: retry the access, giving the other thread a moment to finish its host protection change. A page that
    // keeps faulting while the guest allows it is the guest's own fault after all (RaceCount bounds the retries).
    // An episode is the faults of one page with less than RaceGapNs between them; it gives up after RaceMaxNs.
    constexpr uint64_t RaceGapNs = 5'000'000, RaceMaxNs = 20'000'000;
    const int GProt = GuestProtAt(Addr);
    const bool GuestAllows = GProt >= 0 && (GProt & (Write ? PROT_WRITE : PROT_READ));
    if (GuestAllows) {
      const uint64_t Page0 = Addr & ~0xfffull;
      const uint64_t Now = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      if (T->RaceAddr != Page0 || Now - T->RaceLast > RaceGapNs) {
        T->RaceAddr = Page0;
        T->RaceStart = Now;
        T->RaceCount = 0;
      }
      T->RaceLast = Now;
      if (Now - T->RaceStart < RaceMaxNs) {
        if (++T->RaceCount > 4 && !HostAllows(Addr, Write)) usleep(20);
        return true;
      }
      T->RaceAddr = 0;
    }
  }
  if (R != 1) return false;
  if (Write || !InJit) {
    return true; // retry the host instruction
  }
  // The page is open now: run the load here and close it again, or step its guest instruction.
  if (Decoded) {
    // Another thread can close the page again between the open above and this copy. The handler runs with its own
    // signal blocked (no SA_NODEFER, see Install()), and macOS replays a fault that arrives blocked until someone
    // reopens the page: the thread spins at 100 % without ever getting here again. Let the fault signals through for
    // the copy, as step 3 of HandleFault does for its emulated access. The nested fault is host code touching a
    // guarded page, so step 6 of HandleFault opens the page once more and the copy completes. The copy depends on
    // step 6: if step 6 ever misses this nested fault, the race turns into an unhandled fault here.
    sigset_t Faults, Blocked;
    sigemptyset(&Faults);
    sigaddset(&Faults, SIGBUS);
    sigaddset(&Faults, SIGSEGV);
    pthread_sigmask(SIG_UNBLOCK, &Faults, &Blocked);
    memcpy(Bytes, reinterpret_cast<const void*>(D.Addr), D.L.Bytes());
    pthread_sigmask(SIG_SETMASK, &Blocked, nullptr);
    fexdarwin_lkd_guard_close(Page);
    ApplyGuardedLoad(Uc, D, Bytes);
    return true;
  }
  return BeginGuardStep(T, Uc, Page);
}

bool DarwinSignalDelegator::BeginGuardStep(GuestThread* T, ucontext_t* Uc, uint64_t Page) {
  auto* Th = T->State;
  auto* Frame = Th->CurrentFrame;
  auto& TF = Frame->State.flags[FEXCore::X86State::RFLAG_TF_RAW_LOC];
  if (Frame->InSyscallInfo != 0 || Frame->State.DeferredSignalRefCount.Load() != 0 || (TF && !T->GuardStepping)) {
    // Cannot step now (inside an inline system call, signals deferred, or the guest is single-stepping itself): the page
    // stays open until the next system call ends.
    return true;
  }
  if (!T->GuardStepping) {
    T->GuardStepping = true;
    T->GuardN = 0;
  }
  bool Known = false;
  for (int I = 0; I < T->GuardN; I++) Known |= T->GuardPages[I] == Page;
  if (!Known && T->GuardN < 4) T->GuardPages[T->GuardN++] = Page;
  if (getenv("FEXDARWIN_FAULT_DUMP")) {
    uint64_t R;
    static int N = 0;
    if (N++ < 200) Say("[fexdarwin] restart: guard step pid %d at block entry %d\n", (int)getpid(),
                       (int)G->CTX->IsHostPCAtGuestBlockEntry(Th, DarwinCtx::GetPc(Uc), &R));
  }
  SpillSRA(Th, Uc, Frame->InSyscallInfo & 0xFFFF);
  TF = 1; // trap flag set, blocked for one instruction: that instruction runs, the next one raises #DB
  DarwinCtx::SetSp(Uc, Frame->ReturningStackLocation);
  DarwinCtx::SetPc(Uc, reinterpret_cast<uint64_t>(&fexdarwin_kick_trampoline));
  DarwinCtx::SetReg(Uc, 0, reinterpret_cast<uint64_t>(T));
  DarwinCtx::SetReg(Uc, 28, reinterpret_cast<uint64_t>(Frame));
  return true;
}

void CancelGuardStep(GuestThread* T) {
  if (!T->GuardStepping) return;
  for (int I = 0; I < T->GuardN; I++) fexdarwin_lkd_guard_close(T->GuardPages[I]);
  // and the pages the translator opened to compile the stepped instruction (DarwinSyscallHandler::PostCompile)
  fexdarwin_lkd_guard_close_all();
  T->GuardN = 0;
  T->GuardStepping = false;
  // BeginGuardStep only steps a thread whose trap flag is clear
  T->State->CurrentFrame->State.flags[FEXCore::X86State::RFLAG_TF_RAW_LOC] = 0;
}

void DarwinSignalDelegator::EndGuardStep(GuestThread* T, ucontext_t* Uc) {
  auto* Frame = T->State->CurrentFrame;
  CancelGuardStep(T);
  Frame->SynchronousFaultData.FaultToTopAndGeneratedException = false;
  Frame->InSyscallInfo = 0;
  DarwinCtx::SetSp(Uc, Frame->ReturningStackLocation);
  DarwinCtx::SetPc(Uc, reinterpret_cast<uint64_t>(&fexdarwin_kick_trampoline));
  DarwinCtx::SetReg(Uc, 0, reinterpret_cast<uint64_t>(T));
  DarwinCtx::SetReg(Uc, 28, reinterpret_cast<uint64_t>(Frame));
}

// Faults that belong to the guest program: memory accesses from translated code that the guest's own memory map forbids,
// and the exceptions FEX raises itself (ud2, int3, hlt, ...) through the dispatcher stubs.
bool DarwinSignalDelegator::HandleGuestFault(GuestThread* T, int Sig, siginfo_t* Info, ucontext_t* Uc) {
  auto* Th = T->State;
  auto* Frame = Th->CurrentFrame;
  const uint64_t PC = DarwinCtx::GetPc(Uc);
  const bool InDispatcher = PC >= Config.DispatcherBegin && PC < Config.DispatcherEnd;
  GuestFault F {};

  if (InDispatcher && Frame->SynchronousFaultData.FaultToTopAndGeneratedException) {
    // Break op: FEX stored the reason in the frame and spilled the guest registers before the host exception instruction.
    const auto& D = Frame->SynchronousFaultData;
    if (T->GuardStepping && D.TrapNo == Linux::TRAP_DB) {
      // The one instruction that read a guarded page has run (BeginGuardStep): the single-step trap is ours.
      EndGuardStep(T, Uc);
      return true;
    }
    F.Signal = D.Signal; // Core::FAULT_* are the host numbers of SIGSEGV, SIGILL and SIGTRAP, which equal the Linux ones
    F.SiCode = D.si_code;
    F.TrapNo = D.TrapNo;
    F.Err = D.err_code;
    F.Addr = (D.TrapNo == Linux::TRAP_PF) ? Frame->State.rip : Frame->State.rip;
    if (D.TrapNo == Linux::TRAP_PF && (D.err_code & Linux::PF_INSTR)) {
      F.Addr = FirstUnfetchable(Frame->State.rip);
      // FEX reports every instruction fetch fault as a protection fault. Linux distinguishes: an unmapped target is
      // SEGV_MAPERR with the present bit clear (error code 0x14), a mapped non-executable one SEGV_ACCERR with 0x15.
      if (GuestProtAt(F.Addr) < 0) {
        F.SiCode = Linux::SEGV_MAPERR_;
        F.Err &= ~static_cast<uint64_t>(Linux::PF_PROT);
      } else {
        F.SiCode = Linux::SEGV_ACCERR_;
        F.Err |= Linux::PF_PROT;
      }
    }
    return DeliverGuestSignal(T, Uc, F, true);
  }

  if ((Sig == SIGSEGV || Sig == SIGBUS) && G->CTX->IsAddressInCodeBuffer(Th, PC)) {
    const uint64_t Addr = FEXCore::H2G(Info->si_addr);
    const int Prot = GuestProtAt(Addr);
    const uint32_t Esr = DarwinCtx::GetEsr(Uc);
    const bool Write = (Esr >> 6) & 1; // WnR of a data abort syndrome
    if (LkdEnabled() && ResolveGuardedFault(T, Uc, Addr, Write, true)) return true;
    F.Signal = Linux::L_SIGSEGV;
    F.SiCode = Prot < 0 ? Linux::SEGV_MAPERR_ : Linux::SEGV_ACCERR_;
    F.Addr = Addr;
    F.TrapNo = Linux::TRAP_PF;
    F.Err = Linux::PF_USER | (Prot >= 0 ? Linux::PF_PROT : 0) | (Write ? Linux::PF_WRITE : 0);
    return DeliverGuestSignal(T, Uc, F, false);
  }
  return false;
}

bool DarwinSignalDelegator::HandleFault(GuestThread* T, int Sig, siginfo_t* Info, ucontext_t* Uc) {
  auto* Th = T->State;
  const uint64_t PC = DarwinCtx::GetPc(Uc);
  const uint64_t Addr = reinterpret_cast<uint64_t>(Info->si_addr);

  if (Sig == SIGSEGV || Sig == SIGBUS) {
    // 0. A stub of a load that reads a guarded page through its file (GuardedLoadPatch.h): the original load at its end
    //    is handled from its own site, any other fault there puts the load back.
    if (GuardedLoadPatch::OnFault(Uc)) {
      return true;
    }

    // 1. The JIT output buffer has a guard page. Running into it means the block needs a bigger buffer: restart the
    //    compilation through the saved jump buffer (same as the Linux frontend).
    if (Th->JITGuardPage && Addr >= Th->JITGuardPage && Addr < Th->JITGuardPage + FEXCore::Utils::FEX_HOST_PAGE_SIZE) {
      FEXCore::UncheckedLongJump::ManuallyLoadJumpBuf(Th->RestartJump, Th->JITGuardOverflowArgument, DarwinCtx::GPRs(Uc),
                                                      DarwinCtx::Fprs(Uc), reinterpret_cast<uint64_t*>(&DarwinCtx::SS(Uc).__pc));
      return true;
    }

    // 2. The call-ret shadow stack is bracketed by guard pages. Reset it, as FEX does on Linux.
    {
      const uint64_t Base = reinterpret_cast<uint64_t>(Th->CallRetStackBase);
      const uint64_t AllocBase = Base - FEXCore::Utils::FEX_HOST_PAGE_SIZE;
      const uint64_t AllocEnd = Base + FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE + FEXCore::Utils::FEX_HOST_PAGE_SIZE;
      if (Base && Addr >= AllocBase && Addr < AllocEnd) {
        DarwinCtx::SetReg(Uc, 25, Base + FEXCore::Core::InternalThreadState::CALLRET_STACK_SIZE / 4);
        return true;
      }
    }

    // 3. Unaligned atomic access in JIT code (alignment fault): back-patch the access, as FEX does on Linux. The handler
    //    stores the atomic's result itself, and a store to a page watched for code faults there. Linux reports that
    //    fault as SIGSEGV, which reaches step 4 from inside this handler. macOS reports it as SIGBUS, the signal being
    //    handled: blocked, it would replay the store forever (Hunt: Showdown's Easy Anti-Cheat froze on its splash).
    //    SIGBUS is let through while the access is emulated.
    if (Sig == SIGBUS && G->CTX->IsAddressInCodeBuffer(Th, PC) && DarwinCtx::IsDataAlignmentFault(Uc)) {
      const auto Type = FEXCore::ArchHelpers::Arm64::UnalignedHandlerType::HalfBarrier;
      sigset_t Bus, Blocked;
      sigemptyset(&Bus);
      sigaddset(&Bus, SIGBUS);
      pthread_sigmask(SIG_UNBLOCK, &Bus, &Blocked);
      auto Result = FEXCore::ArchHelpers::Arm64::HandleUnalignedAccess(Th, Type, PC, DarwinCtx::GPRs(Uc));
      pthread_sigmask(SIG_SETMASK, &Blocked, nullptr);
      if (Result) {
        DarwinCtx::SetPc(Uc, PC + *Result);
        return true;
      }
    }

    // 4. Write to a page that holds translated code (self-modifying code detection).
    if (HandleSmcWrite(T, Sig, Info, Uc)) {
      return true;
    }
  }

  // 5. Everything else that happens in translated code is the guest program's own fault.
  if (HandleGuestFault(T, Sig, Info, Uc)) return true;

  // 6. Host C++ reading guest memory that sits in a guarded host page (the decoder reading code): open it for the
  //    compilation, then retry the host instruction.
  if ((Sig == SIGSEGV || Sig == SIGBUS) && LkdEnabled() && !G->CTX->IsAddressInCodeBuffer(Th, PC)) {
    const uint32_t Esr = DarwinCtx::GetEsr(Uc);
    const uint64_t GuestAddr = FEXCore::H2G(Info->si_addr);
    const bool Write = (Esr >> 6) & 1;
    if (ResolveGuardedFault(T, Uc, GuestAddr, Write, false)) return true;
    // 7. The decoder reading code whose page lost its execute permission after the decoder checked it: LKD changes
    //    the protection first and drops the translations after, so a compilation on another thread can read the page
    //    in between. THEIA does this to its code pages (THE FINALS' "Foreground Work" and "Background Work" threads,
    //    once the main menu is up). The instruction becomes a fetch fault, which the guest handles; the read itself
    //    returns zeros, which the rollback discards. Only for guest addresses: a bad host pointer in a translator pass
    //    (a null pointer, the host heap) must stay a crash with a report, not become a silent zero load. The views the
    //    decoder and the code hash read a guarded page through (DarwinSyscallHandler::GuardedCodeViews) are host memory
    //    outside the window too: a read through the file view of a page that a concurrent munmap released (the alias
    //    goes away with the last VMA of its mapping, mb_put) is a crash as well, not a zero load.
    if (T->Compiling && !Write && GuestAddrInWindow(GuestAddr)) {
      const int GProt = GuestProtAt(GuestAddr);
      GuardedLoad D {};
      if ((GProt < 0 || !(GProt & Linux::PROT_EXEC_)) && DecodeGuardedLoad(Uc, reinterpret_cast<uint64_t>(Info->si_addr), D)) {
        G->CTX->StopDecodeAtNonExecutable(Th);
        const uint8_t Zero[32] {};
        ApplyGuardedLoad(Uc, D, Zero);
        return true;
      }
    }
  }
  return false;
}

namespace {
// Code regions of the faulting thread for the crash report (set by Crash, read by CodeRegionOf).
uint64_t CrashDispatcherBegin, CrashDispatcherEnd;
const char* CodeRegionOf(uint64_t Addr) {
  if (Addr >= CrashDispatcherBegin && Addr < CrashDispatcherEnd) return "FEX dispatcher";
  GuestThread* T = CurrentGuestThread;
  return T && G->CTX->IsAddressInCodeBuffer(T->State, Addr) ? "JIT code" : nullptr;
}
} // namespace

void DarwinSignalDelegator::Crash(GuestThread* T, int Sig, siginfo_t* Info, ucontext_t* Uc, const char* Why) {
  auto* Th = T->State;
  const uint64_t PC = DarwinCtx::GetPc(Uc);
  const bool InJit = G->CTX->IsAddressInCodeBuffer(Th, PC);
  const bool InDispatcher = PC >= Config.DispatcherBegin && PC < Config.DispatcherEnd;
  Say("\n[fexdarwin] FATAL %s: signal %d (si_code %d) fault address %p\n", Why, Sig, Info->si_code, Info->si_addr);
  Say("[fexdarwin]   host pc=%#llx sp=%#llx %s\n", (unsigned long long)PC, (unsigned long long)DarwinCtx::GetSp(Uc),
      InJit ? "(inside JIT code)" : InDispatcher ? "(inside the FEX dispatcher)" : "(outside JIT code: host C++)");
  if (InJit) {
    // Raw instruction words around the faulting host PC (decode with llvm-mc --disassemble -triple=arm64).
    const uint32_t* W = reinterpret_cast<const uint32_t*>(DarwinCtx::GetPc(Uc));
    Say("[fexdarwin]   host code words around pc:");
    for (int i = -12; i <= 2; i++) Say(" %s0x%08x", i == 0 ? ">" : "", W[i]);
    Say("\n[fexdarwin]   x0..x3 %#llx %#llx %#llx %#llx x24 %#llx x28 %#llx\n", (unsigned long long)DarwinCtx::SS(Uc).__x[0],
        (unsigned long long)DarwinCtx::SS(Uc).__x[1], (unsigned long long)DarwinCtx::SS(Uc).__x[2], (unsigned long long)DarwinCtx::SS(Uc).__x[3],
        (unsigned long long)DarwinCtx::SS(Uc).__x[24], (unsigned long long)DarwinCtx::SS(Uc).__x[28]);
    SpillSRA(Th, Uc, Th->CurrentFrame->InSyscallInfo & 0xFFFF);
  }
  auto& St = Th->CurrentFrame->State;
  Say("[fexdarwin]   guest rip=%#llx rax=%#llx rbx=%#llx rcx=%#llx rdx=%#llx\n", (unsigned long long)St.rip, (unsigned long long)St.gregs[0],
      (unsigned long long)St.gregs[3], (unsigned long long)St.gregs[1], (unsigned long long)St.gregs[2]);
  Say("[fexdarwin]   guest rsi=%#llx rdi=%#llx rbp=%#llx rsp=%#llx r8=%#llx r9=%#llx\n", (unsigned long long)St.gregs[6],
      (unsigned long long)St.gregs[7], (unsigned long long)St.gregs[5], (unsigned long long)St.gregs[4], (unsigned long long)St.gregs[8],
      (unsigned long long)St.gregs[9]);
  CrashDispatcherBegin = Config.DispatcherBegin;
  CrashDispatcherEnd = Config.DispatcherEnd;
  CrashReport::Host(Uc, reinterpret_cast<uint64_t>(Info->si_addr), CodeRegionOf);
  CrashReport::Guest(T);
  _exit(128 + Sig);
}
