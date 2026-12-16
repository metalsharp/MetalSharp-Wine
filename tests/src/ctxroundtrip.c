/* archs: x86_64 i686 */
/* ctxroundtrip: a thread is suspended, its context read and written back unchanged, and it goes on, as protections and
 * debuggers do to set debug registers or look at a thread. That must not change anything for the thread, wherever it
 * was: an x64 context has no room for all ARM64 registers, and a thread stopped in the emulator's own code between x64
 * and native code lost some of them and crashed there.
 *
 * The worker calls into native code all the time and checks its results. Prints "passed" or what went wrong. */
#include <windows.h>
#include <stdio.h>

static volatile LONG stop, calls;

static LONG CALLBACK handler(EXCEPTION_POINTERS *ep) {
  EXCEPTION_RECORD *r = ep->ExceptionRecord;
  char message[200];
  DWORD n;

  if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION && r->ExceptionCode != EXCEPTION_ILLEGAL_INSTRUCTION)
    return EXCEPTION_CONTINUE_SEARCH;
  n = sprintf(message, "wrong: exception %#lx at %p, address %p, after %ld calls\n", r->ExceptionCode, r->ExceptionAddress,
              (void *)r->ExceptionInformation[1], calls);
  WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), message, n, &n, NULL);
  TerminateProcess(GetCurrentProcess(), 1);
  return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI worker(void *arg) {
  LARGE_INTEGER last = { 0 }, now;
  double sum = 0.0;
  DWORD i;

  for (i = 0; !stop; i++) {
    sum += 0.5; /* kept in a register across the calls */
    SetLastError(i);
    if (GetLastError() != i || GetCurrentThreadId() != *(DWORD *)arg) return 1;
    if (!QueryPerformanceCounter(&now) || now.QuadPart < last.QuadPart) return 2;
    last = now;
    if (lstrlenA("abc") != 3 || lstrcmpA("a", "b") >= 0) return 3;
    if (sum != 0.5 * (i + 1.0)) return 4;
    calls++;
  }
  return 0;
}

int main(void) {
  DWORD id, code = 0, end;
  HANDLE thread;
  LONG trips = 0;
  unsigned x = 99;
  volatile unsigned spin;

  setvbuf(stdout, NULL, _IONBF, 0);
  AddVectoredExceptionHandler(1, handler);
  thread = CreateThread(NULL, 0, worker, &id, CREATE_SUSPENDED, &id);
  ResumeThread(thread);
  end = GetTickCount() + 1500;
  while ((LONG)(end - GetTickCount()) > 0) {
    CONTEXT context;
    context.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(thread) == (DWORD)-1) break;
    if (GetThreadContext(thread, &context) && SetThreadContext(thread, &context)) trips++;
    ResumeThread(thread);
    /* let it run for a little while, a different one each time, so it is stopped in every kind of place */
    x = x * 1103515245 + 12345;
    for (spin = (x >> 16) % 20000; spin; spin--) ;
  }
  stop = 1;
  if (WaitForSingleObject(thread, 3000)) {
    printf("wrong: the thread hangs after %ld contexts and %ld calls\n", trips, calls);
    TerminateProcess(GetCurrentProcess(), 1);
  }
  GetExitCodeThread(thread, &code);
  if (code || !trips || !calls) {
    printf("wrong: the thread returned %ld after %ld contexts and %ld calls\n", code, trips, calls);
    return 1;
  }
  printf("passed: %ld contexts, %ld calls\n", trips, calls);
  return 0;
}
