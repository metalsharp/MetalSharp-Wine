<img src="../images/steam.svg" alt="" width="100%">

# Steam

How to install Windows Steam and play its games with MetalSharp Wine.

## In the MetalSharp app

1. Open the **Steam** page and click **Start Steam**, then sign in.
2. Install a Windows game in Steam.
3. Select the game, pick a graphics lane if you want a different one, and click **Play**.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/steam
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/steam
export WINEMSYNC=1 GRAPHICS_BACKEND=dxmt
```

## 2. Install Steam

Make the prefix:

```bash
"$WINE" wineboot -i
```

Run Steam's installer, which comes with MetalSharp Wine:

```bash
"$WINE" "${WINE%/MacOS/wine}/share/metalsharp/steam/SteamSetup.exe"
```

Keep the default folder. On its first start, Steam downloads its update before the sign-in window opens.

## 3. Start Steam

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Steam" && "$WINE" steam.exe
```

Sign in, then install a game as you would on Windows.

## 4. Play

Click **Play** in Steam. To start a game from Terminal instead, leave Steam open and use the number in the game's store page address:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Steam" && "$WINE" steam.exe steam://run/620
```

## Change one game's graphics lane

Steam's games start with the settings Steam was started with, so `GRAPHICS_BACKEND` on the `steam://run` command does not reach the game. Put it in a settings file beside the game's `.exe`:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Steam/steamapps/common/Portal 2"
mkdir -p .metalsharp && echo "GRAPHICS_BACKEND=vkd3d" > .metalsharp/launch.env
```

Then start the game again. See [Settings for one game](../OPTIONS.md#settings-for-one-game) for what else can go in that file.

## Keep games on another drive

1. In Steam, open **Settings > Storage**.
2. Add a drive, and pick a folder under `Z:\Volumes\`. `Z:` is your whole Mac, so an external drive named `Games` is `Z:\Volumes\Games`.

## Easy Anti-Cheat games

Games whose Easy Anti-Cheat supports Linux run on the Linux engine, with Steam open. See [Steam games on the Linux engine](../ANTI-CHEAT.md#steam-games).

## If something goes wrong

| Problem | Try |
|---|---|
| Steam does not open, or its window stays empty | [Quit everything in the prefix](../USAGE.md#quit-everything), then start Steam again |
| A game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
| A game says Steam is not running | Start Steam first, from the same `WINEPREFIX` |
