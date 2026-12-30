<img src="../images/epic-games.svg" alt="" width="100%">

# Epic Games

How to install the Epic Games Launcher and play its games with MetalSharp Wine.

## In the MetalSharp app

1. Open the **Epic Games** page and click **Install**.
2. Pick where its games go.
3. Click **Run**, sign in, and install a game.
4. Select the game and click **Play**.

The rest of this page is for using MetalSharp Wine on its own, from Terminal.

## 1. Set up

Run these first in every new Terminal window. [Install](../INSTALL.md) has the rest of the setup.

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/epic
export GRAPHICS_BACKEND=dxmt
```

On the x86_64 app, use these instead:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEPREFIX=~/Games/epic
export WINEMSYNC=1 GRAPHICS_BACKEND=d3dmetal
```

## 2. Install the launcher

Make the prefix:

```bash
"$WINE" wineboot -i
```

Download [Epic's Windows installer](https://launcher-public-service-prod06.ol.epicgames.com/launcher/api/installer/download/EpicGamesLauncherInstaller.msi). It is a `.msi` file, which `msiexec` runs. Use the name of the file you downloaded:

```bash
"$WINE" msiexec /i ~/Downloads/EpicGamesLauncherInstaller.msi
```

## 3. Start the launcher

Epic's overlay can stop the launcher before its window opens. Turn it off first. `reg` says it cannot find the value when it is already off, which is fine:

```bash
"$WINE" reg delete 'HKLM\Software\Wow6432Node\Epic Games\EOS' /v OverlayPath /f
```

Then start the launcher:

```bash
cd "$WINEPREFIX/drive_c/Program Files/Epic Games/Launcher/Portal/Binaries/Win64" && "$WINE" EpicGamesLauncher.exe -SkipBuildPatchPrereq
```

- **x86_64 app:** add `-opengl` to the end of that command.
- **No such folder?** An older installer uses `Program Files (x86)` in place of `Program Files`.
- `-SkipBuildPatchPrereq` skips Microsoft's runtime installers, which can stall the first start.

The launcher's updates can turn the overlay on again. If it stops opening one day, run the `reg delete` command again.

## 4. Play

Sign in, install a game, and click **Launch** in the launcher.

Start a game through the launcher, not from its `.exe`: the launcher passes the game your Epic sign-in.

To start a game from Terminal, leave the launcher open and find the game's `AppName`:

```bash
grep -h -E '"(DisplayName|AppName)"' "$WINEPREFIX"/drive_c/ProgramData/Epic/EpicGamesLauncher/Data/Manifests/*.item
```

Put that `AppName` in this command in place of `APPNAME`:

```bash
cd "$WINEPREFIX/drive_c/Program Files/Epic Games/Launcher/Portal/Binaries/Win64" && "$WINE" EpicGamesLauncher.exe "com.epicgames.launcher://apps/APPNAME?action=launch&silent=true"
```

## Change one game's graphics lane

Games start with the settings the launcher was started with. To change one game, put a settings file beside its `.exe`:

```bash
cd "$WINEPREFIX/drive_c/Program Files/Epic Games/MyGame"
mkdir -p .metalsharp && echo "GRAPHICS_BACKEND=vkd3d" > .metalsharp/launch.env
```

Unreal Engine games keep the real program deeper in the folder, often in `<Game>/Binaries/Win64`. See [Settings for one game](../OPTIONS.md#settings-for-one-game).

## Easy Anti-Cheat games

Games whose Easy Anti-Cheat supports Linux, such as Rocket League, run on the Linux engine while the launcher stays signed in. See [Epic games on the Linux engine](../ANTI-CHEAT.md#epic-games).

## If something goes wrong

| Problem | Try |
|---|---|
| The launcher never shows its window | [Quit everything in the prefix](../USAGE.md#quit-everything), run the `reg delete` command above, then start it again |
| The launcher asks you to sign in each time | Update MetalSharp Wine. Version 13.0 and later keep the sign-in. |
| A game does not start, or draws wrongly | Another [graphics lane](../USAGE.md#graphics-lanes) |
