/* steambridge: a game in one wineserver talks to the Steam client in another.
 *
 *   steambridge.exe host <port>
 *     Next to the real Steam (arm64 Wine). Each TCP connection becomes one Steam IPC connection: the client handshake
 *     with steam.exe through Steam3Master_SharedMem{File,Lock,Connect}, then the pipe bytes relayed both ways.
 *
 *   steambridge.exe fake <host:port> [-- program args...]
 *     In the game's wineserver (LinuxHost). Poses as steam.exe: ActiveProcess names this process, the master objects are
 *     created here, and each handshake from a game's steamclient64.dll is answered the way Steam answers it (Steam's
 *     pipes and event duplicated into the client). Each connection is relayed to the host side. With a program, it is
 *     started as a child (same wineserver) and the bridge ends with it.
 *
 * Master section (u32): [00] reply valid, [04] state 0 idle / 1 request / 2 reply / 3 taken, [08] steam pid,
 * [0c] client pid, [10] pipe the client reads, [14] pipe the client writes, [18] client event (in Steam), [1c] event the
 * client waits on, [20] 1 when the client's own duplicates into Steam are used, 0 when Steam's into the client are.
 * See PROTOCOL.md. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define MASTER "Steam3Master"
typedef volatile uint32_t *Sec;

static void logf_(const char *fmt, ...) {
    va_list a;
    va_start(a, fmt);
    SYSTEMTIME t;
    GetLocalTime(&t);
    fprintf(stderr, "[steambridge %02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
}
#define LOG(...) logf_(__VA_ARGS__)

/* ---- relay: one pipe pair + event <-> one socket ---- */
typedef struct {
    SOCKET s;
    HANDLE rd, wr; /* our ends: we read what the other side wrote, we write what it reads */
    HANDLE ev;     /* the event the other end of our pipes waits on: set when the far side's writer set its own */
    HANDLE ev_in;  /* the event the writer on our pipes sets: each signal crosses the socket as an empty chunk */
    const char *name;
    volatile LONG done;
    /* host side: rewrite the client's hello (patch_frames) */
    int patch, hdr_have, frame_left, frame_off, frame_type;
    unsigned char hdr[5];
    DWORD tid;
    /* sock_to_pipe: the frame being written (its head, then how much payload is left) */
    char head[5];
    int out_head, out_left;
} Relay;

static BOOL send_chunk(Relay *r, const char *buf, uint32_t n) {
    if (send(r->s, (char *)&n, 4, 0) != 4) return FALSE;
    for (uint32_t off = 0; off < n;) {
        int k = send(r->s, buf + off, (int)(n - off), 0);
        if (k <= 0) return FALSE;
        off += k;
    }
    return TRUE;
}

/* Steam's pipe writer (and steamclient's, the same class) sets its event once per frame, after the head and the first
 * 1 KiB of payload, and for some writes not at all; the reader resets the event and reads one whole frame, blocking.
 * A signal too many makes that reader block on an empty pipe: in Steam that is the IPC thread every client shares,
 * and Steam stops answering. So signals are not made here: each one the writer gives crosses the socket, as an empty
 * chunk, after the bytes written before it. */
#define SIGNAL_POINT (5 + 0x400) /* what the writer has written of a frame, at most, when it signals */

/* Read n bytes that are in the pipe and send them on. */
static BOOL forward(Relay *r, char *buf, DWORD n, uint64_t *total) {
    while (n) {
        DWORD k = 0;
        if (!ReadFile(r->rd, buf, n, &k, NULL) || !k) { LOG("%s: pipe read ended (%lu) after %llu bytes", r->name, GetLastError(), (unsigned long long)*total); return FALSE; }
        *total += k;
        if (getenv("STEAMBRIDGE_VERBOSE")) { char h[100] = ""; for (DWORD i = 0; i < k && i < 32; i++) sprintf(h + 3 * i, "%02x ", (unsigned char)buf[i]); LOG("%s: pipe->sock %lu bytes: %s", r->name, k, h); }
        if (!send_chunk(r, buf, k)) { LOG("%s: socket send failed %d", r->name, WSAGetLastError()); return FALSE; }
        n -= k;
    }
    return TRUE;
}

static BOOL forward_signal(Relay *r) {
    if (getenv("STEAMBRIDGE_VERBOSE")) LOG("%s: pipe->sock signal", r->name);
    if (send_chunk(r, NULL, 0)) return TRUE;
    LOG("%s: socket send failed %d", r->name, WSAGetLastError());
    return FALSE;
}

