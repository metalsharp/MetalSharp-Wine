// FEXDARWIN_CODE_EVENTS=1: a process-wide ring of code tracking events (compile, revive, watch, invalidation, write
// faults, guarded stores), printed for the faulting host page by the fault dump. A diagnostic: it costs nothing per block.
#include "CodeEvents.h"

#include "Host.h"

#include <FEXCore/Core/Context.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <time.h>

extern "C" int fexdarwin_lkd_code_watched(uint64_t gva);

namespace {
struct Event {
  uint64_t Ns, Rip, Start, Len;
  int32_t Tid, Kind;
};
constexpr uint32_t Slots = 1 << 16;
Event Ring[Slots];
std::atomic<uint64_t> Next {0};
bool On;
uint64_t T0;

void Hook(int Kind, uint64_t Rip, uint64_t Start, uint64_t Len) { CodeEvents::Note(Kind, Rip, Start, Len); }
} // namespace

namespace CodeEvents {
void Init() {
  On = getenv("FEXDARWIN_CODE_EVENTS") != nullptr;
  if (!On) return;
  T0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  FEXCore::Context::CodeEventHook = Hook;
}

bool Enabled() { return On; }

void Note(int Kind, uint64_t Rip, uint64_t Start, uint64_t Len) {
  if (!On) return;
  Event& E = Ring[Next.fetch_add(1, std::memory_order_relaxed) % Slots];
  E.Ns = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
  E.Rip = Rip;
  E.Start = Start;
  E.Len = Len;
  E.Tid = CurrentGuestThread ? CurrentGuestThread->Tid : 0;
  E.Kind = Kind;
}

void DumpPage(uint64_t Addr) {
  if (!On) return;
  static const char* const Names[] = {"?", "compile", "revive", "watch", "invalidate", "smc-write", "guard-store", "to-validated"};
  const uint64_t Page = Addr & ~uint64_t {0x3fff};
  const uint64_t End = Next.load();
  const uint64_t Begin = End > Slots ? End - Slots : 0;
  int Shown = 0;
  fprintf(stderr, "[fexdarwin] code events for host page %#llx (fault at %#llx), watched now %d, %llu events in all\n",
          (unsigned long long)Page, (unsigned long long)Addr, fexdarwin_lkd_code_watched(Addr), (unsigned long long)End);
  for (uint64_t I = End; I-- > Begin && Shown < 120;) {
    const Event E = Ring[I % Slots];
    const bool Touches = (E.Rip >= Page && E.Rip < Page + 0x4000) || (E.Len && E.Start < Page + 0x4000 && E.Start + E.Len > Page);
    if (!Touches) continue;
    Shown++;
    fprintf(stderr, "[fexdarwin] code event %10.3f ms tid %d %-12s rip %#llx range %#llx+%#llx\n", (double)(E.Ns - T0) / 1e6, E.Tid,
            Names[E.Kind >= 1 && E.Kind <= 7 ? E.Kind : 0], (unsigned long long)E.Rip, (unsigned long long)E.Start,
            (unsigned long long)E.Len);
  }
}
} // namespace CodeEvents
