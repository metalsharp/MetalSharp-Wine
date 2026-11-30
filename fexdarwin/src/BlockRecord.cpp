// FEXDARWIN_BLOCK_RECORD_MATCH=<text>: for the guest programs whose arguments contain <text>, every translated guest
// block starts with a call here (FEXCore's BlockRecordEnabled), and each thread keeps the guest state at its last
// BlockRecordSlots block entries. At a SIGSEGV delivered to the guest the thread's ring is written to
// $FEXDARWIN_BLOCK_RECORD_DIR (default /tmp) as blockrec-<pid>-<tid>-<n>.bin. A diagnostic: it finds the first block
// whose result differs from another x86 implementation's.
#include "BlockRecord.h"

#include "Host.h"

#include <FEXCore/Core/CoreState.h>
#include <FEXCore/Debug/InternalThreadState.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>

namespace {
constexpr uint32_t BlockRecordSlots = 4096;

struct Slot {
  uint64_t Rip, Nzcv;
  uint32_t PfRaw, AfRaw, Mxcsr, Pad;
  uint64_t Gregs[16];
  uint64_t Xmm[16][2];
  uint64_t High[16][2];
  uint8_t Flags[48];
};
static_assert(sizeof(Slot) == 720);

struct Ring {
  uint64_t Count;
  Slot Slots[BlockRecordSlots];
};

thread_local Ring* ThreadRing;
std::atomic<int> Dumps {0};
} // namespace

extern "C" void fexdarwin_block_record_impl(uint64_t Entry, uint64_t Nzcv) {
  static const bool Nop = getenv("FEXDARWIN_BLOCK_RECORD_NOP") != nullptr;
  if (Nop) return;
  GuestThread* T = CurrentGuestThread;
  if (!T || !T->State || !T->State->CurrentFrame) return;
  Ring* R = ThreadRing;
  if (!R) {
    R = static_cast<Ring*>(calloc(1, sizeof(Ring)));
    if (!R) return;
    ThreadRing = R;
  }
  const auto& St = T->State->CurrentFrame->State;
  Slot& S = R->Slots[R->Count++ % BlockRecordSlots];
  S.Rip = Entry;
  S.Nzcv = Nzcv;
  S.PfRaw = St.pf_raw;
  S.AfRaw = St.af_raw;
  S.Mxcsr = St.mxcsr;
  memcpy(S.Gregs, St.gregs, sizeof S.Gregs);
  memcpy(S.Xmm, St.xmm.sse.data, sizeof S.Xmm);
  memcpy(S.High, St.avx_high, sizeof S.High);
  memcpy(S.Flags, St.flags, sizeof S.Flags);
}

// FEXCore saves the guest's static registers to the context around the call but leaves the guest flags in NZCV: read
// them before any compiled code can change them.
__asm__(".text\n"
        ".p2align 2\n"
        ".globl _fexdarwin_block_record_entry\n"
        "_fexdarwin_block_record_entry:\n"
        "  mrs x1, nzcv\n"
        "  b _fexdarwin_block_record_impl\n");

void FexdarwinBlockRecordDump(const char* Why) {
  Ring* R = ThreadRing;
  if (!R) return;
  static const int Max = getenv("FEXDARWIN_BLOCK_RECORD_MAX") ? atoi(getenv("FEXDARWIN_BLOCK_RECORD_MAX")) : 64;
  const int N = Dumps.fetch_add(1);
  if (N >= Max) return;
  const char* Dir = getenv("FEXDARWIN_BLOCK_RECORD_DIR");
  if (!Dir || !*Dir) Dir = "/tmp";
  char Path[512];
  const int Tid = CurrentGuestThread ? CurrentGuestThread->Tid : 0;
  snprintf(Path, sizeof Path, "%s/blockrec-%d-%d-%d.bin", Dir, (int)getpid(), Tid, N);
  int Fd = open(Path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (Fd < 0) return;
  // header: magic, slot size, slot count, total blocks entered
  const uint64_t Header[4] = {0x31434552424b4c42ull /* "BLKBREC1" */, sizeof(Slot), BlockRecordSlots, R->Count};
  (void)!write(Fd, Header, sizeof Header);
  (void)!write(Fd, R->Slots, sizeof R->Slots);
  close(Fd);
  const uint64_t Rip = CurrentGuestThread && CurrentGuestThread->State && CurrentGuestThread->State->CurrentFrame ?
                         CurrentGuestThread->State->CurrentFrame->State.rip : 0;
  fprintf(stderr, "[fexdarwin] block record (%s at rip %#llx): %s, %llu blocks entered\n", Why, (unsigned long long)Rip, Path,
          (unsigned long long)R->Count);
}
