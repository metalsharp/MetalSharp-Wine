/* archs: x86_64 i686 */
/* dualmap: code in a section that is mapped twice, once to write and once to run, as .NET does with all the code it
 * generates. The code is changed through the first view, the second is flushed (FlushInstructionCache), and the new
 * code must run: a JIT that changes a call target or a constant relies on it. An emulator keeps translations, and has to
 * drop them although the flushed pages themselves can't be written to.
 * Prints "passed" or what ran instead; exits 0 on success. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

#define ROUNDS 200

static int run(const char *what, SIZE_T offset, SIZE_T flush_size) {
  static const BYTE code[] = {0xb8, 0, 0, 0, 0, 0xc3}; /* movl $imm32, %eax; ret */
  HANDLE section = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_EXECUTE_READWRITE, 0, 0x10000, NULL);
  BYTE *w = section ? MapViewOfFile(section, FILE_MAP_WRITE, 0, 0, 0) : NULL;
  BYTE *x = section ? MapViewOfFile(section, FILE_MAP_READ | FILE_MAP_EXECUTE, 0, 0, 0) : NULL;
  int stale = 0, first = -1, got = 0;

  if (!w || !x) {
    printf("failed: could not map the section (%lu)\n", GetLastError());
    return 1;
  }
  memcpy(w + offset, code, sizeof(code));
  for (int i = 0; i < ROUNDS; i++) {
    memcpy(w + offset + 1, &i, sizeof(i));
    FlushInstructionCache(GetCurrentProcess(), x + offset, flush_size);
    int r = ((int (*)(void))(x + offset))();
    if (r != i && !stale++) {
      first = i;
      got = r;
    }
  }
  if (stale)
    printf("wrong: %s: old code ran in %d of %d rounds, first in round %d, which returned %d\n", what, stale, ROUNDS,
           first, got);
  UnmapViewOfFile(w);
  UnmapViewOfFile(x);
  CloseHandle(section);
  return stale != 0;
}

int main(void) {
  int failures = run("flush of the function", 0, 6);
  failures += run("flush of its page", 0, 0x1000);
  failures += run("flush of the whole view", 0, 0x10000);
  failures += run("flush across two pages", 0xffd, 6);
  printf(failures ? "failed: %d of 4\n" : "passed: 0 wrong results\n", failures);
  return failures != 0;
}
