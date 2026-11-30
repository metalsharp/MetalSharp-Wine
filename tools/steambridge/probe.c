/* steamipc probe: connects to the running Steam the way steam_api64.dll does, and prints what that takes.
 *  1. HKCU\Software\Valve\Steam\ActiveProcess
 *  2. Steam's named objects in \Sessions\N\BaseNamedObjects and \BaseNamedObjects
 *  3. LoadLibrary(SteamClientDll64), CreateInterface("SteamClient020"), CreateSteamPipe, ConnectToGlobalUser,
 *     with this process's handle table diffed after each step (type, name, granted access)
 *  4. the first bytes of every section handle that appeared, and of the named mappings
 * No app id is set. Releases the user and the pipe at the end. */
#include <windows.h>
#include <winternl.h>
#include <stdio.h>
#include <stdint.h>

typedef LONG NTSTATUS_;
typedef NTSTATUS_(NTAPI *NtQuerySystemInformation_t)(ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS_(NTAPI *NtQueryObject_t)(HANDLE, ULONG, PVOID, ULONG, PULONG);
typedef NTSTATUS_(NTAPI *NtOpenDirectoryObject_t)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES);
typedef NTSTATUS_(NTAPI *NtQueryDirectoryObject_t)(HANDLE, PVOID, ULONG, BOOLEAN, BOOLEAN, PULONG, PULONG);
typedef void(NTAPI *RtlInitUnicodeString_t)(PUNICODE_STRING, PCWSTR);

static NtQuerySystemInformation_t pNtQuerySystemInformation;
static NtQueryObject_t pNtQueryObject;
static NtOpenDirectoryObject_t pNtOpenDirectoryObject;
static NtQueryDirectoryObject_t pNtQueryDirectoryObject;
static RtlInitUnicodeString_t pRtlInitUnicodeString;

typedef struct {
    PVOID Object;
    ULONG_PTR UniqueProcessId;
    ULONG_PTR HandleValue;
    ULONG GrantedAccess;
    USHORT CreatorBackTraceIndex;
    USHORT ObjectTypeIndex;
    ULONG HandleAttributes;
    ULONG Reserved;
} HANDLE_EX;
typedef struct {
    ULONG_PTR NumberOfHandles;
    ULONG_PTR Reserved;
    HANDLE_EX Handles[1];
} HANDLE_INFO_EX;

typedef struct { UNICODE_STRING Name, Type; } DIR_ENTRY;

#define MAXH 4096
static ULONG_PTR seen[MAXH];
static int nseen;

static void describe(HANDLE h, char *type, int tn, char *name, int nn) {
    static __attribute__((aligned(16))) BYTE buf[4096];
    ULONG len;
    type[0] = name[0] = 0;
    if (pNtQueryObject(h, 2 /*ObjectTypeInformation*/, buf, sizeof buf, &len) >= 0) {
        UNICODE_STRING *u = (UNICODE_STRING *)buf;
        WideCharToMultiByte(CP_UTF8, 0, u->Buffer, u->Length / 2, type, tn - 1, NULL, NULL);
        type[u->Length / 2 < tn - 1 ? u->Length / 2 : tn - 1] = 0;
    }
    if (pNtQueryObject(h, 1 /*ObjectNameInformation*/, buf, sizeof buf, &len) >= 0) {
        UNICODE_STRING *u = (UNICODE_STRING *)buf;
        int n = WideCharToMultiByte(CP_UTF8, 0, u->Buffer, u->Length / 2, name, nn - 1, NULL, NULL);
        name[n > 0 ? n : 0] = 0;
    }
}

static void dump_bytes(const char *what, const BYTE *p, SIZE_T n) {
    printf("    %s:", what);
    for (SIZE_T i = 0; i < n; i++) {
        if (i % 32 == 0) printf("\n      %04zx ", i);
        printf("%02x ", p[i]);
    }
    printf("\n");
}

static void dump_section(HANDLE h) {
    MEMORY_BASIC_INFORMATION mbi;
    BYTE *v = MapViewOfFile(h, FILE_MAP_READ, 0, 0, 0);
    if (!v) { printf("    (no view: %lu)\n", GetLastError()); return; }
    VirtualQuery(v, &mbi, sizeof mbi);
    printf("    view size %#zx\n", (size_t)mbi.RegionSize);
    dump_bytes("first bytes", v, mbi.RegionSize < 256 ? mbi.RegionSize : 256);
    UnmapViewOfFile(v);
}