/* A signal comes after its frame's head and first 1 KiB, and the writer may then block on the rest until the reader
 * takes it: the signal follows the bytes that were in the pipe when it was seen, and goes before what comes later.
 *
 * The relay can read a frame's head before the writer has signalled, so it looks at the event before every read, not
 * only when the pipe is empty. A large frame otherwise goes ahead of its own signal: the far relay blocks on the full
 * pipe of a reader that still waits for the signal, which is in the socket behind the frame, and the game hangs.
 * The peek comes before the look: with no signal yet, none of the bytes it counted came after one. */
static DWORD WINAPI pipe_to_sock(void *p) {
    Relay *r = p;
    char buf[0x2000];
    uint64_t total = 0;
    BOOL unmarked = FALSE; /* without the writer's event (its duplicate failed): bytes sent since the last signal */
    for (;;) {
        DWORD avail = 0;
        BOOL signalled = FALSE;
        if (!PeekNamedPipe(r->rd, NULL, 0, NULL, &avail, NULL)) goto ended;
        if (r->ev_in) signalled = WaitForSingleObject(r->ev_in, avail ? 0 : 2) == WAIT_OBJECT_0;
        if (signalled) {
            ResetEvent(r->ev_in);
            if (!PeekNamedPipe(r->rd, NULL, 0, NULL, &avail, NULL)) goto ended;
            if (!forward(r, buf, avail < SIGNAL_POINT ? avail : SIGNAL_POINT, &total) || !forward_signal(r)) break;
        } else if (avail) {
            if (!forward(r, buf, avail < sizeof buf ? avail : sizeof buf, &total)) break;
            unmarked = !r->ev_in;
        } else {
            /* every batch of bytes counts as signalled */
            if (unmarked && !forward_signal(r)) break;
            unmarked = FALSE;
            if (r->done) break;
            if (!r->ev_in) Sleep(2);
        }
        continue;
    ended:
        LOG("%s: pipe ended (%lu) after %llu bytes", r->name, GetLastError(), (unsigned long long)total);
        break;
    }
    shutdown(r->s, SD_SEND);
    InterlockedExchange(&r->done, 1);
    return 0;
}

/* Frames toward Steam are u32 length (type byte included), u8 type, payload. Type 9, the client's hello, names the
 * client's pid and thread: in Steam's wineserver they must be ours (the game's mean nothing there). */
static int patch_frames(Relay *r, char *buf, int n) {
    if (!r->patch) return n;
    for (int i = 0; i < n; i++) {
        if (r->hdr_have < 5) {
            r->hdr[r->hdr_have++] = (unsigned char)buf[i];
            if (r->hdr_have == 5) {
                r->frame_left = (int)(*(uint32_t *)r->hdr) - 1;
                r->frame_off = 0;
                r->frame_type = r->hdr[4];
                if (r->frame_left <= 0) r->hdr_have = 0;
            }
            continue;
        }
        if (r->frame_type == 9) {
            /* payload: u32 1, u32 pid, u32 tid */
            uint32_t v = 0;
            if (r->frame_off >= 4 && r->frame_off < 8) v = GetCurrentProcessId(), buf[i] = (char)(v >> (8 * (r->frame_off - 4)));
            else if (r->frame_off >= 8 && r->frame_off < 12) v = r->tid, buf[i] = (char)(v >> (8 * (r->frame_off - 8)));
            if (r->frame_off == 11) LOG("%s: hello rewritten to pid %lu tid %lu", r->name, GetCurrentProcessId(), r->tid);
        }
        r->frame_off++;
        if (--r->frame_left == 0) r->hdr_have = 0;
    }
    return n;
}

static int recv_all(SOCKET s, char *p, int n) {
    int got = 0;
    while (got < n) {
        int k = recv(s, p + got, n - got, 0);
        if (k <= 0) return got ? -1 : k;
        got += k;
    }
    return got;
}

static BOOL write_pipe(Relay *r, const char *p, int n) {
    for (int off = 0; off < n;) {
        DWORD k = 0;
        if (!WriteFile(r->wr, p + off, n - off, &k, NULL)) { LOG("%s: pipe write failed %lu", r->name, GetLastError()); return FALSE; }
        off += k;
    }
    return TRUE;
}



