<img src="images/reporting.svg" alt="" width="100%">

# Report a problem

## Where to report it

| The problem | Where |
|---|---|
| A game draws wrongly on **Mullion** | [dttdrv/mullion](https://github.com/dttdrv/mullion/issues) |
| A game draws wrongly on **VKD3D-Proton** or **DXVK** | [metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan/issues) |
| An OpenGL game draws wrongly on **WineMetalGL** | [metalsharp/WineMetalGL](https://github.com/metalsharp/WineMetalGL/issues) |
| The **MetalSharp app**: its library, store pages or settings | [metalsharp/MetalSharp](https://github.com/metalsharp/MetalSharp/issues) |
| Anything else | [metalsharp/MetalSharp-Wine](https://github.com/metalsharp/MetalSharp-Wine/issues) |

For a security problem, follow [SECURITY.md](../SECURITY.md) instead of opening an issue.

Questions are welcome on [Discord](https://discord.gg/H3YrTQ9ZJU).

## What to include

- Your Mac model and macOS version.
- The MetalSharp Wine version (`"$WINE" --version`), and which app: arm64 or x86_64.
- The game, and the store it is from.
- The graphics lane, and any options you set.
- What you did, what happened, and which lanes you tried.
- A log.

## Make a log

Start the game from Terminal and save what Wine prints:

```bash
cd "$WINEPREFIX/drive_c/Program Files/MyGame" && WINEDEBUG=+seh,+loaddll "$WINE" Game.exe > ~/Desktop/wine-log.txt 2>&1
```

For a game that a launcher starts, use [a trace file](OPTIONS.md#log-one-game) instead.

Some lanes have their own logs:

| Lane | Set | The log is in |
|---|---|---|
| Mullion | `MULLION_TRACE_GPU=1` | `~/Library/Logs/Mullion/<program>/` |
| VKD3D-Proton or DXVK | `METALSHARP_TRACE=gpu,memory,present` | `~/.metalsharp/logs/trace/<program>/` |
| OpenGL | `WINEMETALGL_LOG=2` | `~/Library/Logs/WineMetalGL/` |
| FEX (arm64 app) | `FEX_SILENTLOG=0` | What Wine prints |

> **Check a log before you post it.** Logs can hold your Mac user name, and a store's sign-in for a game. Remove anything after `-lp:`, `-uid`, `--session=`, `-AUTH_PASSWORD=` or the word `token`. Do not use `WINEDEBUG=+process` in a log you will share.
