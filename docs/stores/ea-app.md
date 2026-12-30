<img src="../images/ea-app.svg" alt="" width="100%">

# EA app

How to install the EA app and play its games with MetalSharp Wine.

> **Less tested than the other stores.** MetalSharp Wine has fixes for the EA app's window and its built-in browser, but we have no list of EA games that work, and the MetalSharp app has no EA page. Please [tell us](../REPORTING.md) what works and what does not.

If you own the game on Steam, try it from [Steam](steam.md) first.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/ea
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/ea
export WINEMSYNC=1 GRAPHICS_BACKEND=dxmt
```

## 2. Install the EA app

Make the prefix:

```bash
"$WINE" wineboot -i
```

Download the [EA app for Windows](https://origin-a.akamaihd.net/EA-Desktop-Client-Download/installer-releases/EAappInstaller.exe), then run it:

```bash
"$WINE" ~/Downloads/EAappInstaller.exe
```

Keep the default folder.

## 3. Start the EA app

```bash
cd "$WINEPREFIX/drive_c/Program Files/Electronic Arts/EA Desktop/EA Desktop" && "$WINE" EALauncher.exe
```

Sign in and install a game.

## 4. Play

Click **Play** in the EA app. Its games need it open and signed in.

## Change one game's graphics lane

Games start with the settings the EA app was started with. To change one game, put a settings file beside its `.exe`:

```bash
cd "$WINEPREFIX/drive_c/Program Files/EA Games/My Game"
mkdir -p .metalsharp && echo "GRAPHICS_BACKEND=d3dmetal" > .metalsharp/launch.env
```

See [Settings for one game](../OPTIONS.md#settings-for-one-game).

## Games that will not run

Games that use EA's own anti-cheat (EA Javelin), such as recent Battlefield and EA Sports FC games, need a Windows driver. Wine cannot run one.

## If something goes wrong

| Problem | Try |
|---|---|
| The EA app does not open, or its window stays empty | [Quit everything in the prefix](../USAGE.md#quit-everything), then start it again |
| A game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
