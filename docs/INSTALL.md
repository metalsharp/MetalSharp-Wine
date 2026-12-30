<img src="images/install.svg" alt="" width="100%">

# Install MetalSharp Wine

## Which app do I need?

There are two apps. Both need a Mac with Apple silicon (M1 or later).

| Your Mac | Download | How it runs x86 games |
|---|---|---|
| macOS 27 or later | `MetalSharp-Wine-<version>-arm64.zip` (`MetalSharp-Wine.app`) | [FEX](https://github.com/FEX-Emu/FEX), without Rosetta |
| macOS 15 or later | `MetalSharp-Wine-<version>-x86_64.zip` (`MetalSharp-Wine-x86_64.app`) | Rosetta 2 |

Take the arm64 app if your Mac can run it. You can have both installed.

## Install

1. Download the `.zip` from the [latest release](https://github.com/metalsharp/MetalSharp-Wine/releases/latest) and unzip it.
2. Move the app to your **Applications** folder.
3. For the x86_64 app, install Rosetta if your Mac does not have it yet:

```bash
softwareupdate --install-rosetta
```

## Use it with the MetalSharp app

[MetalSharp](https://github.com/metalsharp/MetalSharp) has a library, store pages and settings for each game, and starts MetalSharp Wine for you. Its **FEX | x86_64** switch picks which of the two runs your games. You do not need the rest of this page.

## Use it on its own

MetalSharp Wine has no window of its own. You run it from **Terminal**.

**1. Tell Terminal where it is.** Run this in every new Terminal window, or add it to `~/.zshrc` to keep it:

```bash
export WINE=/Applications/MetalSharp-Wine.app/Contents/MacOS/wine
```

For the x86_64 app, use these two instead. The second line turns on faster synchronization, which the arm64 app has on already:

```bash
export WINE=/Applications/MetalSharp-Wine-x86_64.app/Contents/MacOS/wine
export WINEMSYNC=1
```

**2. Make a prefix.** A prefix is a folder that holds its own Windows `C:` drive. This makes one in `~/Games/my-prefix`, and takes up to a minute or two:

```bash
export WINEPREFIX=~/Games/my-prefix
"$WINE" wineboot -i
```

**3. Run something.** Go to the page for your store in the [README](../README.md#play-games-from-a-store), or see [Run a program](USAGE.md).

## What is already in a prefix

.NET (Wine Mono), fonts that match Arial, Times New Roman and Courier New, and Microsoft's shader compilers are set up in every prefix. The arm64 app also sets up a web engine (Wine Gecko).

If a program asks for the Visual C++ runtime, the arm64 app comes with Microsoft's installers:

```bash
"$WINE" "${WINE%/MacOS/wine}/share/metalsharp/redist/vcrun2022/vc_redist.x64.exe"
```

For a 32-bit program, use `vc_redist.x86.exe` in the same folder.

## Update

1. [Quit everything](USAGE.md#quit-everything) in your prefixes.
2. Replace the app in **Applications** with the new one.

Prefixes, games and saves stay. The first start of each prefix after an update takes a little longer.

## Uninstall

Move the app to the Trash, and delete the prefix folders you made. A prefix holds the games installed on its `C:` drive, so check it before you delete it. The Linux engine keeps its files in `~/.metalsharp/linuxhost`.
