<img src="images/usage.svg" alt="" width="100%">

# Run a program

How to run a Windows program from Terminal. For a store's games, start with its page in the [README](../README.md#play-games-from-a-store).

These commands need `WINE` and `WINEPREFIX` set first, as in [Install](INSTALL.md#use-it-on-its-own):

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/my-prefix
```

## Run an installer

```bash
"$WINE" ~/Downloads/setup.exe
```

For an `.msi`:

```bash
"$WINE" msiexec /i ~/Downloads/setup.msi
```

## Run an installed program

Start it from its own folder, which helps it find its files:

```bash
cd "$WINEPREFIX/drive_c/Program Files/MyGame" && "$WINE" Game.exe
```

A Windows path works too. Keep it in single quotes:

```bash
"$WINE" 'C:\Program Files\MyGame\Game.exe'
```

Options for the program go at the end, for example `"$WINE" Game.exe -windowed`.

## Graphics lanes

A lane is the graphics engine a program runs on. Set `GRAPHICS_BACKEND` on the command to pick one:

```bash
GRAPHICS_BACKEND=vkd3d "$WINE" Game.exe
```

| `GRAPHICS_BACKEND` | Lane | Runs |
|---|---|---|
| `dxmt` | Mullion | Direct3D 10, 11 and 12, and Direct3D 9 on the arm64 app |
| `vkd3d` | VKD3D-Proton, with DXVK | Direct3D 12, and Direct3D 3 to 11 |
| `dxvk` | DXVK | Direct3D 3 to 11 |
| `d3dmetal` | Apple's D3DMetal | Direct3D 10, 11 and 12, in 64-bit programs |
| `wine` | Wine's own Direct3D | Direct3D 1 to 11, on WineMetalGL |

- **Without `GRAPHICS_BACKEND`,** the arm64 app uses `dxmt` and the x86_64 app uses `wine`. On the x86_64 app, always set a lane for games.
- **OpenGL games** use WineMetalGL (OpenGL 1.0 to 4.6) on any lane.
- **Where to start:** `dxmt` for a newer game, and `vkd3d` for a Direct3D 8 or older one. Direct3D 9 games run on both in the arm64 app, and on `vkd3d` in the x86_64 app. If a game does not start or draws wrongly, try the others.
- **What each lane runs on** is in [Features](FEATURES.md#graphics).

### The x86_64 app below macOS 27

D3DMetal and Mullion need these settings on macOS 15 and 26. MetalSharp sets them itself; on its own, run this first:

```bash
export D3DMETAL_RUNTIME_DIR="${WINE%/MacOS/wine}/share/metalsharp/runtime/d3dmetal-gptk3"
export MULLION_CONFIG="mullion.shaderMetalVersion=320"
export DXVK_CONFIG="d3d9.shaderModel = 3"
```

## Keep settings with a game

To give one game its own lane and options, however it is started, put them in a file beside it. See [Settings for one game](OPTIONS.md#settings-for-one-game).

## Quit everything

This closes every program in the prefix. Anything not saved is lost:

```bash
"${WINE%/wine}/wineserver" -k
```

## Wine's tools

| Command | What it opens |
|---|---|
| `"$WINE" winecfg` | Wine's settings: Windows version, drives, DLL overrides |
| `"$WINE" regedit` | The registry |
| `"$WINE" uninstaller` | The programs you can uninstall |
| `"$WINE" taskmgr` | The running programs |
| `"$WINE" --version` | Nothing: it prints the version |

## Where files are

| In Windows | On your Mac |
|---|---|
| `C:\` | `drive_c` in the prefix folder |
| `Z:\` | Your whole Mac, so `Z:\Volumes` has your external drives |
| Documents, Desktop, Downloads, Music, Pictures, Videos | The same folders in your home folder |

To give a folder or drive its own letter:

```bash
ln -s /Volumes/MyDrive "$WINEPREFIX/dosdevices/y:"
```

## See also

- [Options and environment variables](OPTIONS.md)
- [Easy Anti-Cheat games](ANTI-CHEAT.md)
- [Report a problem](REPORTING.md)