static DWORD WINAPI sock_to_pipe(void *p) {
    Relay *r = p;
    char buf[0x2000];
    uint64_t total = 0;
    for (;;) {
        uint32_t len = 0;
        int n = recv_all(r->s, (char *)&len, 4);
        if (n == 4 && !len) { /* the far writer's signal */
            if (getenv("STEAMBRIDGE_VERBOSE")) LOG("%s: sock->pipe signal", r->name);
            if (r->ev) SetEvent(r->ev);
            continue;
        }
        if (n == 4) n = len <= sizeof buf ? recv_all(r->s, buf, (int)len) : -1;
        if (n > 0 && (uint32_t)n != len) n = -1;
        if (n > 0) patch_frames(r, buf, n);
        if (n <= 0) { LOG("%s: socket closed after %llu bytes", r->name, (unsigned long long)total); break; }
        total += n;
        if (getenv("STEAMBRIDGE_VERBOSE")) { char h[100] = ""; for (int i = 0; i < n && i < 32; i++) sprintf(h + 3 * i, "%02x ", (unsigned char)buf[i]); LOG("%s: sock->pipe %d bytes: %s", r->name, n, h); }
        /* The reader takes a frame's u32 length with one ReadFile and fails on a short one, so the 5-byte head (u32
         * length, u8 type) reaches the pipe in one write, whatever the reads on the other side merged or split. */
        for (int i = 0; i < n;) {
            if (r->out_head < 5) {
                r->head[r->out_head++] = buf[i++];
                if (r->out_head == 5) {
                    r->out_left = (int)(*(uint32_t *)r->head) - 1;
                    if (!write_pipe(r, r->head, 5)) goto out;
                    if (r->out_left <= 0) r->out_head = 0;
                }
                continue;
            }
            int k = n - i < r->out_left ? n - i : r->out_left;
            if (k > 0x2000) k = 0x2000;
            if (!write_pipe(r, buf + i, k)) goto out;
            i += k;
            r->out_left -= k;
            if (r->out_left == 0) r->out_head = 0;
        }
    }
out:
    CloseHandle(r->wr);
    InterlockedExchange(&r->done, 1);
    return 0;
}

static void run_relay(Relay *r) {
    HANDLE t[2] = {CreateThread(NULL, 0, pipe_to_sock, r, 0, NULL), CreateThread(NULL, 0, sock_to_pipe, r, 0, NULL)};
    WaitForMultipleObjects(2, t, FALSE, INFINITE);
    /* one direction ended: end the connection */
    closesocket(r->s);
    CloseHandle(r->rd);
    WaitForMultipleObjects(2, t, TRUE, 3000);
    LOG("%s: connection closed", r->name);
}

