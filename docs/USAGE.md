# Using MetalSharp Wine

The [README](../README.md) has the commands to install the app, make a prefix and run a program on a graphics lane. This page has the rest.

## Running a program

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
```

```bash
WINEPREFIX=~/Games/my-prefix $WINE ~/Downloads/setup.exe
```

```bash
WINEPREFIX=~/Games/my-prefix $WINE "C:\\Program Files\\MyGame\\Game.exe"
```

Running from inside the game's folder also works, and helps some games find their files:

```bash
cd ~/Games/my-prefix/drive_c/Program\ Files/MyGame && WINEPREFIX=~/Games/my-prefix $WINE Game.exe
```

A new prefix (`wineboot -i`) takes a minute the first time. It comes with Wine Mono (.NET), Gecko and the core fonts already set up, and x86 programs run through FEX automatically.

## The Linux engine (`-linuxhost`)

Some games' anti-cheat runs only on Windows or Linux, not under Wine on macOS: Easy Anti-Cheat in Rocket League is one. `-linuxhost` runs such a game on MetalSharp Wine's Linux engine instead, a Wine built for x86-64 Linux that runs in native macOS processes, with no virtual machine. The anti-cheat then takes its Linux path, as under Proton.

```bash
WINEPREFIX=~/Games/rl-linux $WINE -linuxhost ~/Games/RocketLeague/Binaries/Win64/RocketLeague.exe
```

- It is the same app: `wine -linuxhost <program>`, a Wine named `wine-linuxhost` (`Contents/MacOS/wine-linuxhost`, for launchers that take only a Wine's path, like legendary's `--wine`), or `WINE_LINUXHOST=1`. Without them nothing changes.
- **A prefix belongs to one side.** The Linux engine makes its own prefixes, and refuses one the arm64 side made (and the arm64 side's Wine must not be used on a Linux engine prefix). Use a separate `WINEPREFIX` for `-linuxhost`.
- The first start unpacks the Linux root into `~/.metalsharp/linuxhost` (about a minute), and a new prefix takes another minute.
- Graphics: `GRAPHICS_BACKEND=neptune` (the default: Direct3D 11 and 12 on Mullion), `d3dmetal` (Direct3D 11 and 12 on Apple's D3DMetal, on macOS 27 and later), `dxvk` (Direct3D 8 to 11 on Vulkan) or `vkd3d` (and Direct3D 12 through VKD3D-Proton). OpenGL is WineMetalGL, Vulkan is Venus on MoltenVK.
- Wine's own commands work through it: `$WINE -linuxhost winecfg`, `regedit`, `reg`, `wineboot -u`, `wineserver -k`.
- `WINEDEBUG`, `WINEDLLOVERRIDES` (merged with the engine's own; a DLL you name wins), `LC_ALL` and the `DXVK_*`, `VKD3D_*` and `MESA_*` variables reach the game. Each session's log is in `~/.metalsharp/logs/linuxhost` (`LINUXHOST_LOG`).

### Steam games on the Linux engine

A Steam game on the Linux engine uses the Windows Steam you already run on the arm64 side: it is your account's, it goes online, and Steam shows it running.

1. Start Steam as usual, with the arm64 Wine, and sign in. Leave it running: with Steam closed the game is refused.
2. Start the game with `-linuxhost`, and give it the game's Steam app id:

```bash
WINEPREFIX=<Steam's prefix> LINUXHOST_TWIN_PREFIX=1 LINUXHOST_STEAM_APPID=1245620 LINUXHOST_EAC=1 \
  $WINE -linuxhost "<library>/steamapps/common/ELDEN RING/Game/eldenring.exe"
