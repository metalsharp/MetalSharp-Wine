<img src="../images/game-jolt.svg" alt="" width="100%">

# Game Jolt, itch.io and other downloads

How to play games that come as a download instead of through a store's launcher.

## In the MetalSharp app

- **Game Jolt:** open the **Game Jolt** page, click **Browse Game Jolt** and download a game. Click **Back to Library**, select it and click **Play**.
- **Anything else:** open the **Windows Programs** page, click **Install Program** and pick the `.exe` or `.msi`.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/downloads
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/downloads
export WINEMSYNC=1 GRAPHICS_BACKEND=dxmt
```

Make the prefix once:

```bash
"$WINE" wineboot -i
```

## 2. Download the Windows version

Pick the **Windows** download on the game's page. If there is a Mac version, use that instead: it needs no Wine.

Only run games from people you trust. A Windows program in Wine can read and change your files, as a Mac app can.

## 3. Play

**A `.zip`:** double-click it in Finder to unpack it, then start the game from its folder:

```bash
cd ~/Downloads/MyGame && "$WINE" Game.exe
```

**A setup program:** run it, then start the game from where it was installed:

```bash
"$WINE" ~/Downloads/setup.exe
```

**An `.msi`:**

```bash
"$WINE" msiexec /i ~/Downloads/setup.msi
```

To keep a graphics lane or other settings with the game, see [Settings for one game](../OPTIONS.md#settings-for-one-game).

## If something goes wrong

| Problem | Try |
|---|---|
| The game says a file is missing | Unpack the whole `.zip` first, and start the game from its own folder |
| The game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
| An old OpenGL game runs too fast | `WINEMETALGL_MAX_FRAME_RATE=60` ([OpenGL options](../OPTIONS.md#opengl)) |
