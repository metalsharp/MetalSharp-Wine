/* relaytest: the relay (steambridge.c) between a writer that does what Steam's pipe writer does and a reader that does
 * what steamclient's does (PROTOCOL.md, "Stream"), in one process.
 *
 *   x86_64-w64-mingw32-gcc -O1 -Wall -o relaytest.exe relaytest.c -lws2_32 -ladvapi32
 *   relaytest.exe [frames] [late]
 *
 * late: the writer waits before each signal, so the relay always reads the frame's head first. Exits 0 when every
 * frame arrived whole, 1 when the reader got something wrong, 2 when nothing moved for 3 s. */
#define main steambridge_main
#include "steambridge.c"
#undef main

static HANDLE to_relay_rd, to_relay_wr, to_reader_rd, to_reader_wr, ev_writer, ev_reader, got;
static volatile LONG frames_read, wrong;
static int frames = 2000, late;

static uint32_t frame_size(int i) {
    /* mostly small, some larger than the pipes (8 KiB) */
    static const uint32_t sizes[] = {12, 900, 1024, 1025, 60000, 40, 8192, 300, 23581, 200000, 1, 4096};
    return sizes[i % (sizeof sizes / sizeof *sizes)];
}

static void put(const char *p, DWORD n) {
    DWORD k;
    while (n) { if (!WriteFile(to_relay_wr, p, n, &k, NULL)) ExitProcess(3); p += k; n -= k; }
}

static DWORD WINAPI writer(void *arg) {
    static char payload[200000];
    (void)arg;
    for (int i = 0; i < frames; i++) {
        uint32_t n = frame_size(i), len = n + 1, first = n < 0x400 ? n : 0x400;
        char head[5];
        memcpy(head, &len, 4);
        head[4] = 2;
        memset(payload, i, n);
        put(head, 5);
        put(payload, first);
        if (late) Sleep(6);
        SetEvent(ev_writer);
        put(payload + first, n - first);
        WaitForSingleObject(got, INFINITE); /* a call waits for its answer */
    }
    return 0;
}

static BOOL take(char *p, DWORD n) {
    DWORD k;
    while (n) { if (!ReadFile(to_reader_rd, p, n < 0x400 ? n : 0x400, &k, NULL)) return FALSE; p += k; n -= k; }
    return TRUE;
}

static DWORD WINAPI reader(void *arg) {
    static char buf[200001];
    (void)arg;
    for (int i = 0; i < frames; i++) {
        uint32_t len = 0;
        DWORD k = 0;
        WaitForSingleObject(ev_reader, INFINITE);
        ResetEvent(ev_reader);
        if (!ReadFile(to_reader_rd, &len, 4, &k, NULL) || k != 4 || len != frame_size(i) + 1 || !take(buf, len) || buf[0] != 2 || buf[len - 1] != (char)i) {
            printf("frame %d: wrong (length %u, read %lu)\n", i, len, k);
            InterlockedExchange(&wrong, 1);
            return 1;
        }
        InterlockedIncrement(&frames_read);
        SetEvent(got);
    }
    return 0;
}

static DWORD WINAPI relay(void *r) { run_relay(r); return 0; }

int main(int argc, char **argv) {
    WSADATA w;
    struct sockaddr_in a = {.sin_family = AF_INET};
    int size = sizeof a, nd = 1;
    if (argc > 1) frames = atoi(argv[1]);
    late = argc > 2 && !strcmp(argv[2], "late");
    WSAStartup(MAKEWORD(2, 2), &w);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP), s1 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP), s2;
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 1) || getsockname(l, (struct sockaddr *)&a, &size) || connect(s1, (struct sockaddr *)&a, sizeof a)) return 3;
    s2 = accept(l, NULL, NULL);
    setsockopt(s1, IPPROTO_TCP, TCP_NODELAY, (char *)&nd, sizeof nd);
    setsockopt(s2, IPPROTO_TCP, TCP_NODELAY, (char *)&nd, sizeof nd);
    HANDLE back1_rd, back1_wr, back2_rd, back2_wr; /* the other direction, idle */
    CreatePipe(&to_relay_rd, &to_relay_wr, NULL, 0x2000);
    CreatePipe(&to_reader_rd, &to_reader_wr, NULL, 0x2000);
    CreatePipe(&back1_rd, &back1_wr, NULL, 0x2000);
    CreatePipe(&back2_rd, &back2_wr, NULL, 0x2000);
    ev_writer = CreateEventA(NULL, TRUE, FALSE, NULL);
    ev_reader = CreateEventA(NULL, TRUE, FALSE, NULL);
    got = CreateEventA(NULL, FALSE, FALSE, NULL);
    Relay near_ = {.s = s1, .rd = to_relay_rd, .wr = back1_wr, .ev_in = ev_writer, .name = "steam side"};
    Relay far_ = {.s = s2, .rd = back2_rd, .wr = to_reader_wr, .ev = ev_reader, .ev_in = CreateEventA(NULL, TRUE, FALSE, NULL), .name = "game side"};
    CreateThread(NULL, 0, relay, &near_, 0, NULL);
    CreateThread(NULL, 0, relay, &far_, 0, NULL);
    DWORD t0 = GetTickCount();
    HANDLE done = CreateThread(NULL, 0, reader, NULL, 0, NULL);
    CreateThread(NULL, 0, writer, NULL, 0, NULL);
    for (LONG last = -1; WaitForSingleObject(done, 3000) == WAIT_TIMEOUT; last = frames_read)
        if (last == frames_read) { printf("STUCK after %ld of %d frames\n", frames_read, frames); fflush(stdout); ExitProcess(2); }
    printf("%ld of %d frames in %lu ms%s\n", frames_read, frames, GetTickCount() - t0, wrong ? ": WRONG" : "");
    fflush(stdout);
    ExitProcess(wrong ? 1 : 0);
}
