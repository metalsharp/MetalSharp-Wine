<img src="../images/ubisoft-connect.svg" alt="" width="100%">

# Ubisoft Connect

How to install Ubisoft Connect and play its games with MetalSharp Wine.

## In the MetalSharp app

1. Open the **Ubisoft** page and click **Install**.
2. Pick where its games go.
3. Click **Launch**, sign in, and install a game.
4. Select the game and click **Play**.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/ubisoft
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/ubisoft
export WINEMSYNC=1 GRAPHICS_BACKEND=d3dmetal
```

## 2. Install Ubisoft Connect

Make the prefix:

```bash
"$WINE" wineboot -i
```

Download [Ubisoft Connect for Windows](https://static3.cdn.ubi.com/orbit/launcher_installer/UbisoftConnectInstaller.exe), then run it:

```bash
"$WINE" ~/Downloads/UbisoftConnectInstaller.exe
```

Keep the default folder.

## 3. Start Ubisoft Connect

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher" && "$WINE" UbisoftConnect.exe
```

Sign in and install a game.

### On the x86_64 app

Ubisoft's sign-in page has to see a graphics card it knows. Set this once per Terminal window. It only applies to Ubisoft Connect, not to its games:

```bash
gpu='dxgi.customVendorId=1002;dxgi.customDeviceId=73bf;dxgi.customDeviceDesc="AMD Radeon RX 6800 XT"'
export MULLION_CONFIG="${MULLION_CONFIG:+$MULLION_CONFIG;}[UbisoftConnect.exe];$gpu;[upc.exe];$gpu;[UplayWebCore.exe];$gpu"
```

Then start Ubisoft Connect with these options:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher" && "$WINE" UbisoftConnect.exe -no-cef-sandbox -cef-single-process -noverifyfiles -no-dwrite --no-sandbox --in-process-gpu --disable-gpu-compositing --use-gl=angle --use-angle=d3d11
```

## 4. Play

Click **Play** in Ubisoft Connect.

You can also start a game from its own folder, with Ubisoft Connect open and signed in:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/My Game" && GRAPHICS_BACKEND=dxmt "$WINE" Game.exe
```

Ubisoft games you own on Steam are started from [Steam](steam.md), which opens Ubisoft Connect itself.

## Change one game's graphics lane

Games started with **Play** use the settings Ubisoft Connect was started with. To change one game, put a settings file beside its `.exe`:

```bash
cd "$WINEPREFIX/drive_c/Program Files (x86)/Ubisoft/Ubisoft Game Launcher/games/My Game"
mkdir -p .metalsharp && echo "GRAPHICS_BACKEND=d3dmetal" > .metalsharp/launch.env
```

Some games keep the real program in a folder below that, such as `bin` or `bin_plus`. See [Settings for one game](../OPTIONS.md#settings-for-one-game).

## Keep games on another drive

This makes an external drive `Y:`:

```bash
ln -s /Volumes/MyDrive "$WINEPREFIX/dosdevices/y:"
```

Restart Ubisoft Connect, click **Change Location** when you install a game, and pick a folder on `Y:`.

## If something goes wrong

| Problem | Try |
|---|---|
| Ubisoft Connect stalls before the sign-in page | [Quit everything in the prefix](../USAGE.md#quit-everything), then start it again |
| The sign-in page refuses you on the x86_64 app | Set `MULLION_CONFIG` as above, then start Ubisoft Connect again |
| A game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
