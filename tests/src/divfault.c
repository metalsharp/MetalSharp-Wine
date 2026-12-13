/* archs: x86_64 i686 */
/* Divide errors (division by zero, and quotients that don't fit) reach the program's own handlers with the registers
 * of the instruction, and a program can go on after it. Protections divide by zero on purpose: Diablo II: Resurrected
 * hung before its first window while FEX's ARM64EC side didn't pass them on. Each runs after a call, so that the
 * emulator's link register is in code it generated. */
#define _WIN32_WINNT 0x0A00
#include <windows.h>
#include <stdio.h>

#ifdef _WIN64
#define IP Rip
#define AX Rax
#define DX Rdx
#else
#define IP Eip
#define AX Eax
#define DX Edx
#endif

static int hits, size;
static DWORD code;
static ULONG_PTR ip, ax, dx;

static LONG CALLBACK veh( EXCEPTION_POINTERS *ep )
{
    hits++;
    code = ep->ExceptionRecord->ExceptionCode;
    ip = ep->ContextRecord->IP;
    ax = ep->ContextRecord->AX;
    dx = ep->ContextRecord->DX;
    if (code != EXCEPTION_INT_DIVIDE_BY_ZERO && code != EXCEPTION_INT_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;
    ep->ContextRecord->IP += size;
    ep->ContextRecord->AX = 0x1234;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static __attribute__((noinline)) int nothing( int a ) { __asm__ volatile( "" : "+r"(a) ); return a; }

typedef ULONG_PTR (*divide)( ULONG_PTR a, ULONG_PTR d, ULONG_PTR c );

int main(void)
{
#ifdef _WIN64
    /* mov rax,rcx; mov r9,rdx; mov rcx,r8; mov rdx,r9; <div>; ret */
    static const unsigned char before[] = { 0x48,0x89,0xc8, 0x4c,0x89,0xc1 };
#else
    /* mov eax,[esp+4]; mov edx,[esp+8]; mov ecx,[esp+12]; <div>; ret */
    static const unsigned char before[] = { 0x8b,0x44,0x24,0x04, 0x8b,0x54,0x24,0x08, 0x8b,0x4c,0x24,0x0c };
#endif
    static const struct { const char *name; unsigned char op[3]; int len; LONG_PTR a, d, c; int faults; } tests[] =
    {
        { "div cl, zero",       { 0xf6, 0xf1 }, 2, 100, 0, 0, 1 },
        { "div cl, overflow",   { 0xf6, 0xf1 }, 2, 0x1000, 0, 2, 1 },
        { "div cx, zero",       { 0x66, 0xf7, 0xf1 }, 3, 100, 0, 0, 1 },
        { "div ecx, zero",      { 0xf7, 0xf1 }, 2, 100, 0, 0, 1 },
        { "div ecx, overflow",  { 0xf7, 0xf1 }, 2, 100, 5, 5, 1 },
        { "div ecx",            { 0xf7, 0xf1 }, 2, 100, 0, 7, 0 },
        { "idiv cl, zero",      { 0xf6, 0xf9 }, 2, 100, 0, 0, 1 },
        { "idiv cx, zero",      { 0x66, 0xf7, 0xf9 }, 3, 100, 0, 0, 1 },
        { "idiv ecx, zero",     { 0xf7, 0xf9 }, 2, 100, 0, 0, 1 },
        { "idiv ecx, overflow", { 0xf7, 0xf9 }, 2, (int)0x80000000, -1, -1, 1 },
        { "idiv ecx",           { 0xf7, 0xf9 }, 2, -100, -1, 7, 0 },
#ifdef _WIN64
        { "div rcx, zero",      { 0x48, 0xf7, 0xf1 }, 3, 100, 0, 0, 1 },
        { "idiv rcx, zero",     { 0x48, 0xf7, 0xf9 }, 3, 100, 0, 0, 1 },
        { "idiv rcx, overflow", { 0x48, 0xf7, 0xf9 }, 3, (LONG_PTR)0x8000000000000000, -1, -1, 1 },
#endif
    };
    unsigned char *page = VirtualAlloc( NULL, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE );
    unsigned int i, round;
    int ok = 1;

    AddVectoredExceptionHandler( 1, veh );
    for (i = 0; i < sizeof(tests) / sizeof(tests[0]); i++)
    {
        unsigned char *p = page + i * 64;
        int good = 1;

        memcpy( p, before, sizeof(before) );
        memcpy( p + sizeof(before), tests[i].op, tests[i].len );
        p[sizeof(before) + tests[i].len] = 0xc3;
        FlushInstructionCache( GetCurrentProcess(), p, 64 );
        size = tests[i].len;
        for (round = 0; round < 3; round++)
        {
            ULONG_PTR ret;

            hits = 0;
            nothing( round );
            ret = ((divide)p)( tests[i].a, tests[i].d, tests[i].c );
            if (hits != tests[i].faults) good = 0;
            else if (hits && (ret != 0x1234 || ip != (ULONG_PTR)(p + sizeof(before)) ||
                              ax != (ULONG_PTR)tests[i].a || dx != (ULONG_PTR)tests[i].d)) good = 0;
        }
        printf( "divfault: %s: %d hits, code %lx -> %s\n", tests[i].name, hits, hits ? code : 0, good ? "ok" : "FAIL" );
        fflush( stdout );
        ok &= good;
    }
    return ok ? 0 : 1;
}
