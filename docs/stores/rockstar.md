<img src="../images/rockstar.svg" alt="" width="100%">

# Rockstar Games Launcher

How to install the Rockstar Games Launcher and play its games with MetalSharp Wine.

**Own the game on Steam or Epic?** Install and start it from [Steam](steam.md) or [Epic Games](epic-games.md). It installs the Rockstar launcher itself on its first start, in that store's prefix.

## In the MetalSharp app

1. Set up Steam in MetalSharp first. The Rockstar launcher goes in the same prefix.
2. Open the **Rockstar** page and click **Install**. Keep the launcher's default folder.
3. Click **Launch**, sign in, and install a game to drive `R:`.
4. Select the game and click **Play**.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/rockstar
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/rockstar
export WINEMSYNC=1 GRAPHICS_BACKEND=d3dmetal
```

## 2. Install the launcher

Make the prefix:

```bash
"$WINE" wineboot -i
```

Download the [Rockstar Games Launcher](https://gamedownloads.rockstargames.com/public/installer/Rockstar-Games-Launcher.exe), then run it:

```bash
"$WINE" ~/Downloads/Rockstar-Games-Launcher.exe
```

Keep the default folder.

## 3. Start the launcher

```bash
cd "$WINEPREFIX/drive_c/Program Files/Rockstar Games/Launcher" && "$WINE" Launcher.exe
```

Sign in and install a game. The launcher itself always runs on Mullion, whichever lane you set.

## 4. Play

Click **Play** in the launcher.

## Change one game's graphics lane

Games start with the settings the launcher was started with. To change one game, put a settings file beside its `.exe`:

```bash
cd "$WINEPREFIX/drive_c/Program Files/Rockstar Games/Grand Theft Auto V"
mkdir -p .metalsharp && echo "GRAPHICS_BACKEND=d3dmetal" > .metalsharp/launch.env
```

See [Settings for one game](../OPTIONS.md#settings-for-one-game).

## Keep games on another drive

This makes an external drive `R:`:

```bash
ln -s /Volumes/MyDrive "$WINEPREFIX/dosdevices/r:"
```

Restart the launcher, then pick a folder on `R:` when you install a game.

## If something goes wrong

| Problem | Try |
|---|---|
| The launcher does not open | [Quit everything in the prefix](../USAGE.md#quit-everything), then start it again |
| "Failed to connect to the Rockstar Games Library Service" on the x86_64 app | Update MetalSharp Wine. Version 13.0 and later are fixed. |
| A game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
