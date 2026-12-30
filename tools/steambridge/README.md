<img src="../../docs/images/steambridge.svg" alt="" width="100%">

# steambridge: a LinuxHost game on the arm64 Steam

A game under `wine -linuxhost` runs in another wineserver (an x86-64 Linux Wine in LKD) than the Steam client, which
runs on the arm64 MetalSharp Wine. Steam's client IPC is Windows named objects and handles, so the game cannot see that
Steam. `steambridge.exe` carries Steam's IPC between the two over a localhost TCP connection, without knowing any Steam
interface:

    steambridge.exe host <port> [--once]
        next to the real Steam (prefix-steam, arm64 Wine); --once: for one game, it exits when that game has ended
    steambridge.exe fake <host:port> [--user <ActiveUser>] [--appid <id>] -- <program> [args]
        in the LinuxHost prefix; starts the program and serves until every process it started has exited

The LinuxHost front end runs both for a Steam game (`LINUXHOST_STEAM_APPID`, scripts/linux-engine/linuxhost), from
`lib/linuxhost/wine/share/steambridge/steambridge.exe`, which scripts/stage-linuxhost.sh builds. MetalSharp sets that
for a game whose EAC switch is on. By hand:

Build (x86-64 MinGW):

    x86_64-w64-mingw32-gcc -O1 -Wall -o steambridge.exe steambridge.c -lws2_32
    x86_64-w64-mingw32-gcc -O1 -o probe.exe probe.c -lntdll
    x86_64-w64-mingw32-gcc -O1 -o apitest.exe apitest.c

## How it works

Steam's handshake and stream are in [`PROTOCOL.md`](PROTOCOL.md). In short:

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
  blocking read when the event is set ([`PROTOCOL.md`](PROTOCOL.md)). The relay never sets an event by itself: it watches the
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
- Steam counts host's process as the game. The two ends keep a control connection for the game's life:
  - Steam's Stop button ends host, the connection drops, and fake ends the game (the job it started).
  - When the game ends, or the whole LinuxHost session is killed, the connection drops the other way and host
    (`--once`) exits, so Steam shows the game stopped.
  - host also sends the logged-in account (`ActiveUser`) over it, read live from Steam's registry.
- Saves: a LinuxHost prefix that is the twin of the arm64 one (`LINUXHOST_TWIN_PREFIX`) uses that prefix's own
  profile folders (AppData's three, Documents, Saved Games), so a game finds the saves Steam Cloud syncs there.
- Some starts stalled just after the game connected (VRChat's black window, two of three starts): the relay read a large
  frame's head before Steam had signalled and then sent the whole frame ahead of the signal, which the game waits for
  before it reads. Fixed 2026-12-14: the relay looks at the writer's event before every read.
- `relaytest.c`: the relay alone, between a writer and a reader that behave as Steam's do. `relaytest.exe 800 late`
  makes the writer signal late and got stuck in most runs before that fix.
- `probe.c`: the handshake capture tool. `apitest.c`: SteamAPI_Init and a few calls with a game's own
  steam_api64.dll, used to test the bridge.
