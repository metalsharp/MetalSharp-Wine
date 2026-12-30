<img src="images/features.svg" alt="" width="100%">

# What's in MetalSharp Wine

It runs ARM64, x86_64 and 32-bit x86 Windows programs, with their graphics on Metal. This page lists what comes with it. [Options](OPTIONS.md) has the settings, and [Design](STATUS.md) how it works.

- [Windows programs](#windows-programs)
- [Graphics](#graphics)
- [Upscaling, DLSS and frame pacing](#upscaling-dlss-and-frame-pacing)
- [VR](#vr)
- [Launchers and games](#launchers-and-games)
- [Windows, full screen and input](#windows-full-screen-and-input)
- [Sound and video](#sound-and-video)
- [What every prefix gets](#what-every-prefix-gets)
- [Tools and logs](#tools-and-logs)
- [Limits](#limits)

## Windows programs

| Program | arm64 app | x86_64 app |
|---|---|---|
| ARM64 | Natively | No |
| x86_64 | FEX, through ARM64EC. Wine's own DLLs stay native. Apple's CrossArchitecture instead with [`METALSHARP_CROSSARCHITECTURE=1`](OPTIONS.md#fex) | Rosetta 2 |
| 32-bit x86 | FEX, through WoW64 | Rosetta 2, through WoW64 |

- **System:** the arm64 app is for macOS 27 and later, and the x86_64 app for macOS 15 and later.
- **msync,** WineForge's USync 6, makes synchronization fast. It is on in the arm64 app; `WINEMSYNC=1` turns it on in the x86_64 app.
- **[The Linux engine](ANTI-CHEAT.md)** (arm64 app) runs games whose Easy Anti-Cheat supports Linux.

## Graphics

<img src="images/lanes.svg" alt="Direct3D 9 to 12 runs on Mullion, with Direct3D 9 in the arm64 app only. Direct3D 10 to 12 runs on Apple's D3DMetal in 64-bit programs. Direct3D 12 runs on VKD3D-Proton and Direct3D 3 to 11 on DXVK with d7vk, both on MoltenVK, as do Vulkan programs. OpenGL 1.0 to 4.6 runs on WineMetalGL, and OpenCL 3.1 on MetalCL. All of them draw with Metal." width="100%">

A program's Direct3D runs on one lane, which [`GRAPHICS_BACKEND`](USAGE.md#graphics-lanes) picks.

| Lane | Version | What it runs |
|---|---|---|
| **Mullion** (`dxmt`) | [aaf2tbz/mullion](https://github.com/aaf2tbz/mullion), a DXMT fork | Direct3D 12 in 64-bit programs, and 11 and 10 in 64-bit and 32-bit ones. The arm64 app also runs Direct3D 9 on it, 64-bit and 32-bit |
| **VKD3D-Proton and DXVK** (`vkd3d`) | [MetalVulkan](https://github.com/metalsharp/MetalVulkan) 14.1 | Direct3D 12, with DXVK for Direct3D 3 to 11 |
| **DXVK** (`dxvk`) | DXVK 3.2.1 with d7vk, from MetalVulkan 14.1 | Direct3D 3 to 11 |
| **D3DMetal** (`d3dmetal`) | Game Porting Toolkit 4.0 beta 4; 3.0 in the x86_64 app below macOS 27 | Direct3D 10, 11 and 12 in 64-bit programs |
| **Wine's own** (`wine`) | Wine 12.0-rc1 | Direct3D 1 to 11, on WineMetalGL |

These work on every lane:

| API | Runs on | Alternative |
|---|---|---|
| **OpenGL** 1.0 to 4.6 | WineMetalGL 4.10.0, with mesh shaders and bindless textures | Mesa's Zink (`SharpGL_Switch=1`), or Wine's own (`OPENGL_BACKEND=wine`) |
| **Vulkan** 1.4 | MetalSharp's MoltenVK 1.4.3, which keeps compiled shaders between runs | Mesa's KosmicKrisp (`SharpVK_Switch=1`), on macOS 26 and later |
| **OpenCL** 3.1 | MetalCL 1.4.0, for 64-bit and 32-bit programs | Wine's own, Apple's OpenCL 1.2 (`OPENCL_BACKEND=wine`) |

> **MetalCL is missing from the arm64 app of 18.0,** which was built without it. OpenCL programs get Apple's OpenCL 1.2 there. The x86_64 app has it.

On the VKD3D-Proton lane, Apple's Metal Shader Converter turns most shaders into Metal libraries directly, which skips a compile while the game runs. [Its options](OPTIONS.md#vkd3d--dxvk) can turn it off.

## Upscaling, DLSS and frame pacing

- **MetalFX upscaling** on every lane. The game sees a smaller display, and MetalFX scales its picture up.
- **DLSS on MetalFX,** in games that come with it: Super Resolution, Ray Reconstruction and Frame Generation on Mullion and VKD3D-Proton, and Super Resolution on D3DMetal. The games are shown an NVIDIA GeForce RTX 4080.
- **[Metal Reflex](OPTIONS.md#metal-reflex)** paces frames for low latency in Vulkan games, on DXVK and VKD3D-Proton, and on Mullion.

## VR

**[MetalVR](https://github.com/metalsharp/MetalVR) 0.4.0** has the OpenXR runtime for VR games on Mullion, a driver for SteamVR, and `metalvrd`, which sends the picture to a headset. The [MetalSharp](https://github.com/metalsharp/MetalSharp) app sets it up.

## Launchers and games

- **WineForge's launcher fixes:** Steam, Epic Games, EA app, Ubisoft Connect, Battle.net and Rockstar Games.
- **Browser windows** of launchers and games: Chromium (CEF), and Edge WebView2, whose runtime is installed when a program needs it.
- **[WFDXCompat](https://github.com/Alien4042x/WFDXCompat),** WineForge's Direct3D companion, for the Rockstar Games Launcher and for the videos of many Unity games on D3DMetal.
- **`HideWineExports`** hides Wine from programs that refuse to run under it, such as Sony's PlayStation PC SDK.
- **Steam's rules for each game,** from Valve's Proton.

## Windows, full screen and input

- **Native macOS full screen** from WineForge: a full screen game gets its own Space. The [Mac options](OPTIONS.md#mac-options-in-the-registry) include or leave out a game.
- **All display modes** that Apple silicon reports are listed.
- **A virtual desktop** is a frame you can move.
- **Cmd-click** keeps the cursor in a window, or lets it go.
- **Raw mouse input** through macOS's GCMouse, by Elvin Hayatov.
- **Controllers** work with XInput and DirectInput. DualShock 4 and DualSense pads keep their own features too.
- **`WINEMAC_FKEYS=windows`** makes the top row F1 to F12 while a Windows program is active.

## Sound and video

- **FFmpeg and GStreamer 1.26** play video in Media Foundation and DirectShow. The Mac's own decoder takes H.264, HEVC, MPEG-2, JPEG and ProRes.
- **Sound follows the Mac's output device** when you change it.

## What every prefix gets

| Part | Version |
|---|---|
| .NET (Wine Mono) | 11.3.99 |
| Web engine (Wine Gecko, arm64 app) | 2.47.4 |
| Shader compilers: Microsoft's DXC and `d3dcompiler_47.dll` | DXC 1.9.2609 |
| Fonts that match Arial, Times New Roman and Courier New | Liberation 2.1.5 |
| Chinese, Japanese and Korean fonts | macOS's own |

## Tools and logs

- **`innoextract`** 1.9 unpacks Inno Setup and GOG installers. The arm64 app also has **`cabextract`** 1.11.
- **[Logs](OPTIONS.md#logs)** for one game: Mullion, VKD3D-Proton, MoltenVK, WineMetalGL and Wine itself.
- **For the MetalSharp app,** `share/metalsharp` has what it puts in a game's folder: FNA and XNA, Mono, a Steam emulator, Microsoft's installers and more. [Licenses](LICENSES.md#what-the-metalsharp-app-uses) lists it all.

## Limits

- **Anti-cheat with a Windows driver,** such as Riot Vanguard, does not run.
- **32-bit programs** need the signed arm64 app from the releases. [Design](STATUS.md#32-bit-programs-and-the-signed-app) says why.
- **D3DMetal** has no Ray Reconstruction, and no 32-bit programs.
- **MetalCL has not been run on macOS 15,** so 64-bit programs keep Wine's own OpenCL there.
