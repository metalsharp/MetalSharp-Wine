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
- **Write shape.** Steam needs each frame written as steamclient writes it: the 5-byte head (u32 length, u8 type) in
  one write, then the payload in writes of at most 8 KiB, with the event set after each. Merged writes leave Steam
  silent at a random point (`GetAppID`, the hello). The relay rebuilds that shape whatever the reads merged.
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
  - It starts in offline mode ("failed to connect online"). It never asks Steam for a login ticket, so the failure is
    before that, in its own connection to FromSoftware's servers from inside LKD. Not traced to the end yet.
- Steam counts host's process as the game. Steam's Stop button ends that process, not the game in LinuxHost.
- Saves: Steam Cloud syncs ELDEN RING's saves from the arm64 prefix only. A LinuxHost run writes its own.
- `probe.c`: the handshake capture tool. `apitest.c`: SteamAPI_Init and a few calls with a game's own
  steam_api64.dll, used to test the bridge.