/* ---- host side: the client handshake with the real Steam ---- */
static BOOL connect_real_steam(HANDLE *rd, HANDLE *wr, HANDLE *ev_mine, HANDLE *ev_theirs) {
    char n[260];
    snprintf(n, sizeof n, "%s_SharedMemLock", MASTER);
    HANDLE lock = OpenEventA(SYNCHRONIZE, FALSE, n);
    snprintf(n, sizeof n, "%s_SharedMemConnect", MASTER);
    HANDLE conn = OpenEventA(EVENT_MODIFY_STATE, FALSE, n);
    snprintf(n, sizeof n, "%s_SharedMemFile", MASTER);
    HANDLE map = OpenFileMappingA(FILE_MAP_WRITE, FALSE, n);
    if (!lock || !conn || !map) { LOG("host: Steam's master objects are not there (is Steam running?) %lu", GetLastError()); return FALSE; }
    BOOL ok = FALSE;
    Sec m = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0x1000);
    if (!m) { LOG("host: master view %lu", GetLastError()); goto close; }
    if (WaitForSingleObject(lock, 5000) & ~WAIT_ABANDONED) {
        /* A client that died in the handshake keeps the lock: Steam gives it back only on state 3. Finish that
         * request for it (wait for Steam's answer, then take it), and the lock comes back. */
        LOG("host: master lock timeout, state %u from pid %u: finishing that request", m[1], m[3]);
        for (int waited = 0; m[1] == 1 && waited < 30000; waited += 100) { SetEvent(conn); Sleep(100); }
        if (m[1] == 2) { m[1] = 3; SetEvent(conn); }
        if (WaitForSingleObject(lock, 10000) & ~WAIT_ABANDONED) { LOG("host: master lock still held (state %u)", m[1]); goto unmap; }
    }
    if (m[1]) LOG("host: master state %u at start", m[1]);
    /* Our side of the connection, as steamclient builds it: two events and two pipes, duplicated into Steam. */
    HANDLE evA = CreateEventA(NULL, TRUE, FALSE, NULL); /* ours: we set it after writing; Steam waits on it and resets it once it has looked */
    HANDLE evB = CreateEventA(NULL, FALSE, FALSE, NULL); /* Steam sets it after writing */
    HANDLE c2s_rd, c2s_wr, s2c_rd, s2c_wr;
    CreatePipe(&s2c_rd, &s2c_wr, NULL, 0x2000);
    CreatePipe(&c2s_rd, &c2s_wr, NULL, 0x2000);
    m[6] = 0xffffffff;
    m[4] = m[5] = 0;
    m[3] = GetCurrentProcessId();
    HANDLE steam = OpenProcess(PROCESS_DUP_HANDLE, FALSE, m[2]);
    BOOL dups = FALSE;
    if (steam) {
        HANDLE o1 = INVALID_HANDLE_VALUE, o2 = INVALID_HANDLE_VALUE, o3 = INVALID_HANDLE_VALUE, o4 = INVALID_HANDLE_VALUE;
        BOOL a = DuplicateHandle(GetCurrentProcess(), evB, steam, &o1, 0x1f0003, FALSE, 0);
        m[7] = a ? (uint32_t)(uintptr_t)o1 : 0xffffffff;
        BOOL b = DuplicateHandle(GetCurrentProcess(), evA, steam, &o2, 0x1f0003, FALSE, 0);
        m[6] = b ? (uint32_t)(uintptr_t)o2 : 0xffffffff;
        BOOL c = DuplicateHandle(GetCurrentProcess(), s2c_wr, steam, &o3, GENERIC_WRITE, FALSE, 0);
        m[5] = c ? (uint32_t)(uintptr_t)o3 : 0xffffffff;
        BOOL d = DuplicateHandle(GetCurrentProcess(), c2s_rd, steam, &o4, GENERIC_READ, FALSE, 0);
        m[4] = d ? (uint32_t)(uintptr_t)o4 : 0xffffffff;
        dups = a && b && c && d;
        CloseHandle(steam);
    }
    m[8] = dups ? 1 : 0;
    m[1] = 1;
    SetEvent(conn);
    /* Steam can take seconds to notice the Connect event: signal it again while waiting */
    int waited = 0;
    for (; m[1] != 2 && waited < 30000; waited += 25) { Sleep(25); if (waited % 100 == 75) SetEvent(conn); }
    if (m[1] != 2) { LOG("host: Steam did not answer the handshake (state %u)", m[1]); goto unmap; }
    if (waited > 200) LOG("host: Steam answered the handshake after %d ms", waited);
    if (m[8]) {
        /* Steam uses the handles we gave it */
        *rd = s2c_rd; *wr = c2s_wr;
        CloseHandle(s2c_wr); CloseHandle(c2s_rd);
        *ev_theirs = evB;
        LOG("host: connected, Steam took our pipes");
    } else {
        /* Steam gave us its own: drop ours */
        CloseHandle(s2c_rd); CloseHandle(s2c_wr); CloseHandle(c2s_rd); CloseHandle(c2s_wr); CloseHandle(evB);
        *rd = (HANDLE)(uintptr_t)m[4];
        *wr = (HANDLE)(uintptr_t)m[5];
        *ev_theirs = (HANDLE)(uintptr_t)m[7];
        LOG("host: connected, Steam's pipes rd %#x wr %#x event %#x", m[4], m[5], m[7]);
    }
    *ev_mine = evA;
    m[1] = 3;
    SetEvent(conn);
    ok = TRUE;
unmap:
    UnmapViewOfFile((void *)m);
close:
    CloseHandle(lock); CloseHandle(conn); CloseHandle(map);
    return ok;
}

/* Each connection starts with a word that says what it is: a client's pipes (CONN_RELAY), or the fake's control
 * connection (CONN_CONTROL), which carries nothing and stands for the game. It ends when the game, or the whole
 * LinuxHost session, has ended: a host started for one game (--once) then exits, and Steam, which counts this
 * process as the game, shows the game stopped. The other way, Steam's Stop button ends this process, the control
 * connection drops, and the fake ends the game. */