/* step 0 records the table; later steps print the handles that are new since the previous one */
static void handles(const char *step, int record_only) {
    ULONG size = 1 << 20, len = 0;
    HANDLE_INFO_EX *info = NULL;
    NTSTATUS_ st;
    for (;;) {
        info = realloc(info, size);
        st = pNtQuerySystemInformation(64 /*SystemExtendedHandleInformation*/, info, size, &len);
        if (st == (NTSTATUS_)0xC0000004) { size *= 2; continue; }
        break;
    }
    if (st < 0) { printf("[%s] handle list failed %#lx\n", step, (unsigned long)st); free(info); return; }
    DWORD me = GetCurrentProcessId();
    printf("[%s] new handles in this process:\n", step);
    for (ULONG_PTR i = 0; i < info->NumberOfHandles; i++) {
        HANDLE_EX *e = &info->Handles[i];
        if (e->UniqueProcessId != me) continue;
        int known = 0;
        for (int k = 0; k < nseen; k++) known |= seen[k] == e->HandleValue;
        if (known) continue;
        if (nseen < MAXH) seen[nseen++] = e->HandleValue;
        if (record_only) continue;
        char type[64], name[512];
        describe((HANDLE)e->HandleValue, type, sizeof type, name, sizeof name);
        printf("  %#06zx %-12s access %#010lx %s\n", (size_t)e->HandleValue, type, e->GrantedAccess, name);
        if (!strcmp(type, "Section")) dump_section((HANDLE)e->HandleValue);
    }
    free(info);
}

static void list_dir(const WCHAR *path) {
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    HANDLE dir;
    pRtlInitUnicodeString(&us, path);
    InitializeObjectAttributes(&oa, &us, 0, NULL, NULL);
    if (pNtOpenDirectoryObject(&dir, 0x0001 /*DIRECTORY_QUERY*/, &oa) < 0) { printf("  (cannot open %ls)\n", path); return; }
    static __attribute__((aligned(16))) BYTE buf[1 << 16];
    ULONG ctx = 0, len;
    BOOLEAN first = TRUE;
    printf("objects in %ls with 'team' in the name:\n", path);
    while (pNtQueryDirectoryObject(dir, buf, sizeof buf, FALSE, first, &ctx, &len) >= 0) {
        first = FALSE;
        for (DIR_ENTRY *e = (DIR_ENTRY *)buf; e->Name.Buffer; e++) {
            if (!wcsstr(e->Name.Buffer, L"team") && !wcsstr(e->Name.Buffer, L"TEAM")) continue;
            printf("  %-12.*ls %.*ls\n", e->Type.Length / 2, e->Type.Buffer, e->Name.Length / 2, e->Name.Buffer);
        }
    }
    CloseHandle(dir);
}

static void active_process(char *dll64, DWORD dlln) {
    HKEY k;
    dll64[0] = 0;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\Valve\\Steam\\ActiveProcess", 0, KEY_READ, &k)) { printf("no ActiveProcess key\n"); return; }
    printf("HKCU\\Software\\Valve\\Steam\\ActiveProcess:\n");
    for (DWORD i = 0;; i++) {
        char vn[256], data[1024];
        DWORD vl = sizeof vn, dl = sizeof data - 1, type;
        if (RegEnumValueA(k, i, vn, &vl, NULL, &type, (BYTE *)data, &dl)) break;
        if (type == REG_DWORD) printf("  %s = %#lx (%lu)\n", vn, *(DWORD *)data, *(DWORD *)data);
        else { data[dl] = 0; printf("  %s = %s\n", vn, data); }
        if (!_stricmp(vn, "SteamClientDll64") && type == REG_SZ) lstrcpynA(dll64, data, dlln);
    }
    RegCloseKey(k);
}

typedef void *(__cdecl *CreateInterface_t)(const char *, int *);

/* watches Steam3Master_SharedMemFile and both master events while the pipe is created: every change of the section's
 * bytes, and each time the lock or connect event is seen signaled (a peek: WaitForSingleObject(…, 0) on an auto-reset
 * event would consume it, so only the section is polled, the events are opened with SYNCHRONIZE for the log only) */
