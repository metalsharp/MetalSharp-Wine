/* archs: x86_64 i686 */
/* codelock: pages of code that one thread locks while others run them, as decrypt-on-execute protectors do (Diablo II:
 * Resurrected's and Overwatch's loaders).
 *
 * Workers call functions that lie across the edge of two pages. The main thread keeps taking pages away (no access), and
 * a handler unlocks the page that an execute fault names. An emulator can lose a page in the middle of translating it:
 * that has to become the execute fault a processor raises, not a read fault in the emulator's own code, which ran the
 * handler with the emulator's locks held (a hang) on top of the translation in progress.
 *
 * Checks every fault: an execute fault, at an instruction of the functions, naming its own address or the page that
 * this very instruction runs into. And the result of every call. Prints "passed" or what went wrong. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define PAGE 0x1000
#define FUNCTIONS 64
#define WORKERS 3
#define ADDS 600 /* 3 bytes each */
#define BEFORE 900 /* bytes of the function before the edge: no instruction boundary for every other function */

typedef int (__fastcall *function)(int);
static BYTE *arena;
static function entry[FUNCTIONS];
static volatile LONG stop, faults, calls, bad;
static char message[300];

static void fail(const char *what, ULONG_PTR kind, ULONG_PTR rip, ULONG_PTR address) {
  if (InterlockedIncrement(&bad) == 1)
    sprintf(message, "%s: kind %lu, at %p, address %p (code is at %p-%p)", what, (unsigned long)kind, (void *)rip,
            (void *)address, arena, arena + FUNCTIONS * 2 * PAGE);
}

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep) {
  EXCEPTION_RECORD *r = ep->ExceptionRecord;
  ULONG_PTR start = (ULONG_PTR)arena, end = start + FUNCTIONS * 2 * PAGE, rip, address;
  DWORD old;

  if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
#ifdef _WIN64
  rip = ep->ContextRecord->Rip;
#else
  rip = ep->ContextRecord->Eip;
#endif
  address = r->ExceptionInformation[1];
  if (address < start || address >= end) {
    fail("a fault outside the code", r->ExceptionInformation[0], rip, address);
    puts(message);
    ExitProcess(1);
  }
  if (r->ExceptionInformation[0] != 8 || rip < start || rip >= end)
    fail("not an execute fault in the code", r->ExceptionInformation[0], rip, address);
  else if (address != rip && (address <= rip || address - rip >= 5 || (address & (PAGE - 1))))
    fail("a fault naming another page", r->ExceptionInformation[0], rip, address);
  InterlockedIncrement(&faults);
  VirtualProtect((void *)(address & ~(ULONG_PTR)(PAGE - 1)), PAGE, PAGE_EXECUTE_READ, &old);
  return EXCEPTION_CONTINUE_EXECUTION;
}

static DWORD WINAPI worker(void *arg) {
  unsigned x = 12345 + (unsigned)(ULONG_PTR)arg * 777;

  while (!stop) {
    int a, result;
    x = x * 1103515245 + 12345;
    a = x & 0xffff;
    result = entry[(x >> 16) % FUNCTIONS](a);
    if (result != a + ADDS) fail("a wrong result", result, a, 0);
    InterlockedIncrement(&calls);
  }
  return 0;
}

int main(void) {
  HANDLE threads[WORKERS];
  unsigned i, n, x = 99;
  DWORD old, end;

  setvbuf(stdout, NULL, _IONBF, 0);
  arena = VirtualAlloc(NULL, FUNCTIONS * 2 * PAGE, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  memset(arena, 0xcc, FUNCTIONS * 2 * PAGE);
  for (i = 0; i < FUNCTIONS; i++) {
    /* mov eax,ecx; add eax,1 (ADDS times); ret: long enough that translating it takes a while */
    BYTE *p = arena + (i * 2 + 1) * PAGE - BEFORE - i % 3;
    entry[i] = (function)p;
    *p++ = 0x89, *p++ = 0xc8;
    for (n = 0; n < ADDS; n++) *p++ = 0x83, *p++ = 0xc0, *p++ = 0x01;
    *p = 0xc3;
  }
  FlushInstructionCache(GetCurrentProcess(), arena, FUNCTIONS * 2 * PAGE);
  VirtualProtect(arena, FUNCTIONS * 2 * PAGE, PAGE_EXECUTE_READ, &old);
  AddVectoredExceptionHandler(1, handler);
  for (i = 0; i < WORKERS; i++) threads[i] = CreateThread(NULL, 0, worker, (void *)(ULONG_PTR)i, 0, NULL);

  end = GetTickCount() + 2000;
  while ((LONG)(end - GetTickCount()) > 0 && !bad) {
    x = x * 1103515245 + 12345;
    VirtualProtect(arena + (x >> 16) % (FUNCTIONS * 2) * PAGE, PAGE, PAGE_NOACCESS, &old);
  }
  stop = 1;
  if (WaitForMultipleObjects(WORKERS, threads, TRUE, 3000) == WAIT_TIMEOUT && !bad) fail("a thread hangs", 0, 0, 0);
  if (bad) {
    printf("wrong: %s; %ld calls, %ld faults, %ld wrong\n", message, calls, faults, bad);
    TerminateProcess(GetCurrentProcess(), 1);
  }
  if (!faults || !calls) {
    printf("wrong: %ld calls, %ld faults: nothing tested\n", calls, faults);
    return 1;
  }
  printf("passed: %ld calls, %ld faults\n", calls, faults);
  return 0;
}