#define CONN_RELAY   0xfffffffeu
#define CONN_CONTROL 0xffffffffu
static int host_once;

static DWORD WINAPI host_conn(void *p) {
    SOCKET s = (SOCKET)(uintptr_t)p;
    static volatile LONG ids;
    char name[32];
    uint32_t kind = 0;
    if (recv_all(s, (char *)&kind, 4) != 4) { closesocket(s); return 0; }
    if (kind == CONN_CONTROL) {
        char c;
        /* the account logged in here, for the fake's ActiveProcess: read live from Steam's registry */
        DWORD user = 0, size = sizeof user;
        RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam\\ActiveProcess", "ActiveUser", RRF_RT_REG_DWORD, NULL, &user, &size);
        /* ...and whether Steam is there at all: without it the game must not start */
        char lock_name[260];
        snprintf(lock_name, sizeof lock_name, "%s_SharedMemLock", MASTER);
        HANDLE lock = OpenEventA(SYNCHRONIZE, FALSE, lock_name);
        uint32_t answer[2] = {user, lock != NULL};
        if (lock) CloseHandle(lock);
        send(s, (char *)answer, sizeof answer, 0);
        LOG("host: the game's control connection is here (Steam user %#lx, Steam %s)", user, answer[1] ? "running" : "not running");
        while (recv(s, &c, 1, 0) > 0) ;
        LOG("host: the game has ended%s", host_once ? ": leaving, so Steam shows it stopped" : "");
        closesocket(s);
        if (host_once) ExitProcess(0);
        return 0;
    }
    if (kind != CONN_RELAY) { LOG("host: a connection of an unknown kind %#x", kind); closesocket(s); return 0; }
    snprintf(name, sizeof name, "host#%ld", InterlockedIncrement(&ids));
    HANDLE rd, wr, mine, theirs;
    if (!connect_real_steam(&rd, &wr, &mine, &theirs)) { closesocket(s); return 0; }
    Relay r = {.s = s, .rd = rd, .wr = wr, .ev = mine, .ev_in = theirs, .name = name, .patch = 1, .tid = GetCurrentThreadId()};
    run_relay(&r);
    return 0;
}

static int host_main(int port) {
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    BOOL one = TRUE;
    setsockopt(l, SOL_SOCKET, SO_REUSEADDR, (char *)&one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 16)) { LOG("host: cannot listen on 127.0.0.1:%d (%d)", port, WSAGetLastError()); return 1; }
    LOG("host: listening on 127.0.0.1:%d", port);
    /* Steam answers the hello only from a process that has steamclient64.dll loaded */
    {
        HMODULE m = LoadLibraryExA("C:\\Program Files (x86)\\Steam\\steamclient64.dll", NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
        LOG("host: steamclient64.dll loaded at %p", (void *)m);
    }
    for (;;) {
        SOCKET s = accept(l, NULL, NULL);
        if (s == INVALID_SOCKET) continue;
        int nd = 1;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&nd, sizeof nd);
        CloseHandle(CreateThread(NULL, 0, host_conn, (void *)(uintptr_t)s, 0, NULL));
    }
}

/* ---- fake side: steam.exe for the game's steamclient64.dll ---- */
static char peer_host[128];
static int peer_port;

static SOCKET dial_host(void) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    char port[16];
    snprintf(port, sizeof port, "%d", peer_port);
    if (getaddrinfo(peer_host, port, &hints, &res)) return INVALID_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connect(s, res->ai_addr, (int)res->ai_addrlen)) { LOG("fake: cannot reach %s:%d (%d)", peer_host, peer_port, WSAGetLastError()); closesocket(s); s = INVALID_SOCKET; }
    freeaddrinfo(res);
    if (s != INVALID_SOCKET) {
        int nd = 1;
        uint32_t kind = CONN_RELAY;
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (char *)&nd, sizeof nd);
        if (send(s, (char *)&kind, 4, 0) != 4) { closesocket(s); s = INVALID_SOCKET; }
    }
    return s;
}

/* The control connection (see host_conn): when it drops, the Steam side is gone, by Steam's Stop button or with
 * Steam itself, and the game ends with it. */
