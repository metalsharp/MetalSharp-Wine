// Witness: several threads that each write and run code of their own, in one 16 KiB host page (packers, V8, the EAC
// launcher). No thread touches another's bytes, so every call must return what its thread wrote last. The engine tracks
// writes per host page: a store by one thread drops the translations of all of them, and a second thread that faulted
// meanwhile must not go on before they are gone. The second part rewrites one function on one thread while the others,
// once told that the write is done, call it: they must run the new code.
#include "rt.h"

enum { PROT_READ = 1, PROT_WRITE = 2, PROT_EXEC = 4, MAP_PRIVATE = 2, MAP_ANONYMOUS = 0x20 };
#define CLONE_VM 0x100
#define CLONE_FS 0x200
#define CLONE_FILES 0x400
#define CLONE_SIGHAND 0x800
#define CLONE_THREAD 0x10000
#define CLONE_SYSVSEM 0x40000
#define CLONE_SETTLS 0x80000
#define CLONE_PARENT_SETTID 0x100000
#define CLONE_CHILD_CLEARTID 0x200000
#define FUTEX_WAIT 0
#define FUTEX_WAKE 1
#define FUTEX_PRIVATE 128
#define NTHREADS 4
#define STACK (256 * 1024)
typedef u32 (*fn_t)(void);

static i64 futex(volatile i32* a, int op, int v) { return sys6(SYS_futex, (i64)a, op | FUTEX_PRIVATE, v, 0, 0, 0); }
static u64 now_ns(void) { i64 ts[2]; sys2(SYS_clock_gettime, 1, (i64)ts); return (u64)ts[0] * 1000000000ULL + (u64)ts[1]; }

static u8* g_code;
static u64 g_apart, g_until;
static volatile i32 g_tids[NTHREADS];
static volatile u64 g_runs, g_stale, g_kept;
static volatile u32 g_value, g_seen[NTHREADS * 16];
static u64 g_tls[NTHREADS][8];

static void put32(u8* p, u32 v) { __asm__ volatile("movl %1, %0" : "=m"(*(u32*)p) : "r"(v)); }

static void own_code(u64 id) {
  u8* q = g_code + id * g_apart;
  u32 v = (u32)(id + 1) << 24;
  u64 n = 0, stale = 0, kept = 0;
  while ((n & 255) || now_ns() < g_until) {
    v++;
    put32(q + 1, v);
    if (((fn_t)q)() != v) { stale++; if (((fn_t)q)() != v) kept++; }
    n++;
  }
  __asm__ volatile("lock addq %1, %0" : "+m"(g_runs) : "r"(n));
  __asm__ volatile("lock addq %1, %0" : "+m"(g_stale) : "r"(stale));
  __asm__ volatile("lock addq %1, %0" : "+m"(g_kept) : "r"(kept));
}

// Thread 0 writes the function and publishes the value; the others run it when they see the value and answer. They keep
// running it all along, so its translation is entered while it is dropped.
static void one_writer(u64 id) {
  u8* q = g_code + 0x100;
  if (id == 0) {
    for (u32 v = 1; now_ns() < g_until; v++) {
      put32(q + 1, v);
      g_value = v;
      for (u32 i = 1; i < NTHREADS; i++) while (g_seen[i * 16] != v) __asm__ volatile("pause");
      g_runs = v;
    }
    g_value = 0;
    return;
  }
  u64 stale = 0;
  for (u32 last = 0;;) {
    u32 v = g_value;
    __asm__ volatile("" ::: "memory");
    u32 r = ((fn_t)q)();
    if (!v) { if (last) break; continue; }
    if (r < v) stale++; // the write of v was done before the call
    if (v != last) { last = v; g_seen[id * 16] = v; }
  }
  __asm__ volatile("lock addq %1, %0" : "+m"(g_stale) : "r"(stale));
}

// Raw clone: the child starts on its own stack and calls fn(arg), then exits the thread.
static i64 spawn(void (*fn)(u64), u64 arg, u64 stack_top, u64 tls, volatile i32* ctid) {
  u64* sp = (u64*)stack_top;
  *--sp = arg;
  *--sp = (u64)fn;
  i64 flags = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM | CLONE_SETTLS |
              CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID;
  i64 ret;
  register i64 r10 __asm__("r10") = (i64)ctid;
  register i64 r8 __asm__("r8") = (i64)tls;
  __asm__ volatile(
    "syscall\n\t"
    "testq %%rax, %%rax\n\t"
    "jnz 1f\n\t"
    "popq %%rax\n\t"      // fn
    "popq %%rdi\n\t"      // arg
    "andq $-16, %%rsp\n\t"
    "call *%%rax\n\t"
    "movl $60, %%eax\n\t"
    "xorl %%edi, %%edi\n\t"
    "syscall\n\t"
    "hlt\n\t"
    "1:\n\t"
    : "=a"(ret)
    : "a"((i64)SYS_clone), "D"(flags), "S"((i64)sp), "d"((i64)ctid), "r"(r10), "r"(r8)
    : "rcx", "r11", "memory");
  return ret;
}

static void join(volatile i32* tid) {
  for (;;) {
    i32 v = *tid;
    if (v == 0) return;
    futex(tid, FUTEX_WAIT, v);
  }
}

static u64 g_stacks;
static void run_threads(const char* name, void (*fn)(u64), u64 apart) {
  g_apart = apart;
  g_runs = g_stale = g_kept = 0;
  g_value = 0;
  for (int i = 0; i < NTHREADS; i++) { g_seen[i * 16] = 0; u8* q = g_code + (u64)i * apart; q[0] = 0xb8; q[5] = 0xc3; }
  g_code[0x100] = 0xb8; put32(g_code + 0x101, 0); g_code[0x105] = 0xc3;
  g_until = now_ns() + 1500000000ULL;
  for (int i = 0; i < NTHREADS; i++) {
    g_tls[i][0] = (u64)&g_tls[i];
    spawn(fn, (u64)i, g_stacks + (u64)(i + 1) * STACK, (u64)&g_tls[i], &g_tids[i]);
  }
  for (int i = 0; i < NTHREADS; i++) join(&g_tids[i]);
  puts_("info "); puts_(name); puts_(": "); put_dec((i64)g_runs); puts_(" runs, ");
  put_dec((i64)g_stale); puts_(" stale, "); put_dec((i64)g_kept); puts_(" twice\n");
  check64(name, g_stale, 0);
}

static int run(void) {
  puts_("w47_sharedpage: threads that write and run code in one host page\n");
  g_stacks = (u64)sys6(SYS_mmap, 0, NTHREADS * STACK, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  u8* m = (u8*)sys6(SYS_mmap, 0, 6 * 16384, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  g_code = (u8*)(((u64)m + 16383) & ~16383ULL);
  run_threads("own code, 4096 bytes apart", own_code, 4096);
  g_code += 16384; // a page that has not left write tracking
  run_threads("own code, 256 bytes apart", own_code, 256);
  g_code += 16384;
  run_threads("one writer", one_writer, 256);
  return finish("w47_sharedpage");
}
WITNESS_MAIN(run)
