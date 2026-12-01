# steambridge: a LinuxHost game on the arm64 Steam

A game under `wine -linuxhost` runs in another wineserver (an x86-64 Linux Wine in LKD) than the Steam client, which
runs on the arm64 MetalSharp Wine. Steam's client IPC is Windows named objects and handles, so the game cannot see that
Steam. `steambridge.exe` carries Steam's IPC between the two over a localhost TCP connection, without knowing any Steam
interface:

    steambridge.exe host <port>
        next to the real Steam (prefix-steam, arm64 Wine)
    steambridge.exe fake <host:port> [--user <ActiveUser>] [--appid <id>] -- <program> [args]
        in the LinuxHost prefix; starts the program and serves until every process it started has exited

Prototype, not wired into the app or the LinuxHost front end yet. Build (x86-64 MinGW):

    x86_64-w64-mingw32-gcc -O1 -Wall -o steambridge.exe steambridge.c -lws2_32
    x86_64-w64-mingw32-gcc -O1 -o probe.exe probe.c -lntdll
    x86_64-w64-mingw32-gcc -O1 -o apitest.exe apitest.c

## How it works

Steam's handshake and stream are in `PROTOCOL.md`. In short:

- **fake** poses as steam.exe in the game's wineserver:
  - `HKCU\Software\Valve\Steam\ActiveProcess` names it.
  - It creates `Steam3Master_SharedMem{File,Lock,Connect}` and answers each client handshake the way Steam does
    (its own pipes and event, duplicated into the client).
- **host** does the client handshake with the real steam.exe for each TCP connection. It relays the pipe bytes both
  ways.

## What it takes (found with ELDEN RING, 2026-11-29)

- **Pids in the hello.** The client's first message (type 9) names its pid and thread. host rewrites them with its
  own, which are live in Steam's wineserver.
- **steamclient64.dll loaded.** Steam answers the hello only from a process that has steamclient64.dll loaded, so host
  loads it.
- **Signals as given.** Each side sets an event once per frame it writes, and the reader on the other side does a
  blocking read when the event is set (`PROTOCOL.md`). The relay never sets an event by itself: it watches the
  writer's event on each side and passes every signal over the socket, in order with the bytes. Signalling after each
  write, as the first version did, left Steam's shared IPC thread in a read on the game's pipe: Steam went stale and
  the game stalled at random points or never got its callbacks.
- **Frame heads in one write.** The reader takes the 4-byte length with one read.
- **A handshake that waits.** Steam can take seconds to answer the master handshake, and a client that dies in it
  keeps the master lock. host waits up to 30 s, and finishes a request it finds half done.
- **Launcher process trees.** EAC's start_protected_game.exe starts the game and exits. fake keeps serving until the
  job object that holds everything it started is empty.
- **steam_appid.txt.** The EOS bootstrapper starts the game without the environment fake gives it (`SteamAppId`), so
  `SteamAPI_RestartAppIfNecessary` relaunched the game through a steam.exe in the LinuxHost prefix. A
  `steam_appid.txt` with the app id in the game folder stops that; the app should write one for LinuxHost launches,
  or pass the variable another way.

## Status

- ELDEN RING (`start_protected_game.exe` under LinuxHost, Mullion lane) loads into the game:
  - EAC loads in its linux64 mode: `Easy Anti-Cheat successfully loaded in-game`.
  - Steam shows the game running. App id, SteamID, ownership, DLC, language, stats and achievements all work through
    the bridge.
  - It goes online: the encrypted app ticket request, its callback and the ticket cross the bridge, and the game
    holds its connection to the game server (2026-11-30).
- Steam counts host's process as the game. Steam's Stop button ends that process, not the game in LinuxHost.
- Saves: Steam Cloud syncs ELDEN RING's saves from the arm64 prefix only. A LinuxHost run writes its own.
- `probe.c`: the handshake capture tool. `apitest.c`: SteamAPI_Init and a few calls with a game's own
  steam_api64.dll, used to test the bridge.
