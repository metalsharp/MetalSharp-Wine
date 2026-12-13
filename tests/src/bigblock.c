/* Functions whose translation is larger than a short ARM64 branch reaches (1 MB), with a return and an indirect jump at
 * the start: FEX stopped with "Unhandled long bind" on one (Diablo II: Resurrected's protection has some).
 * Builds as x86_64 and as i386. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

static unsigned char *put( unsigned char *p, const void *bytes, size_t size )
{
    memcpy( p, bytes, size );
    return p + size;
}

int main(void)
{
    int bad = 0;

    for (int n = 1000; n <= 4500; n += 500)  /* FEX translates up to 5000 instructions in one piece */
    {
        unsigned char *code = VirtualAlloc( 0, n * 2 + 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE ), *p = code, *target;
        void *address;
        int (*f)(int);
        int ok;

        /* 0: return 10. 1: jump through eax/rax to "return 12". 2: the long part, then return 11 */
#ifdef __x86_64__
        p = put( p, "\x48\xb8", 2 );                        /* mov rax, L12 */
#else
        p = put( p, "\x8b\x4c\x24\x04\xb8", 5 );            /* mov ecx, [esp+4]; mov eax, L12 */
#endif
        target = p;
        p += sizeof(address);
        p = put( p, "\x85\xc9\x75\x06", 4 );                /* test ecx, ecx; jnz +6 */
        p = put( p, "\xb8\x0a\0\0\0\xc3", 6 );              /* mov eax, 10; ret */
        p = put( p, "\x83\xf9\x01\x75\x02\xff\xe0", 7 );    /* cmp ecx, 1; jne +2; jmp eax/rax */
        p = put( p, "\x53", 1 );                            /* push ebx/rbx */
        for (int i = 0; i < n; i++) p = put( p, "\x0f\xa2", 2 );  /* cpuid: a call out of the translated code */
        p = put( p, "\x5b\xb8\x0b\0\0\0\xc3", 7 );          /* pop ebx/rbx; mov eax, 11; ret */
        address = p;
        memcpy( target, &address, sizeof(address) );
        p = put( p, "\xb8\x0c\0\0\0\xc3", 6 );              /* L12: mov eax, 12; ret */

        f = (int (*)(int))code;
        ok = f( 0 ) == 10;
        ok &= f( 1 ) == 12;
        ok &= f( 2 ) == 11;
        ok &= f( 0 ) == 10;
        printf( "%d instructions: %s\n", n, ok ? "ok" : "WRONG" );
        fflush( stdout );
        bad |= !ok;
        VirtualFree( code, 0, MEM_RELEASE );
    }
    printf( "bigblock %s\n", bad ? "FAIL" : "PASS" );
    return bad;
}
