/* UpscaleGL leaves the processes of Microsoft's WebView2 alone (issue #124):
 * this program has its window functions replaced when winemetalgl.dll loads,
 * and a copy of it named msedgewebview2.exe does not. */
#include <windows.h>
#include <stdio.h>
#include <string.h>

/* Loads WineMetalGL: opengl32.dll forwards to winemetalgl.dll, which loads
 * with the first function asked for. */
static __attribute__((noinline)) HMODULE load_winemetalgl(void)
{
    HMODULE opengl32 = LoadLibraryA( "opengl32.dll" );

    if (!opengl32 || !GetProcAddress( opengl32, "wglCreateContext" )) return NULL;
    return GetModuleHandleA( "winemetalgl.dll" );
}

/* Whether UpscaleGL's replacements are in this program's import table: its
 * GetProcAddress returns them for the functions it replaces. A function of
 * its own, so that the import is read after the module loaded. */
static __attribute__((noinline)) BOOL imports_are_hooked( HMODULE winemetalgl )
{
    HMODULE owner = NULL;
    FARPROC proc = GetProcAddress( GetModuleHandleA( "user32.dll" ), "GetClientRect" );

    return proc && GetModuleHandleExA( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (const char *)proc, &owner ) && owner == winemetalgl;
}

int main( int argc, char **argv )
{
    char self[MAX_PATH], dir[MAX_PATH], copy[MAX_PATH], command[MAX_PATH + 32];
    STARTUPINFOA startup = {sizeof(startup)};
    PROCESS_INFORMATION process;
    HMODULE winemetalgl;
    DWORD code = 99;

    SetEnvironmentVariableA( "WINEMETALGL_EMULATE_MODES", "1" );
    SetEnvironmentVariableA( "WINEMETALGL_UPSCALE", NULL );
    if (!(winemetalgl = load_winemetalgl())) return 9;
    if (argc > 1 && !strcmp( argv[1], "--webview2" )) return imports_are_hooked( winemetalgl );

    if (!imports_are_hooked( winemetalgl )) return 10;
    if (!GetModuleFileNameA( NULL, self, sizeof(self) ) || !GetTempPathA( sizeof(dir), dir )) return 11;
    snprintf( copy, sizeof(copy), "%swmgl-webview2-%u", dir, (unsigned int)GetCurrentProcessId() );
    if (!CreateDirectoryA( copy, NULL )) return 12;
    strcpy( dir, copy );
    strcat( copy, "\\msedgewebview2.exe" );
    if (!CopyFileA( self, copy, FALSE )) return 13;
    snprintf( command, sizeof(command), "\"%s\" --webview2", copy );
    if (!CreateProcessA( copy, command, NULL, NULL, FALSE, 0, NULL, NULL, &startup, &process )) return 14;
    WaitForSingleObject( process.hProcess, INFINITE );
    GetExitCodeProcess( process.hProcess, &code );
    CloseHandle( process.hThread );
    CloseHandle( process.hProcess );
    DeleteFileA( copy );
    RemoveDirectoryA( dir );
    if (code) return 20 + (int)code;
    printf( "WINEMETALGL_UPSCALE_WEBVIEW2_OK\n" );
    return 0;
}
