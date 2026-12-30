/* archs: i686 x86_64 */
/* What old 32-bit protectors (SecuROM) expect of an x86 processor, which an emulator easily leaves out: the 0x82
 * alias of opcode 0x80, SLDT in user mode, the last x87 instruction's address in FNSTENV, and instruction breakpoints
 * in the debug registers, set from an exception handler. FEX has the x87 address with FEX_JITFEATURES=enablex87fip. */
#include <windows.h>
#include <stdio.h>

static int failed;
static void check( const char *what, int ok, unsigned long got )
{
    printf( "%s: %s (%#lx)\n", what, ok ? "ok" : "FAILED", got );
    fflush( stdout );
    if (!ok) failed = 1;
}

#ifdef __i386__
#define IP Eip
#else
#define IP Rip
#endif

extern char bp_target[], bp_target2[];
static volatile LONG faults, steps;
static volatile DWORD_PTR step_at, step_dr6;

static LONG CALLBACK handler( EXCEPTION_POINTERS *ptrs )
{
    EXCEPTION_RECORD *rec = ptrs->ExceptionRecord;
    CONTEXT *ctx = ptrs->ContextRecord;

    if (rec->ExceptionCode == EXCEPTION_ILLEGAL_INSTRUCTION && !memcmp( rec->ExceptionAddress, "\x0f\x0b", 2 ))  /* ud2: set or clear the breakpoints here, as a protector does */
    {
        faults++;
        ctx->Dr0 = (DWORD_PTR)bp_target;
        ctx->Dr1 = (DWORD_PTR)bp_target2;
        ctx->Dr6 = 0;
        ctx->Dr7 = faults == 1 ? 0x5 : 0;
        ctx->ContextFlags |= CONTEXT_DEBUG_REGISTERS;
        ctx->IP += 2;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (rec->ExceptionCode == EXCEPTION_SINGLE_STEP)
    {
        steps++;
        step_at = ctx->IP;
        step_dr6 = ctx->Dr6;
        ctx->EFlags |= 0x10000;  /* RF: go on at the breakpoint without hitting it again */
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    printf( "FAILED: exception %#lx at %p\n", rec->ExceptionCode, rec->ExceptionAddress );
    fflush( stdout );
    TerminateProcess( GetCurrentProcess(), 1 );
    return EXCEPTION_CONTINUE_SEARCH;
}

static int run_target( int arm )
{
    int ret = 0;
    if (arm) __asm__ volatile( "ud2" ::: "memory" );
    __asm__ volatile( ".globl _bp_target\n_bp_target:\n.globl bp_target\nbp_target:\n\taddl $1, %0\n"
                      ".globl _bp_target2\n_bp_target2:\n.globl bp_target2\nbp_target2:\n\taddl $2, %0\n" : "+r"(ret) :: "memory", "cc" );
    return ret;
}

int main(void)
{
    unsigned int env[7] = {0}, sldt = 0x12345678;
    int (*volatile target)(int) = run_target;
    int i, ret;

    AddVectoredExceptionHandler( 1, handler );

#ifdef __i386__
    unsigned char *code = VirtualAlloc( NULL, 4096, MEM_COMMIT, PAGE_EXECUTE_READWRITE );
    DWORD_PTR fip;

    code[0] = 0x8b; code[1] = 0x44; code[2] = 0x24; code[3] = 0x04;  /* mov eax,[esp+4] */
    code[4] = 0x82; code[5] = 0xc0; code[6] = 0x05;                  /* add al,5, through the alias */
    code[7] = 0x82; code[8] = 0xf0; code[9] = 0x0f;                  /* xor al,15 */
    code[10] = 0xc3;
    ret = ((int (*)(int))code)( 0x1230 );
    check( "opcode 0x82", ret == 0x123a, ret );

    __asm__ volatile( "call 1f\n1:\tpop %1\n\tfldz\n\tfstp %%st(0)\n\tfnstenv %0" : "=m"(env), "=r"(fip) );
    check( "x87 instruction address", env[3] - fip == 3, env[3] - fip );
#endif
    __asm__ volatile( "sldt %0" : "+m"(*(short *)&sldt) );
    check( "sldt", (sldt >> 16) == 0x1234, sldt );

    for (i = 0; i < 3; i++) target( 0 );  /* translated before the breakpoints are set */
    ret = target( 1 );
    check( "result with breakpoints", ret == 3, ret );
    check( "breakpoints hit", steps == 2, steps );
    check( "hit at the second", step_at == (DWORD_PTR)bp_target2, step_at - (DWORD_PTR)bp_target );
    check( "Dr6 of the second", (step_dr6 & 15) == 2, step_dr6 );
    ret = target( 0 );
    check( "hit again in the next call", ret == 3 && steps == 4, steps );
    target( 1 );
    check( "off again", steps == 4 && faults == 2, steps );
    printf( "%s\n", failed ? "FAILED" : "all ok" );
    return failed;
}
