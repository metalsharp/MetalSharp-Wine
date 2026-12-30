<img src="../images/battlenet.svg" alt="" width="100%">

# Battle.net

How to install Battle.net and play its games with MetalSharp Wine.

## In the MetalSharp app

1. Open the **Battle.net** page and click **Install**.
2. Pick where its games go. Keep the Battle.net app itself in its default `C:` folder.
3. Click **Launch**, sign in, and install a game to drive `Y:`.
4. Select the game and click **Play**.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/battlenet
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/battlenet
export WINEMSYNC=1 GRAPHICS_BACKEND=d3dmetal
```

## 2. Install Battle.net

Make the prefix:

```bash
"$WINE" wineboot -i
```

Download [Battle.net for Windows](https://us.battle.net/download/getInstaller?os=win&installer=Battle.net-Setup.exe), then run it:

```bash
"$WINE" ~/Downloads/Battle.net-Setup.exe
```

Keep the default folder, `C:\Program Files (x86)\Battle.net`. On an external drive, the app's own pages crash and restart.

## 3. Start Battle.net

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Battle.net" && "$WINE" "Battle.net Launcher.exe"
```

On the x86_64 app, use this command instead:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Battle.net" && "$WINE" "Battle.net Launcher.exe" --in-process-gpu --use-gl=swiftshader --disable-gpu-compositing
```

Sign in and install a game.

## 4. Play

Click **Play** in Battle.net.

**Do not start a game from its own `.exe`.** Battle.net passes the game your sign-in when it starts it. Without that, Diablo II: Resurrected says it cannot connect to the server.

To start a game from Terminal, leave Battle.net open and signed in, and give it the game's code:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Battle.net" && "$WINE" Battle.net.exe --exec="launch OSI"
```

| Game | Code |
|---|---|
| Diablo II: Resurrected | `OSI` |
| Diablo III | `D3` |
| Diablo IV | `Fen` |
| Hearthstone | `WTCG` |
| Heroes of the Storm | `Hero` |
| StarCraft | `S1` |
| StarCraft II | `S2` |
| Warcraft III | `W3` |
| World of Warcraft | `WoW` |
| World of Warcraft Classic | `WoWC` |

The codes are Battle.net's own, and capitals matter. We have tested this command with Diablo II: Resurrected. The table is not a list of games that run.

## Change one game's graphics lane

Games start with the settings Battle.net was started with. To change one game, put a settings file beside its `.exe`:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Diablo II Resurrected"
mkdir -p .metalsharp && echo "GRAPHICS_BACKEND=d3dmetal" > .metalsharp/launch.env
```

Then start the game from Battle.net again. See [Settings for one game](../OPTIONS.md#settings-for-one-game).

## Keep games on another drive

Battle.net itself has to stay on `C:`, but its games do not. This makes an external drive `Y:`:

```bash
ln -s /Volumes/MyDrive "$WINEPREFIX/dosdevices/y:"
```

Restart Battle.net, then pick a folder on `Y:` when you install a game.

## If something goes wrong

| Problem | Try |
|---|---|
| Battle.net stalls at startup | [Quit everything in the prefix](../USAGE.md#quit-everything), then start it again |
| "Cannot connect to server" in a game | Start the game from Battle.net, not from its `.exe` |
| The setup stops at 25% | Update MetalSharp Wine. Version 14.0 and later are fixed. |
| A game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
