<img src="images/anti-cheat.svg" alt="" width="100%">

# Easy Anti-Cheat games

Some games' anti-cheat runs on Windows and Linux, but not under Wine on macOS. Easy Anti-Cheat in Rocket League is one. `wine -linuxhost` runs such a game on MetalSharp Wine's **Linux engine**: a Wine built for x86-64 Linux that runs in native macOS processes, with no virtual machine. The anti-cheat then takes its Linux path, as it does under Proton.

- It needs the **arm64 app**. The x86_64 app does not have the Linux engine.
- It only helps games whose developer has turned on Easy Anti-Cheat's Linux support.
- Anti-cheat that needs a Windows driver, such as Riot Vanguard, does not run.

**In the MetalSharp app,** this is one switch: **Game Settings > Runtime > EAC**. Start the game's store and sign in first.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## Steam games

The game uses the Windows Steam you already run, with your account. Steam shows it running, and its **Stop** button ends it.

1. Start [Steam](stores/steam.md) as usual and sign in. Leave it open: the game is refused when Steam is closed.
2. Start the game with `-linuxhost`, with the number from its store page address:

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/steam
LINUXHOST_TWIN_PREFIX=1 LINUXHOST_EAC=1 LINUXHOST_STEAM_APPID=1245620 \
  "$WINE" -linuxhost "$WINEPREFIX/drive_c/Program Files (x86)/Steam/steamapps/common/ELDEN RING/Game/eldenring.exe"
```

## Epic games

The launcher stays on the normal Wine, signed in, and hands the game to the Linux engine when you click **Launch**.

Put this in a file named `launch.env`, in a folder named `.metalsharp` beside the `.exe` that Epic starts. The last line is the game's install folder, as a Mac path with no quotes:

```ini
METALSHARP_LINUXHOST_HANDOFF=1
LINUXHOST_EAC=1
LINUXHOST_TWIN_PREFIX=1
METALSHARP_INSTALL_DIR=/Users/me/Games/epic/drive_c/Program Files/Epic Games/MyGame
```

Then start the game from the [Epic Games Launcher](stores/epic-games.md).

### With legendary

[legendary](https://github.com/legendary-gl/legendary) and other launchers that only take a path to Wine can use `wine-linuxhost`:

```bash
legendary launch APPNAME --wine /Applications/MetalSharp-Wine.app/Contents/MacOS/wine-linuxhost --wine-prefix ~/Games/epic-linux
```

## Other games

```bash
WINEPREFIX=~/Games/my-linux-prefix "$WINE" -linuxhost ~/Games/MyGame/Game.exe
```

## Prefixes

A prefix belongs to one side. The Linux engine makes its own, and refuses one the normal Wine made. Do not use the normal Wine on a Linux engine prefix either.

`LINUXHOST_TWIN_PREFIX=1` takes care of this. You name your normal prefix, and the game runs in its twin, `<prefix>-linuxhost`, which is made on first use. Saves in `Documents`, `Saved Games` and `AppData` are the same folders in both.

The first start unpacks the engine into `~/.metalsharp/linuxhost`, which takes about a minute. A new prefix takes about another minute.

## Graphics

Set `GRAPHICS_BACKEND` as usual:

| Value | Runs |
|---|---|
| `neptune` (default) | Direct3D 11 and 12 on Mullion |
| `d3dmetal` | Direct3D 11 and 12 on Apple's D3DMetal, on macOS 27 and later |
| `dxvk` | Direct3D 8 to 11 |
| `vkd3d` | Direct3D 12, and what `dxvk` runs |
| `wine` | Wine's own Direct3D on WineMetalGL |

OpenGL runs on WineMetalGL, and Vulkan on MoltenVK.

## Options

| Variable | What it does |
|---|---|
| `LINUXHOST_EAC=1` | Starts the game through its anti-cheat launcher (`start_protected_game.exe`) when it has one, beside the game or above it in its install folder. |
| `LINUXHOST_TWIN_PREFIX=1` | Runs the game in the twin of the prefix you name. |
| `LINUXHOST_STEAM_APPID` | The Steam number of the game. Connects it to your Steam. |
| `LINUXHOST_STEAM_PREFIX` | Steam's prefix, when you use a separate Linux engine prefix instead of a twin. |
| `LINUXHOST_LOG` | The folder for logs. Default: `~/.metalsharp/logs/linuxhost`. |
| `LINUXHOST_CACHE` | The folder the engine is unpacked into. Default: `~/.metalsharp/linuxhost`. |
| `WINE_LINUXHOST=1` | The same as `-linuxhost`. |

`WINEDEBUG`, `WINEDLLOVERRIDES`, `LC_ALL`, and the `DXVK_`, `VKD3D_` and `MESA_` variables also reach the game. The `FEX_` and `MULLION_` ones on the [options page](OPTIONS.md) do not.

Wine's tools work too, for example `"$WINE" -linuxhost winecfg` and `"$WINE" -linuxhost wineserver -k`.

## If something goes wrong

| Problem | Try |
|---|---|
| The game is refused right after a force quit | Wait a minute. Some games' servers refuse a new session until the old one times out. |
| A Steam game says Steam is not running | Start Steam in the normal Wine first, and sign in |
| `-linuxhost` refuses the prefix | Add `LINUXHOST_TWIN_PREFIX=1`, or use another `WINEPREFIX` |