static HANDLE fake_job;
static DWORD WINAPI fake_control(void *p) {
    SOCKET s = (SOCKET)(uintptr_t)p;
    char c;
    while (recv(s, &c, 1, 0) > 0) ;
    LOG("fake: the Steam side is gone (Steam's Stop, or Steam ended): ending the game");
    if (fake_job) TerminateJobObject(fake_job, 1);
    ExitProcess(1);
    return 0;
}

typedef struct { SOCKET s; HANDLE rd, wr, ev, ev_in; DWORD client; } FakeConn;

static DWORD WINAPI fake_conn(void *p) {
    FakeConn *c = p;
    char name[32];
    snprintf(name, sizeof name, "fake:pid%lu", c->client);
    Relay r = {.s = c->s, .rd = c->rd, .wr = c->wr, .ev = c->ev, .ev_in = c->ev_in, .name = name};
    run_relay(&r);
    free(c);
    return 0;
}

static const char *active_user_arg;
static DWORD host_active_user; /* from the host, over the control connection */
static DWORD host_steam_running;

static void set_active_process(void) {
    HKEY k;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, "Software\\Valve\\Steam\\ActiveProcess", 0, NULL, 0, KEY_WRITE | KEY_READ, NULL, &k, NULL)) { LOG("fake: cannot write ActiveProcess"); return; }
    DWORD pid = GetCurrentProcessId();
    RegSetValueExA(k, "pid", 0, REG_DWORD, (BYTE *)&pid, sizeof pid);
    const char *dll64 = "C:\\Program Files (x86)\\Steam\\steamclient64.dll", *dll = "C:\\Program Files (x86)\\Steam\\steamclient.dll";
    RegSetValueExA(k, "SteamClientDll64", 0, REG_SZ, (const BYTE *)dll64, (DWORD)strlen(dll64) + 1);
    RegSetValueExA(k, "SteamClientDll", 0, REG_SZ, (const BYTE *)dll, (DWORD)strlen(dll) + 1);
    RegSetValueExA(k, "Universe", 0, REG_SZ, (const BYTE *)"Public", 7);
    /* ActiveUser: the logged-in account, which the host reads from Steam's registry and sends over the control
     * connection; --user or STEAMBRIDGE_ACTIVE_USER names another */
    const char *u = active_user_arg ? active_user_arg : getenv("STEAMBRIDGE_ACTIVE_USER");
    DWORD user = u ? strtoul(u, NULL, 0) : host_active_user;
    if (user) RegSetValueExA(k, "ActiveUser", 0, REG_DWORD, (BYTE *)&user, sizeof user);
    else LOG("fake: no Steam account is logged in on the host side");
    RegCloseKey(k);
    LOG("fake: ActiveProcess pid %lu", pid);
}

