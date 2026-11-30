/* apitest: Elden Ring's own steam_api64.dll, as the game starts it: SteamAPI_Init, then a few calls. Prints each step. */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
typedef int (__cdecl *Init_t)(void);
typedef void *(__cdecl *Utils_t)(void);
typedef uint32_t (__cdecl *GetAppID_t)(void *);
typedef void *(__cdecl *User_t)(void);
typedef uint64_t (__cdecl *GetSteamID_t)(void *);
typedef void *(__cdecl *Apps_t)(void);
typedef int (__cdecl *BIsSubscribed_t)(void *);
typedef void (__cdecl *Shutdown_t)(void);
static DWORD WINAPI watchdog(void *a) { (void)a; Sleep(20000); printf("apitest: still stuck after 20 s\n"); fflush(stdout); ExitProcess(3); }
int main(int argc, char **argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    SetEnvironmentVariableA("SteamAppId", "1245620");
    SetEnvironmentVariableA("SteamGameId", "1245620");
    HMODULE m = LoadLibraryA(argc > 1 ? argv[1] : "steam_api64.dll");
    if (!m) { printf("apitest: no steam_api64 (%lu)\n", GetLastError()); return 1; }
    Init_t init = (Init_t)GetProcAddress(m, "SteamAPI_Init");
    printf("apitest: SteamAPI_Init ...\n");
    int ok = init();
    printf("apitest: SteamAPI_Init = %d\n", ok);
    if (!ok) return 2;
    void *u = ((Utils_t)GetProcAddress(m, "SteamAPI_SteamUtils_v010"))();
    if (!u) u = ((Utils_t)GetProcAddress(m, "SteamUtils"))();
    printf("apitest: ISteamUtils %p\n", u);
    printf("apitest: GetAppID = %u\n", ((GetAppID_t)GetProcAddress(m, "SteamAPI_ISteamUtils_GetAppID"))(u));
    User_t uf = (User_t)GetProcAddress(m, "SteamAPI_SteamUser_v021"); void *us = uf ? uf() : NULL;
    if (us) printf("apitest: SteamID = %llu\n", (unsigned long long)((GetSteamID_t)GetProcAddress(m, "SteamAPI_ISteamUser_GetSteamID"))(us));
    Apps_t af = (Apps_t)GetProcAddress(m, "SteamAPI_SteamApps_v008"); void *ap = af ? af() : NULL;
    if (ap) printf("apitest: BIsSubscribed = %d\n", ((BIsSubscribed_t)GetProcAddress(m, "SteamAPI_ISteamApps_BIsSubscribed"))(ap));
    ((Shutdown_t)GetProcAddress(m, "SteamAPI_Shutdown"))();
    printf("apitest: done\n");
    return 0;
}
