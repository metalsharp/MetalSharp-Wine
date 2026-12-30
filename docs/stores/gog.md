<img src="../images/gog.svg" alt="" width="100%">

# GOG

How to install and play GOG games with MetalSharp Wine. GOG's games have no copy protection, so they run without a launcher.

## In the MetalSharp app

1. Open the **GOG** page and click **Create Prefix**.
2. Click **Login** and sign in to GOG, then click **Sync Library**.
3. Install a game from the Collection view.
4. Select the game and click **Play**.

The rest of this page is for using MetalSharp Wine on its own, from Terminal, with GOG's offline installers.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/gog
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/gog
export WINEMSYNC=1 GRAPHICS_BACKEND=dxmt
```

Make the prefix once:

```bash
"$WINE" wineboot -i
```

## 2. Download a game

1. Sign in at [gog.com](https://www.gog.com/account) and open your game library.
2. Click the game and choose **Windows** as the system.
3. Download the **offline backup installers**. A large game has one `.exe` and several `.bin` files: keep them all in the same folder.

## 3. Install the game

Run the `.exe`:

```bash
"$WINE" ~/Downloads/setup_my_game.exe
```

GOG's installers put games in `C:\GOG Games` by default.

### Or unpack it without the installer

MetalSharp Wine comes with `innoextract`, which takes the game's files out of the installer. Use it if the installer's window does not work:

```bash
"${WINE%/wine}/innoextract" --gog -d ~/Games/my-game ~/Downloads/setup_my_game.exe
```

This does not install extras such as Visual C++ or DirectX. If the game asks for them, use the installer above.

## 4. Play

Start the game from its own folder, on the graphics lane you want:

```bash
cd "$WINEPREFIX/drive_c/GOG Games/My Game" && GRAPHICS_BACKEND=dxmt "$WINE" Game.exe
```

Not sure which `.exe` it is? GOG lists it in the game's folder:

```bash
grep -h '"path"' "$WINEPREFIX/drive_c/GOG Games/My Game"/goggame-*.info
```

To keep the lane and other settings with the game, see [Settings for one game](../OPTIONS.md#settings-for-one-game).

## GOG Galaxy

We have not tested the GOG Galaxy client. Games run without it, but anything that needs Galaxy, such as its achievements and online play, will not work.

## If something goes wrong

| Problem | Try |
|---|---|
| The installer's window is empty or stops | Unpack the game with `innoextract` |
| The game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
| A DOS game does not start | GOG's DOS games run in DOSBox. Use [DOSBox for macOS](https://www.dosbox.com) with the game's files. |