static DWORD WINAPI fake_server(void *arg) {
    (void)arg;
    SECURITY_DESCRIPTOR sd;
    InitializeSecurityDescriptor(&sd, SECURITY_DESCRIPTOR_REVISION);
    SetSecurityDescriptorDacl(&sd, TRUE, NULL, FALSE);
    SECURITY_ATTRIBUTES sa = {sizeof sa, &sd, FALSE};
    char n[260];
    snprintf(n, sizeof n, "%s_SharedMemFile", MASTER);
    HANDLE map = CreateFileMappingA(INVALID_HANDLE_VALUE, &sa, PAGE_READWRITE, 0, 0x1000, n);
    snprintf(n, sizeof n, "%s_SharedMemLock", MASTER);
    HANDLE lock = CreateEventA(&sa, FALSE, TRUE, n); /* auto-reset, free: a client takes it, we give it back */
    snprintf(n, sizeof n, "%s_SharedMemConnect", MASTER);
    HANDLE conn = CreateEventA(&sa, FALSE, FALSE, n);
    if (!map || !lock || !conn) { LOG("fake: cannot create the master objects %lu", GetLastError()); return 1; }
    if (GetLastError() == ERROR_ALREADY_EXISTS) LOG("fake: master objects already exist (a Steam in this wineserver?)");
    Sec m = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0x1000);
    memset((void *)m, 0, 0x1000);
    m[2] = GetCurrentProcessId();
    LOG("fake: serving %s", MASTER);
    for (;;) {
        WaitForSingleObject(conn, INFINITE);
        if (m[1] == 3) {
            /* the client took the reply */
            uint32_t pid = m[2];
            memset((void *)m, 0, 0x24);
            m[2] = pid;
            SetEvent(lock);
            continue;
        }
        if (m[1] != 1) { LOG("fake: connect with state %u, ignored", m[1]); continue; }
        DWORD client = m[3];
        HANDLE cp = OpenProcess(PROCESS_DUP_HANDLE, FALSE, client);
        SOCKET s = cp ? dial_host() : INVALID_SOCKET;
        if (s == INVALID_SOCKET) {
            LOG("fake: no connection for pid %lu (%s)", client, cp ? "host unreachable" : "cannot open the client");
            if (cp) CloseHandle(cp);
            /* no reply: the client gives up after 5 s and takes the failure; the lock is given back then */
            m[1] = 0;
            SetEvent(lock);
            continue;
        }
        /* Steam's way (what the real Steam did with Wine's clients): our pipes and event, duplicated into the client. */
        HANDLE c_rd, s_wr, s_rd, c_wr;
        CreatePipe(&c_rd, &s_wr, NULL, 0x2000); /* we write, the client reads */
        CreatePipe(&s_rd, &c_wr, NULL, 0x2000); /* the client writes, we read */
        HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL); /* set after we write; manual-reset as Steam's is, the client resets it */
        HANDLE o_rd = 0, o_wr = 0, o_ev = 0;
        BOOL ok = DuplicateHandle(GetCurrentProcess(), c_rd, cp, &o_rd, GENERIC_READ, FALSE, 0) &&
                  DuplicateHandle(GetCurrentProcess(), c_wr, cp, &o_wr, GENERIC_WRITE, FALSE, 0) &&
                  DuplicateHandle(GetCurrentProcess(), ev, cp, &o_ev, 0x1f0003, FALSE, 0);
        CloseHandle(cp);
        CloseHandle(c_rd);
        CloseHandle(c_wr);
        if (!ok) {
            LOG("fake: duplicating into pid %lu failed %lu", client, GetLastError());
            closesocket(s); CloseHandle(s_wr); CloseHandle(s_rd); CloseHandle(ev);
            m[1] = 0;
            SetEvent(lock);
            continue;
        }
        m[4] = (uint32_t)(uintptr_t)o_rd;
        m[5] = (uint32_t)(uintptr_t)o_wr;
        m[7] = (uint32_t)(uintptr_t)o_ev;
        m[8] = 0;
        m[0] = 1;
        m[1] = 2;
        LOG("fake: pid %lu connected (its rd %#x wr %#x event %#x)", client, m[4], m[5], m[7]);
        FakeConn *fc = malloc(sizeof *fc);
        /* the client's own "written" event, which it duplicated into this process (0x18) */
        HANDLE ev_in = (m[6] && m[6] != 0xffffffff) ? (HANDLE)(uintptr_t)m[6] : NULL;
        if (!ev_in) LOG("fake: pid %lu gave no event of its own", client);
        *fc = (FakeConn){.s = s, .rd = s_rd, .wr = s_wr, .ev = ev, .ev_in = ev_in, .client = client};
        CloseHandle(CreateThread(NULL, 0, fake_conn, fc, 0, NULL));
    }
}

static SOCKET dial_control(void) {
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM}, *res = NULL;
    char port[16];
    uint32_t kind = CONN_CONTROL;
    snprintf(port, sizeof port, "%d", peer_port);
    if (getaddrinfo(peer_host, port, &hints, &res)) return INVALID_SOCKET;
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (connect(s, res->ai_addr, (int)res->ai_addrlen) || send(s, (char *)&kind, 4, 0) != 4) { closesocket(s); s = INVALID_SOCKET; }
    freeaddrinfo(res);
    /* the host answers with the account logged in to Steam, and whether Steam is running */
    uint32_t answer[2] = {0, 0};
    if (s != INVALID_SOCKET && recv_all(s, (char *)answer, sizeof answer) != sizeof answer) { closesocket(s); s = INVALID_SOCKET; }
    host_active_user = answer[0];
    host_steam_running = answer[1];
    return s;
}

