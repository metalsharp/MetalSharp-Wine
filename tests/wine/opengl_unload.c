/* A program that loads opengl32.dll and frees it (Chromium does, to look at
 * it) goes on working: its next exception and its next DLL load do not run
 * code of a winemetalgl.dll that is gone (issue #123).
 *
 * With UpscaleGL off the module really unloads, and takes its exception
 * handler with it. With UpscaleGL on (the default: it emulates display mode
 * changes) its hooks are in this program's import table, so the module
 * stays. */
#include <windows.h>
#include <stdio.h>

#define TEST_EXCEPTION 0xE0574D47

static LONG handled;

static LONG CALLBACK continue_test_exception( EXCEPTION_POINTERS *info )
{
    if (info->ExceptionRecord->ExceptionCode != TEST_EXCEPTION) return EXCEPTION_CONTINUE_SEARCH;
    InterlockedIncrement( &handled );
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* Loads and frees opengl32.dll, then does what found the dangling pointers:
 * an exception, and the load of a DLL the process has not loaded yet. */
static int load_and_free( const char *emulate_modes, const char *later_dll, BOOL stays )
{
    HMODULE opengl32, later;
    LONG before = handled;
    unsigned int i;

    SetEnvironmentVariableA( "WINEMETALGL_EMULATE_MODES", emulate_modes );
    if (!(opengl32 = LoadLibraryA( "opengl32.dll" ))) return 1;
    /* opengl32.dll forwards to winemetalgl.dll, which loads with the first function asked for. */
    if (!GetProcAddress( opengl32, "wglCreateContext" )) return 2;
    if (!GetModuleHandleA( "winemetalgl.dll" )) return 3;
    for (i = 0; i < 16 && GetModuleHandleA( "opengl32.dll" ); i++) FreeLibrary( opengl32 );
    if (GetModuleHandleA( "opengl32.dll" )) return 4;
    if (!GetModuleHandleA( "winemetalgl.dll" ) != !stays) return 5;
    RaiseException( TEST_EXCEPTION, 0, 0, NULL );
    if (handled != before + 1) return 6;
    if (GetModuleHandleA( later_dll )) return 7;
    if (!(later = LoadLibraryA( later_dll ))) return 8;
    FreeLibrary( later );
    RaiseException( TEST_EXCEPTION, 0, 0, NULL );
    if (handled != before + 2) return 9;
    return 0;
}

int main(void)
{
    RECT rect;
    HWND window;
    int rc;

    /* Last in the list: a handler winemetalgl.dll left behind runs first. */
    if (!AddVectoredExceptionHandler( 0, continue_test_exception )) return 100;

    if ((rc = load_and_free( "0", "msacm32.dll", FALSE ))) return 10 + rc;
    printf( "WINEMETALGL_UNLOAD_OK\n" );
    fflush( stdout );

    if ((rc = load_and_free( "1", "avifil32.dll", TRUE ))) return 30 + rc;
    /* Through the import table UpscaleGL patched. */
    if (!(window = CreateWindowExA( 0, "STATIC", "WineMetalGL unload", WS_POPUP, 0, 0, 64, 64, 0, 0, 0, 0 ))) return 50;
    if (!GetClientRect( window, &rect ) || rect.right != 64 || rect.bottom != 64) return 51;
    DestroyWindow( window );
    printf( "WINEMETALGL_UNLOAD_HOOKED_OK\n" );
    return 0;
}