```

- `LINUXHOST_STEAM_APPID` is the number in the game's store page address. The engine writes `steam_appid.txt` beside the game and carries the game's Steam connection to your Steam.
- `LINUXHOST_TWIN_PREFIX=1` lets you name Steam's own prefix: the game runs in its twin, `<prefix>-linuxhost`, which the engine makes on first use. Saves in `Documents`, `Saved Games` and `AppData` are the same folders as the arm64 prefix's. Without it, use a separate Linux engine prefix and name Steam's with `LINUXHOST_STEAM_PREFIX`.
- `LINUXHOST_EAC=1` starts the game through its anti-cheat launcher (`start_protected_game.exe`) when it has one.
- Steam's Stop button ends the game. Wait a minute before starting a game again after force-quitting it: some games' servers refuse the new session until the old one has timed out.

In the MetalSharp app this is one switch: Game Settings > Runtime > EAC.

## Switches

Set these before the `$WINE` command, like `WINEPREFIX`.

* Direct3D: Mullion on Metal is the default. For x86_64 games, GRAPHICS_BACKEND=dxvk uses DXVK-macOS (D3D9/10/11 on MoltenVK) and GRAPHICS_BACKEND=vkd3d uses VKD3D-Proton (D3D12 on MoltenVK). GRAPHICS_BACKEND=wine uses Wine’s own wined3d.
* VKD3D-Proton: run it with WINEDEBUG=-all. With Wine's default debug channels, device creation can fail ("Lacking support for single texel alignment").
* OpenGL: WineMetalGL 4.6 is the default. OPENGL_BACKEND=wine switches back to Wine’s own.
* Sync: msync is on by default and is much faster than going through the wineserver. WINEMSYNC=0 turns it off.
* Memory ordering: FEX runs x86 code with its TSO emulation off by default, which games that hand data between threads with plain stores need (Red Dead Redemption 2 hangs without it). FEX_TSOENABLED=1 turns it on, which is slower for programs that don't need it.
* x87: 32-bit programs run x87 floating point in double precision by default, as under Rosetta; full 80-bit emulation is much slower (it made Ori's FMOD audio stutter). FEX_X87REDUCEDPRECISION=0 restores full precision for a program that needs it.
* Mouse: setting UseGCMouse to N (in HKCU\Software\Wine\Mac Driver) goes back to the old mouse input path if GCMouse raw input misbehaves in a game.
* Full screen for a game that only has a window with a title bar (EverQuest, for one): set NativeFullscreenCaptioned to y in HKCU\Software\Wine\Mac Driver, or in HKCU\Software\Wine\AppDefaults\game.exe\Mac Driver for that game only. When its window is as large as the screen, it goes to native full screen without its title bar. It is off by default.
* Cursor: a fullscreen game started by Steam or MetalSharp keeps the cursor inside its window. Windowed programs, launchers among them, leave it free. Cmd+left click in a window locks the cursor in it or frees it. METALSHARP_CONFINE_CURSOR=0 turns off the fullscreen default.
* Per game: a `.metalsharp/launch.local.env` file in the game's folder sets environment variables for that game (one `NAME=value` per line). MetalSharp never writes it, so it survives MetalSharp rewriting `launch.env`. An empty `.metalsharp/trace` file there turns on Wine's trace log for that folder's programs.
* Settings: WINEPREFIX=~/Games/my-prefix $WINE winecfg opens Wine’s settings.

### D3DMetal native shader cache budget (experimental)

If a game's compiled shaders keep falling out of Metal's file cache, try this in the
game's `.metalsharp/launch.local.env` and restart it. Start with the archive modes off
so you can measure the effect of the larger native cache on its own.

```ini
GRAPHICS_BACKEND=d3dmetal
METALSHARP_SHADER_CACHE_MB=2048
METALSHARP_PIPELINE_CACHE=0
```

Metal still owns the cache files, keys, eviction and invalidation. This setting alone
creates no extra pipeline archives and does no capture or serialization. It can help
when the working set exceeds 1 GiB. Cold builds and recompilation after an OS update
can still take time.

- Use a whole number from 1025 to 2048 MiB. Omit the setting or use `0` to restore
  Metal's usual budget on the next launch. Invalid values have no effect.
- The budget applies **separately** to each matching `functions` and `libraries` store
  under `d3dm/<program>/shaders.cache/`. Disk use can exceed the number you set.
  The archive limit below and the size of `archiveUsage.db` are independent.
- This uses a private CoreFSCache interface observed by
  [PhantomBladeZeroMacShaderOpt](https://github.com/tlzxsun/PhantomBladeZeroMacShaderOpt).
  It only adjusts the recognized 1 GiB configuration on macOS 27.2 through 27.x.
  Other budgets, backends and unrecognized layouts pass through. OS updates may
  break compatibility. Look for `metalsharp: shader cache:` on stderr. An open
  result of `0` confirms the request succeeded, without measuring cache hits.

### D3DMetal pipeline cache (experimental)

On macOS 26 or later, the native arm64 and x86_64 Wine builds can keep Metal pipelines
between launches. To try it for one game, put these lines in `.metalsharp/launch.local.env`
beside the game's executable and restart the game.

```ini
GRAPHICS_BACKEND=d3dmetal
METALSHARP_PIPELINE_CACHE=1
```

- Omit `METALSHARP_PIPELINE_CACHE` or set it to `0` to leave the cache off (default).
- `1` caches classic Metal pipelines only, including on GPTK 4. This is the recommended mode.
- `full` also enables Metal 4 archive lookup and capture. It can slow down compilation.
  Switch back to `1` if the game stalls. Other values leave the cache off.

The switch leaves the CPU emulator alone and does not apply to other graphics backends
or `-linuxhost`. It requires a full Wine build with the cache library. There is no GPTK or
CrossOver version check. Only the host Metal API availability matters for the cache.

The first run still compiles pipelines. Check stderr for `metalsharp: pipeline cache:`
and the directory under `$(getconf DARWIN_USER_CACHE_DIR)metalsharp-wine/pipelines/`.
The cache separates executable names, GPUs, OS versions and D3DMetal builds.
`METALSHARP_PIPELINE_CACHE_MAX_MB` sets the write limit per active folder (default 10240 MiB).
Classic mode leaves Metal 4 archives alone and excludes them from that limit. Whatever the limit,
the cache leaves at least 10 GB free on its disk and says so when that lowers it.
Pipelines are saved while the game runs, whenever it stops making them for about 10 seconds, so a
game that crashes or is force quit keeps them. Each save prints a summary to stderr.
Disabling the cache leaves existing files in place.

The [bundled source](../tools/d3dmetal-cache/pipeline_cache.mm) is adapted from
[MacGameFix #393](https://github.com/MathiasKowoll/MacGameFix/pull/393),
including [#392](https://github.com/MathiasKowoll/MacGameFix/pull/392). Its GPLv3 license,
source and build files ship in `share/licenses/d3dmetal-cache`. To check with a local GPTK
4.0 beta 4 installation, run `bash scripts/test-d3dmetal-cache.sh /absolute/path/to/D3DMetal.framework/Versions/A/D3DMetal`.
Pass `x86_64` as the second argument to test the x86_64 slice.