static int fake_main(const char *hostport, int argc, char **argv) {
    const char *colon = strrchr(hostport, ':');
    if (!colon) { LOG("fake: want host:port"); return 2; }
    snprintf(peer_host, sizeof peer_host, "%.*s", (int)(colon - hostport), hostport);
    peer_port = atoi(colon + 1);
    /* the host may still be starting (Wine, then steamclient64.dll) */
    SOCKET control = INVALID_SOCKET;
    for (int tries = 0; tries < 120 && (control = dial_control()) == INVALID_SOCKET; tries++) Sleep(250);
    if (control == INVALID_SOCKET) { LOG("fake: no bridge host at %s", hostport); return 3; }
    if (!host_steam_running) { LOG("fake: Steam is not running on the other side: the game is not started"); return 4; }
    set_active_process();
    CloseHandle(CreateThread(NULL, 0, fake_server, NULL, 0, NULL));
    if (argc <= 0) { Sleep(INFINITE); return 0; }
    /* the program, as a child in this wineserver; a Unix path (the LinuxHost front end gives /opt/game/...) becomes
     * a Z: path, and the program starts in its own folder */
    char cmd[4096] = "", dir[1024] = "";
    for (int i = 0; i < argc; i++) {
        char a[1024];
        if (argv[i][0] == '/') {
            snprintf(a, sizeof a, "Z:%s", argv[i]);
            for (char *c = a; *c; c++) if (*c == '/') *c = '\\';
        } else snprintf(a, sizeof a, "%s", argv[i]);
        if (i == 0) {
            snprintf(dir, sizeof dir, "%s", a);
            char *slash = strrchr(dir, '\\');
            if (slash) *slash = 0; else dir[0] = 0;
        }
        strncat(cmd, "\"", sizeof cmd - strlen(cmd) - 1);
        strncat(cmd, a, sizeof cmd - strlen(cmd) - 1);
        strncat(cmd, "\" ", sizeof cmd - strlen(cmd) - 1);
    }
    Sleep(300);
    STARTUPINFOA si = {sizeof si};
    PROCESS_INFORMATION pi;
    /* A launcher (EAC's start_protected_game.exe) starts the game and exits: everything the program starts stays in a
     * job, and the bridge serves until the job is empty. */
    HANDLE job = fake_job = CreateJobObjectA(NULL, NULL);
    CloseHandle(CreateThread(NULL, 0, fake_control, (void *)(uintptr_t)control, 0, NULL));
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, CREATE_SUSPENDED, NULL, dir[0] ? dir : NULL, &si, &pi)) { LOG("fake: cannot start %s (%lu)", cmd, GetLastError()); return 1; }
    if (!job || !AssignProcessToJobObject(job, pi.hProcess)) LOG("fake: no job object (%lu): serving until the program exits", GetLastError());
    ResumeThread(pi.hThread);
    LOG("fake: started pid %lu: %s", pi.dwProcessId, cmd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(pi.hProcess, &code);
    LOG("fake: program exited %lu", code);
    if (job) {
        JOBOBJECT_BASIC_ACCOUNTING_INFORMATION ai;
        DWORD last = ~0u;
        for (;;) {
            if (!QueryInformationJobObject(job, JobObjectBasicAccountingInformation, &ai, sizeof ai, NULL)) { LOG("fake: job query failed %lu", GetLastError()); break; }
            if (ai.ActiveProcesses != last) { LOG("fake: %lu processes left in the job", ai.ActiveProcesses); last = ai.ActiveProcesses; }
            if (!ai.ActiveProcesses) break;
            Sleep(1000);
        }
    }
    return (int)code;
}

int main(int argc, char **argv) {
    WSADATA w;
    WSAStartup(MAKEWORD(2, 2), &w);
    setvbuf(stderr, NULL, _IONBF, 0);
    if (argc >= 3 && !strcmp(argv[1], "host")) {
        host_once = argc >= 4 && !strcmp(argv[3], "--once");
        return host_main(atoi(argv[2]));
    }
    if (argc >= 3 && !strcmp(argv[1], "fake")) {
        int i = 3;
        for (; i + 1 < argc; i += 2) {
            if (!strcmp(argv[i], "--user")) active_user_arg = argv[i + 1];
            else if (!strcmp(argv[i], "--appid")) { SetEnvironmentVariableA("SteamAppId", argv[i + 1]); SetEnvironmentVariableA("SteamGameId", argv[i + 1]); }
            else break;
        }
        if (i < argc && !strcmp(argv[i], "--")) i++;
        return fake_main(argv[2], argc - i, argv + i);
    }
    fprintf(stderr, "usage: steambridge host <port> [--once] | steambridge fake <host:port> [--user <id>] [--appid <id>] [-- program args...]\n");
    return 2;
}