static volatile LONG watching = 1;
static DWORD WINAPI watch_master(void *arg) {
    (void)arg;
    HANDLE m = OpenFileMappingA(FILE_MAP_READ, FALSE, "Steam3Master_SharedMemFile");
    const volatile BYTE *v = m ? MapViewOfFile(m, FILE_MAP_READ, 0, 0, 0x1000) : NULL;
    if (!v) { printf("watch: no master view\n"); return 0; }
    static BYTE prev[0x1000], cur[0x1000];
    memcpy(prev, (const void *)v, sizeof prev);
    LARGE_INTEGER f, t0, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    int changes = 0;
    while (watching && changes < 400) {
        memcpy(cur, (const void *)v, sizeof cur);
        if (memcmp(cur, prev, sizeof cur)) {
            QueryPerformanceCounter(&t);
            printf("watch %8.3f ms:", (double)(t.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
            for (int i = 0; i < 0x1000; i += 4)
                if (memcmp(cur + i, prev + i, 4)) { printf(" [%03x]=%08x", i, *(uint32_t *)(cur + i)); changes++; }
            printf("\n");
            memcpy(prev, cur, sizeof prev);
        }
    }
    printf("watch: final section:\n");
    for (int i = 0; i < 0x100; i += 4) if (*(uint32_t *)(cur + i)) printf("  [%03x]=%08x\n", i, *(uint32_t *)(cur + i));
    return 0;
}

int main(void) {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    pNtQuerySystemInformation = (void *)GetProcAddress(nt, "NtQuerySystemInformation");
    pNtQueryObject = (void *)GetProcAddress(nt, "NtQueryObject");
    pNtOpenDirectoryObject = (void *)GetProcAddress(nt, "NtOpenDirectoryObject");
    pNtQueryDirectoryObject = (void *)GetProcAddress(nt, "NtQueryDirectoryObject");
    pRtlInitUnicodeString = (void *)GetProcAddress(nt, "RtlInitUnicodeString");
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("probe pid %lu\n", GetCurrentProcessId());

    char dll[1024];
    active_process(dll, sizeof dll);
    DWORD sid = 0;
    ProcessIdToSessionId(GetCurrentProcessId(), &sid);
    WCHAR sess[64];
    swprintf(sess, 64, L"\\Sessions\\%lu\\BaseNamedObjects", sid);
    list_dir(sess);
    list_dir(L"\\BaseNamedObjects");

    {
        HANDLE m = OpenFileMappingA(FILE_MAP_READ, FALSE, "Steam3Master_SharedMemFile");
        printf("Steam3Master_SharedMemFile before connecting:\n");
        if (m) { dump_section(m); CloseHandle(m); } else printf("    (open failed %lu)\n", GetLastError());
    }
    handles("start", 1);
    if (!dll[0]) return 1;
    HMODULE sc = LoadLibraryExA(dll, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!sc) { printf("LoadLibrary %s: %lu\n", dll, GetLastError()); return 1; }
    handles("after LoadLibrary steamclient64", 0);
    CreateInterface_t ci = (CreateInterface_t)GetProcAddress(sc, "CreateInterface");
    int rc = 0;
    void **client = ci ? ci("SteamClient020", &rc) : NULL;
    printf("CreateInterface(SteamClient020) = %p rc %d\n", (void *)client, rc);
    if (!client) return 1;
    handles("after CreateInterface", 0);
    void **vt = *(void ***)client;
    typedef int32_t (*CreateSteamPipe_t)(void *);
    typedef BOOL (*BReleaseSteamPipe_t)(void *, int32_t);
    typedef int32_t (*ConnectToGlobalUser_t)(void *, int32_t);
    typedef void (*ReleaseUser_t)(void *, int32_t, int32_t);
    HANDLE w = CreateThread(NULL, 0, watch_master, NULL, 0, NULL);
    Sleep(200);
    int32_t pipe = ((CreateSteamPipe_t)vt[0])(client);
    Sleep(200);
    watching = 0;
    WaitForSingleObject(w, 2000);
    printf("CreateSteamPipe = %d\n", pipe);
    handles("after CreateSteamPipe", 0);
    int32_t user = pipe ? ((ConnectToGlobalUser_t)vt[2])(client, pipe) : 0;
    printf("ConnectToGlobalUser = %d\n", user);
    handles("after ConnectToGlobalUser", 0);
    if (user) ((ReleaseUser_t)vt[4])(client, pipe, user);
    if (pipe) printf("BReleaseSteamPipe = %d\n", ((BReleaseSteamPipe_t)vt[1])(client, pipe));
    handles("after release", 0);
    return 0;
}
