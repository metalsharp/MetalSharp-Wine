<img src="images/licenses.svg" alt="" width="100%">

# Licenses

What MetalSharp Wine is made of, who made it, and the license each part is under. It covers MetalSharp Wine 18.0.

- **MetalSharp Wine's own material** (its scripts, docs, tests, build glue, launcher and Steam bridge) is [AGPL-3.0](../LICENSE), like [MetalSharp](https://github.com/metalsharp/MetalSharp).
- **Every other part keeps its own license.** The notices in a part's own files come before this summary.
- **[Provenance](PROVENANCE.md)** says who wrote the changes we carry, and where their source is.

**On this page**

- [Wine and what runs with it](#wine-and-what-runs-with-it)
- [Graphics](#graphics)
- [VR](#vr)
- [Media](#media)
- [Libraries](#libraries)
- [Fonts, .NET and the web engine](#fonts-net-and-the-web-engine)
- [What the MetalSharp app uses](#what-the-metalsharp-app-uses)
- [The Linux engine](#the-linux-engine)
- [Proprietary parts](#proprietary-parts)
- [Source code](#source-code)
- [Trademarks](#trademarks)

## How to read the tables

- **App** is `both`, `arm64` (`MetalSharp-Wine.app`) or `x86_64` (`MetalSharp-Wine-x86_64.app`).
- **Text** is the folder with the license, in `Contents/share/licenses/` of the app. Apps up to 18.0 lack some of these folders. All of the texts this repository adds are in [`resources/licenses`](../resources/licenses).

## Wine and what runs with it

| Part | App | License | Text |
|---|---|---|---|
| **[Wine](https://www.winehq.org/)** 12.0-rc1, with CodeWeavers' and MetalSharp's changes | both | LGPL-2.1-or-later | `wine`. The code Wine imports is listed in its `NOTICES.md` |
| **[WineForge](https://github.com/Alien4042x/WineForge)**, by Radim Vesely: launcher, game and macOS fixes, and msync (its USync 6, renamed). The x86_64 app's Wine is built on its port of Wine 11.22 | both | LGPL-2.1-or-later | `wine` |
| **[WFDXCompat](https://github.com/Alien4042x/WFDXCompat)**, by Radim Vesely | both | LGPL-2.1-or-later | `wfdxcompat` |
| **Native Steam bridge**, `lsteamclient`: Valve's, from Proton, with [NotProton](https://github.com/NotProtonNot/NotProton)'s macOS changes | both | Valve's Steamworks SDK license | `lsteamclient` |
| **[Proton](https://github.com/ValveSoftware/Proton)'s per-game rules** (`share/proton/appcompat.env`), generated from its launcher | both | BSD-3-Clause | `proton` |
| **[FEX](https://github.com/FEX-Emu/FEX)** 2610, with MetalSharp's changes | arm64 | MIT | `fex` |
| Linked into FEX: fmt, tiny-json, cpp-optparse, unordered_dense | arm64 | MIT | `fex` |
| Linked into FEX: rpmalloc | arm64 | 0BSD-style | `fex` |
| Linked into FEX: xxHash, jemalloc | arm64 | BSD-2-Clause | `fex` |
| Linked into FEX: vixl, SoftFloat 3e, cephes | arm64 | BSD | `fex` |
| Linked into FEX: range-v3 | arm64 | Boost Software License 1.0 | `fex` |
| **[llvm-mingw](https://github.com/mstorsjo/llvm-mingw)**'s runtime (libc++, compiler-rt, the mingw-w64 CRT), linked into the Windows DLLs | arm64 | Apache-2.0 with LLVM exceptions; mingw-w64's own | `llvm-mingw` |
| **[SDL_GameControllerDB](https://github.com/mdqinc/SDL_GameControllerDB)** | both | zlib | `sdl-gamecontrollerdb` |
| **[innoextract](https://constexpr.org/innoextract/)** 1.9, with Boost 1.83 and liblzma 5.8.4 | both | zlib; Boost Software License 1.0; 0BSD | `innoextract` |
| **[cabextract](https://www.cabextract.org.uk/)** 1.11, a program of its own | arm64 | GPL-3.0-or-later | `cabextract` |

## Graphics

| Part | App | License | Text |
|---|---|---|---|
| **[Mullion](https://github.com/dttdrv/mullion)**, on [DXMT](https://github.com/3Shain/dxmt): by Feifan He for CodeWeavers, and Mullion's contributors | both | LGPL-2.1-or-later (DXMT's parts: LGPL-2.1 and MIT) | `mullion`, or `lib/mullion` |
| [LLVM](https://llvm.org) 23.1.7, linked into Mullion and MetalCL | both | Apache-2.0 with LLVM exceptions | `llvm` |
| **[VKD3D-Proton](https://github.com/HansKristian-Work/vkd3d-proton)**, by Hans-Kristian Arntzen and contributors | both | LGPL-2.1 | `vkd3d-proton`, or `lib/vkd3d-proton` |
| **[DXVK](https://github.com/doitsujin/dxvk)** 3.2.1, by Philip Rebohle and contributors, with **[d7vk](https://github.com/WinterSnowfall/d7vk)** | both | zlib | `dxvk-macos`, or `lib/dxvk` |
| dxbc-spirv, in DXVK | both | MIT | beside DXVK's |
| DXVK 1.10.3 (`runtime/dxvk-1.10.3`) | x86_64 | zlib | `dxvk-macos` |
| NVIDIA's [NVAPI headers](https://github.com/NVIDIA/nvapi), in the lanes' NVAPI | both | MIT | `vkd3d-proton` |
| **[MoltenVK](https://github.com/KhronosGroup/MoltenVK)** 1.4.3 and SPIRV-Cross, by the Khronos Group and contributors, in MetalSharp's build | both | Apache-2.0 | `moltenvk` |
| Vulkan [headers](https://github.com/KhronosGroup/Vulkan-Headers) and [loader](https://github.com/KhronosGroup/Vulkan-Loader) 1.4.363 | both | Apache-2.0 | `vkheaders`, `vkloader` |
| **[Mesa](https://mesa3d.org)**'s KosmicKrisp and Zink | both | MIT | `mesa`, or `lib/kosmickrisp` |
| **[WineMetalGL](https://github.com/metalsharp/WineMetalGL)** 4.10.0, by MetalSharp | both | LGPL-3.0 | `winemetalgl` |
| In WineMetalGL: SPIRV-Cross (Apache-2.0), glslang (BSD, MIT and others), Microsoft's tessellator (MIT) | both | As named | `winemetalgl/LICENSES` |
| [x87sidecar](https://github.com/athei/x87sidecar), a program of its own | x86_64 | MIT | `winemetalgl/LICENSES` |
| **[MetalCL](https://github.com/metalsharp/MetalCL)** 1.4.0, by MetalSharp. The arm64 app of 18.0 was built without it | both | LGPL-3.0-or-later | `metalcl` |
| In MetalCL: libclc, llvm-downgrade, the SPIR-V translator (LLVM's and NCSA licenses), PoCL (MIT), the OpenCL and SPIR-V headers (Apache-2.0, MIT) | both | As named | `metalcl` |
| **D3DMetal pipeline cache**, adapted from [MacGameFix](https://github.com/MathiasKowoll/MacGameFix): a library of its own, `libmetalsharp-cache.dylib` | both | GPL-3.0 | `d3dmetal-cache`, with its source |
| **[DirectX Shader Compiler](https://github.com/microsoft/DirectXShaderCompiler)** 1.9.2609, and its DXBC converter | both | Microsoft's terms; University of Illinois/NCSA | `dxc` |
| Apple's D3DMetal and Metal Shader Converter, Microsoft's `d3dcompiler_47.dll` | both | [Proprietary](#proprietary-parts) | `d3dmetal`, `metal-shaderconverter`, `windows-sdk` |

## VR

| Part | App | License | Text |
|---|---|---|---|
| **[MetalVR](https://github.com/metalsharp/MetalVR)** 0.4.0, by MetalSharp | both | MIT | `metalvr` |
| **[ALVR](https://github.com/alvr-org/ALVR)** 20.14.1's `server_core`, linked into `metalvrd` | both | MIT | `metalvr` |
| The 253 Rust crates ALVR uses | both | MIT, Apache-2.0, BSD, ISC, MPL-2.0, zlib, Boost and Unicode-3.0 | `metalvr/RUST-CRATES.txt`: each crate, its license and the text |
| **[OpenHMD](https://github.com/OpenHMD/OpenHMD)**'s Rift driver, linked into `metalvrd` | both | Boost Software License 1.0 | `metalvr` |
| **[OpenComposite](https://gitlab.com/znixian/OpenOVR)**: a DLL of its own, not linked into MetalVR | both | GPL-3.0 | `metalvr/OpenComposite` |
| In OpenComposite: OpenVR's headers (BSD-3-Clause), the OpenXR SDK (Apache-2.0), inih (BSD-3-Clause), debugbreak (BSD-2-Clause) | both | As named | `metalvr/OpenComposite` |

## Media

| Part | App | License | Text |
|---|---|---|---|
| **[FFmpeg](https://ffmpeg.org)** 8.0 (arm64) and 7.1.2 (x86_64), built without its GPL parts | both | LGPL-2.1-or-later | `ffmpeg` |
| **[GStreamer](https://gstreamer.freedesktop.org)** 1.26.7: core, and the base, good, bad and libav plugins. gst-plugins-bad's applemedia plugin is [cut down](../patches/gst-plugins-bad) to its VideoToolbox decoder | both | LGPL-2.1-or-later | `gstreamer`, `gstbase`, `gstgood`, `gstbad`, `gstlibav` |

## Libraries

Unmodified releases, as shared libraries.

| Part | App | License | Text |
|---|---|---|---|
| [GLib](https://gitlab.gnome.org/GNOME/glib) 2.86.0 | both | LGPL-2.1-or-later | `glib` |
| [gettext](https://www.gnu.org/software/gettext/) 0.26 (libintl, libasprintf and its own libraries) | both | LGPL-2.1-or-later; its tools' libraries GPL-3.0-or-later | `gettext` |
| [GnuTLS](https://www.gnutls.org) 3.8.10 | both | LGPL-2.1-or-later | `gnutls` |
| [Nettle](https://www.lysator.liu.se/~nisse/nettle/) 3.10.2 and [GMP](https://gmplib.org) 6.3.0 | both | LGPL-3.0-or-later or GPL-2.0-or-later | `nettle`, `gmp` |
| [libtasn1](https://www.gnu.org/software/libtasn1/) 4.20.0 | both | LGPL-2.1-or-later | `libtasn1` |
| [libunistring](https://www.gnu.org/software/libunistring/) 1.3 and [libidn2](https://www.gnu.org/software/libidn/) 2.3.8 | arm64 | LGPL-3.0-or-later or GPL-2.0-or-later | `libunistring`, `libidn2` |
| [FreeType](https://freetype.org) 2.14.1 | both | FreeType License or GPL-2.0 | `freetype` |
| [libpng](http://www.libpng.org) 1.6.50 | both | libpng license | `libpng` |
| [PCRE2](https://www.pcre.org) 10.46 | both | BSD-3-Clause with the PCRE2 exception | `pcre2` |
| [libffi](https://sourceware.org/libffi/) 3.5.2 | both | MIT | `libffi` |
| [SDL 2](https://libsdl.org) 2.32.10 | both | zlib | `sdl2` |
| [Brotli](https://github.com/google/brotli) | x86_64 | MIT | `brotli` |
| [bzip2](https://sourceware.org/bzip2/) | x86_64 | bzip2 license | `bzip2` |
| [zlib](https://zlib.net) | x86_64 | zlib | `zlib` |

## Fonts, .NET and the web engine

| Part | App | License | Text |
|---|---|---|---|
| **[Liberation Fonts](https://github.com/liberationfonts/liberation-fonts)** 2.1.5, renamed as its license asks | both | SIL Open Font License 1.1 | `liberation-fonts` |
| Wine's own fonts | both | LGPL-2.1-or-later | `wine` |
| **[Wine Mono](https://github.com/wine-mono/wine-mono)** 11.3.99. The x86_64 app also has 11.3.0, in `share/mono` | both | MIT, LGPL, GPL with an exception, BSD, Ms-PL, zlib and Apache-2.0, by part | `wine-mono` |
| **[Wine Gecko](https://gitlab.winehq.org/wine/wine-gecko)** 2.47.4 | arm64 | MPL-2.0, with third-party parts | In Gecko itself: `chrome/toolkit/content/global/license.html` in its `omni.ja` |

## What the MetalSharp app uses

These are in `share/metalsharp/`. Wine does not use them; the [MetalSharp](https://github.com/metalsharp/MetalSharp) app puts them in a game's folder or prefix when the game needs one.

| Part | App | License | Text |
|---|---|---|---|
| **[Goldberg Steam emulator](https://gitlab.com/Mr_Goldberg/goldberg_emulator)**, two builds. protobuf (BSD-3-Clause) and Mbed TLS (Apache-2.0) are linked into it | both | LGPL-3.0 | `goldberg` |
| **[FNA](https://github.com/FNA-XNA/FNA)**, by Ethan Lee. The `Microsoft.Xna.Framework*.dll` files in `assets/xna` are FNA too, not Microsoft's | both | Ms-PL; parts MIT | `fna` |
| [FNA3D](https://github.com/FNA-XNA/FNA3D) and [FAudio](https://github.com/FNA-XNA/FAudio) for macOS | both | zlib | `fna3d`, `faudio` |
| [Theorafile](https://github.com/FNA-XNA/Theorafile), with libogg, libvorbis and libtheora | both | zlib; BSD-3-Clause | `theorafile` |
| [SDL 2 and SDL 3](https://libsdl.org) for macOS | both | zlib | `sdl2`, `sdl3` |
| [MonoKickstart](https://github.com/flibitijibibo/MonoKickstart), by Ethan Lee, with binreloc | both | zlib; public domain | `monokickstart` |
| **[Mono](https://github.com/mono/mono)** 6.14.1 (arm64) and 6.12.0 (x86_64), and the Unity Mono folders made from it | both | MIT, with third-party parts | `mono` |
| **FAudio 20.07 for Windows**, [Kron4ek's build](https://github.com/Kron4ek/FAudio-Builds), with FFmpeg 4.3.1, SDL 2 and winpthreads | both | zlib; **FFmpeg: GPL-3.0-or-later**; MIT and ZPL | Beside it: `NOTICES.md` and `FFMPEG-GPL-3.0` in `runtime/faudio` (in `archives/faudio.tar.zst` on arm64) |
| Shims (`libgdiplus`, `libfmod`, `libCSteamworks` and others), the Terraria launchers, the host runtime, `mscompatdb` and its rules | both | MetalSharp's, AGPL-3.0 | [`LICENSE`](../LICENSE) |
| FMOD, Valve's Steam installer and Steam API, Microsoft's installers | both | [Proprietary](#proprietary-parts) | `fmod`, `valve`, `lsteamclient`, `microsoft` |

<details>
<summary><b>What Mono's x86_64 package for macOS adds</b></summary>

<br>

`runtime/mono-x86` (`archives/mono-x86.tar.zst` on arm64) is the Mono project's own macOS package, which brings the libraries of its desktop toolkit:

| Part | License |
|---|---|
| GTK 2, GDK, ATK, GLib, Pango, gdk-pixbuf, libcroco, libglade, librsvg, gettext, gtk-mac-integration, GTK# | LGPL-2.0-or-later or LGPL-2.1-or-later |
| cairo | LGPL-2.1 or MPL-1.1 |
| libgdiplus, libffi, expat, fontconfig, libxml2, giflib | MIT and similar |
| libpng, libtiff, libjpeg | Their own permissive licenses |
| FreeType | FreeType License or GPL-2.0 |
| SQLite | Public domain |
| IronPython and IronRuby | Apache-2.0 |
| LLVM | University of Illinois/NCSA |

</details>

## The Linux engine

`wine -linuxhost` is in the arm64 app, in `lib/linuxhost`. Most of it is the work of **Zagrios and the contributors of [Obelisk](https://github.com/Zagrios/Obelisk)**. The texts are in `lib/linuxhost/licenses`, with a [`NOTICE.md`](../scripts/linux-engine/NOTICE.md) that says which file each part is.

| Part | License |
|---|---|
| **[voile-lkd](https://github.com/Zagrios/voile-lkd)**: the Linux system calls, fexdarwin, the window server and the input service | GPL-3.0. It derives from HyperLinux (Apache-2.0), FEX-Emu (MIT) and the Linux uapi headers (GPL-2.0 WITH Linux-syscall-note, as numeric ABI facts only) |
| **[Its FEX](https://github.com/Zagrios/FEX)**, with the Darwin port | MIT |
| **[Neptune](https://github.com/Zagrios/neptune)**: UTM's Direct3D driver for Windows guests, Copyright Turing Software LLC | MIT; Zagrios's changes are GPL-3.0 |
| Mesa, virglrenderer and libepoxy, with Neptune | MIT |
| **[d3dmetal-native](https://github.com/utmapp/d3dmetal-native)**, Copyright Turing Software LLC, and [directx-native](https://github.com/osy/directx-native). Apple's D3DMetal, which it opens, is not part of it | MIT; Apache-2.0 |
| **Wine for x86-64 Linux**, with the engine's drivers from [Zagrios/voile-wine](https://github.com/Zagrios/voile-wine) | LGPL-2.1-or-later |
| **The session launcher** (`bin/launch.sh`), from Obelisk | GPL-3.0 |
| **The Debian root** (`root.tar.xz`): Debian trixie packages | Each package's own, in `usr/share/doc/*/copyright` inside it |
| SDL 3.4.18, in the input service | zlib |
| Mullion, DXVK, VKD3D-Proton and WineMetalGL, built for the engine | As in [Graphics](#graphics) |
| The front end (`bin/linuxhost`) and the [Steam bridge](../tools/steambridge) | MetalSharp Wine's own, AGPL-3.0 |

GPL-3.0 and AGPL-3.0 works may be combined and conveyed together (section 13 of each). Each part stays under its own license.

## Proprietary parts

These are not open source. They are included unmodified, under their owners' terms, and keep their owners' signatures. MetalSharp Wine's own license does not apply to them.

| Part | Owner | App | Terms |
|---|---|---|---|
| **D3DMetal** and CrossArchitecture, from the Game Porting Toolkit 4.0 beta 4, and 3.0 in the x86_64 app | Apple | both | Apple's Game Porting Toolkit license: non-commercial distribution only (`d3dmetal`) |
| **Metal Shader Converter** 4.0 beta 3 (`libmetalirconverter.dylib`) | Apple | both | Apple's Software License Agreement for it: shader conversion only (`metal-shaderconverter`) |
| **DXC** (`dxcompiler.dll`, `dxil.dll`) and **`d3dcompiler_47.dll`** (Windows SDK 10.0.28000.2705) | Microsoft | both | Microsoft's redistribution terms (`dxc`, `windows-sdk`) |
| **Visual C++ 2015-2022** 14.44.35211.0: the installers (arm64), or the DLLs of the x64 one (x86_64) | Microsoft | both | Microsoft's Visual C++ redistributable terms (`microsoft`) |
| **Core fonts for the Web**: 11 installers | Microsoft | arm64 | Microsoft's font license, in each installer (`microsoft`) |
| **Edge WebView2 bootstrapper** | Microsoft | both | Microsoft's WebView2 terms (`microsoft`) |
| **Steam's installer** (`SteamSetup.exe`), and `libsteam_api.dylib` | Valve | both | Steam Subscriber Agreement (`valve`); Steamworks SDK license (`lsteamclient`) |
| **FMOD Engine and Studio** (`fnalibs/fmod`): audio by FMOD, Firelight Technologies Pty Ltd | Firelight Technologies | both | [FMOD's license](https://www.fmod.com/legal) (`fmod`) |

How the terms of Apple's two parts are met is in [Provenance](PROVENANCE.md#apples-metal-shader-converter).

## Source code

- **Parts we changed** (Wine, FEX, Mullion, MetalVulkan's VKD3D-Proton, DXVK and MoltenVK, WineMetalGL, WFDXCompat, the Linux engine): the source of each release is in the `source/*` branches of this repository and the repositories in [Provenance](PROVENANCE.md), at the commits `main` pins for that release.
- **Parts we did not change:** the versions above, from the projects linked. The build scripts name each download and its SHA-256.
- **FFmpeg 4.3.1 for Windows** (GPL): [its release](https://ffmpeg.org/releases/ffmpeg-4.3.1.tar.xz), built with the scripts of [Kron4ek/FAudio-Builds](https://github.com/Kron4ek/FAudio-Builds).

Something missing or wrong here? [Open an issue](https://github.com/metalsharp/MetalSharp-Wine/issues), and we will correct it.

## Trademarks

Steam, Windows, DirectX, Direct3D, Metal, macOS, NVIDIA, DLSS, FMOD and the other names on this page belong to their owners. MetalSharp Wine is not affiliated with them or endorsed by them.
