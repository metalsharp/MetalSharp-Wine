<img src="images/provenance.svg" alt="" width="100%">

# Provenance

MetalSharp Wine combines its own work with code from several projects. This page records where that code comes from, who wrote it, and what we changed. [Licenses](LICENSES.md) lists every part and its license. The copyright and license notices in each source file come before this summary.

- [WineForge](#wineforge)
- [WineForge's Wine 11.22 (the x86_64 build)](#wineforges-wine-1122-the-x86_64-build)
- [CrossOver](#crossover)
- [Proton](#proton)
- [Contributors to Wine's patches](#contributors-to-wines-patches)
- [The Linux engine](#the-linux-engine)
- [Upstream projects and our sources](#upstream-projects-and-our-sources)
- [Apple's Metal Shader Converter](#apples-metal-shader-converter)
- [Apple's D3DMetal](#apples-d3dmetal)

## WineForge

Much of the game and launcher compatibility work comes from [WineForge](https://github.com/Alien4042x/WineForge), written by Radim Vesely and licensed under the LGPL 2.1 or later, like Wine. WineForge itself builds on Wine and on CodeWeavers' CrossOver and macOS work.

MetalSharp Wine ported these WineForge changes onto its own Wine tree. The commit messages of those ports say "From WineForge/MetalSharp", which means "taken from WineForge, as carried in the MetalSharp runtime". They don't mean the code was written for MetalSharp. Its author is Radim Vesely, and the ports keep his copyright notices.

| Patch (`patches/wine/`) | WineForge origin | What MetalSharp Wine changed |
| --- | --- | --- |
| 0020 kernelbase launcher compatibility | Launcher policy for Steam, Epic, EA App, Battle.net, Ubisoft Connect and Rockstar; stable unchanged-refcount module lookup | Ported; later Chromium GPU-thread change (0056) is marked `MetalSharp:` |
| 0021 advapi32 Battle.net ACLs | Battle.net update-permission and managed-games ACL projection | Ported |
| 0022 services | Rockstar service pipe timeout, Epic EOS session GUID | Ported; comment updated for FEX (0028) |
| 0023 shell32 known folders | Rockstar known-folder pre-creation | Ported |
| 0024 ws2_32 Epic EOSH | Epic EOSH MainService progress handling | Ported |
| 0025 win32u composited paint | WM_PAINT fairness for WS_EX_COMPOSITED windows | Ported |
| 0026 winegstreamer | Fallback when D3D11 video textures are unsupported | Ported |
| 0030 winemac EA App redraw | EA App redraw after focus returns | Ported with authorship kept |
| 0033 server directory polling | Epic install directory change polling on macOS | Ported |
| 0034 server BUILTIN\Users access | Epic install directory ACLs | Ported |
| 0035 msync | WFUSync, WineForge's opt-in userspace synchronization backend | Renamed msync; arm64 and long-running-server fixes (0037, 0046, 0047, 0070). Since 0206 it is WineForge's USync 6, renamed msync, with the fixed 64K mapping granules and the abandoned-mutex fix kept |
| 0038 winemac GCMouse | Elvin Hayatov's WineHQ MR !11799, ported to WineForge's Wine by Radim Vesely | Ported with authorship kept; coalescing change (0065) is ours |
| 0039 winemac native fullscreen | Native macOS fullscreen lifecycle | Ported with authorship kept |
| 0040 ntdll PE patch framework | Verified PE patch loader (Steam overlay) | Ported |
| 0042 native Steam bridge | Native macOS Steam client bridge | Ported with authorship kept; the patch file is a pointer because the commit vendors about 66 MB |
| 0048 Direct3D runtime routing | Graphics and launcher policy, DXMT runtime routing | Adapted to route to Mullion |
| 0058 WFDXCompat launcher companion | WFDXCompat D3D frontend loader and Rockstar launcher routing | Adapted to run on Mullion instead of D3DMetal |
| 0072 provenance notices | | Restores WineForge notices (see below) |

Some WineForge notices were rebranded on the way into MetalSharp. In particular, "Copyright (C) 2026 Radim Vesely for WineForge" became "... for MetalSharp", and the `WineForge-Internal`/`WineForge-Feature` provenance markers became MetalSharp ones. Patch 0072 restores the original notices in every affected file. Where MetalSharp Wine modified WineForge code, the file now says so next to the original notice. Patches before 0072 are kept as published, so 0020 and 0021 still show the rebranded header that 0072 corrects.

[WFDXCompat](https://github.com/metalsharp/MetalSharp-Wine/tree/source/wfdxcompat), WineForge's DirectX compatibility companion by Radim Vesely, is carried with its LGPL 2.1 license. MetalSharp Wine's changes to it are separate commits on top:
- the launcher companion runs on Mullion, built as ARM64EC for the arm64 build;
- the D3D11 frontend is built as ARM64EC too, for the arm64 D3DMetal, and shares textures through NT handles, which D3DMetal doesn't;
- upstream's service swapchain guard is merged, with MetalSharp's `NATIVE_D3D10` flag moved to `0x10`;
- the x86_64 build runs its native x86_64 companion on Mullion too.

## WineForge's Wine 11.22 (the x86_64 build)

MetalSharp Wine's x86_64 build ([X86_64.md](X86_64.md)) is built on Radim Vesely's own port of WineForge: [WineForge](https://github.com/Alien4042x/WineForge)'s `main` up to `a05564cf` (Wine 11.17), and since then its `main` up to `ce7ab1bc` (Wine 11.22, WineForge 0.6.0.9) merged in, LGPL 2.1 or later. Branch `source/wine-x86_64` carries that history unchanged, with his authorship. MetalSharp's commits sit on top of it (`patches/wine-x86_64/`: 0001 to 0081 against `a05564cf`, 0082 on after the merge). Its msync is WineForge's USync 6, renamed.

- **0001, "MetalSharp runtime as shipped":** the source of the Wine in MetalSharp's `bundles` release.
- **0002 to 0050, and 0052:** MetalSharp Wine's fixes, carried over from the arm64 build's patches. Two of them are by their original authors: 0043 (GCMouse raw input, Elvin Hayatov) and 0044 (native fullscreen, Radim Vesely).
- **0051 and 0053 to 0059:** the x86_64 build's own work.

The x86_64 build doesn't take CrossOver's source release separately. The CrossOver fixes listed below came over with MetalSharp Wine's patches: 0020 to 0028, 0048 and 0049.

## CrossOver

Some macOS display, painting and wined3d fixes come from the Wine in CodeWeavers' CrossOver 26.3 source release, which is LGPL 2.1 or later like Wine. CrossOver marks them as hacks with its bug numbers, and the ports keep those markers. Where MetalSharp Wine changed the code, the source says "Modified for MetalSharp Wine" next to it.

| Patch (`patches/wine/`) | CrossOver origin | What MetalSharp Wine changed |
| --- | --- | --- |
| 0088 winemac display modes | Hack 18576: modes without kDisplayModeSafeFlag on Apple silicon | On for every native arm64 build (CrossOver checks for Rosetta) |
| 0089 winemac focus events | Hack 18896: keep a window's focus event when Wine makes it key | Ported |
| 0090 winemac BC7 textures | Hack 23422: decode BC7 2D array textures for OpenGL, credited to nastys; bcdec by iOrange (MIT or Unlicense) | Decodes every layer, keeps edge blocks inside the rows, handles a failed allocation |
| 0091 win32u cross-process child windows | Hack 23950: shared-memory window surface for a child of another process's window | Adapted to Wine 11.20's window surfaces; no longer leaks a surface and its section per window |
| 0092 win32u painting | Hacks 20969, 23394, 23427: WM_NCPAINT as a notification, WM_ERASEBKGND with a timeout | Ported |
| 0093 wined3d driver properties | Vulkan driver ID query | Ported |
| 0094 wined3d viewports | Bug 22877: no multiple viewports on MoltenVK | Ported |
| 0095 wined3d render area | Hack 20098: render area of attachment-less draws trimmed to the viewport on MoltenVK | Viewport's sign and framebuffer bounds fixed |
| 0096 wined3d swapchain images | Bug 18838: three swapchain images on MoltenVK | Ported |
| 0097 wined3d swapchain size | Hack 23854: a swapchain of at least 1x1 | Ported |
| 0098 wined3d GL format check | Hack 18775: no framebuffer check for GL_RGB_422_APPLE cube maps | Ported |

Patches 0099 to 0102, which follow these, are MetalSharp Wine's own.

## Proton

Patches 0141–0143 and 0159–0161 come from the port of Valve's [Proton](https://github.com/ValveSoftware/Proton) 11.0 to macOS in [metalsharp/Proton](https://github.com/metalsharp/Proton), branch `proton_11.0-macos`.

| Patch (`patches/wine/`) | Origin |
| --- | --- |
| 0141 per-game rules | Written for the port. The rules file it reads (`resources/appcompat.env`) is generated from Proton's launcher, `proton` (BSD-3-Clause, Valve Corporation), by metalsharp/Proton's `appcompat/extract.py` |
| 0142 EasyAntiCheat and BattlEye | The final state of 17 commits in [Valve's Wine](https://github.com/ValveSoftware/wine) (LGPL 2.1 or later), ported to Wine 11.20 as one commit; `programs/belauncher` is Valve's, unchanged. metalsharp/Proton's `ledger/` names the Valve commits |
| 0143 Linux system calls | Written for the port's Linux module host |
| 0159 anti-cheat runtime exports | Valve's Wine: the ntdll exports Valve's EasyAntiCheat and BattlEye runtimes import, ported to Wine 11.20 |
| 0160–0161 loading the Linux module host | Written for the port's Linux module host |

The Linux module host (0143 and 0160–0161) and the Easy Anti-Cheat half of 0142 were taken out again by later patches: Easy Anti-Cheat games run on the [Linux engine](#the-linux-engine). BattlEye's half of 0142 and the exports of 0159 stay.

## Contributors to Wine's patches

Every patch names its author. These are the people whose work is in `patches/wine` and `patches/wine-x86_64`, besides those above. The names are the ones on their commits.

| Author | Patches for arm64 | Patches for x86_64 | What they did |
|---|---|---|---|
| Zagrios | 0223–0250, 0252–0254, 0260 | | The Linux engine's display, sound and controller drivers, and Wine on an x86-64 Linux host with 16 KB pages |
| k33bs | 0255–0257, 0261–0263 | | The Linux engine's foreground window, mouse and swapchains |
| Logan | 0251 | | The Linux engine's microphone |
| George Karangioules | 0258 | | The Linux engine's drivers in 32-bit programs |
| ke7in-zz | 0259 | | The Linux engine's key window |
| José Luis Huertas | 0376, 0404–0406, 0409–0413, 0420, 0422, 0433 | 0222, 0232 | The heap's memory use and speed, DualShock 4 and DualSense pads, sound capture, scrolling and OpenGL surfaces |
| Mason | 0172, 0198–0204, 0275 | 0064–0071, 0080, 0107, 0111 | Programs that a game or launcher starts, missing Direct3D and debug help functions, and windows over a full screen game |
| rescosta | 0407, 0408 | | Faster and more exact returns to translated code |
| Radim Veselý | 0283 | | Keys that stay after a restart. The rest of Radim's work is under [WineForge](#wineforge) |
| Broyojo | 0359 | | The Mac driver's functions for an arm64 DXMT |
| Adam Franke | 0418 | 0217 | Sound that follows the output device |
| Piotr Caban | 0414 | 0221 | A server timeout, from upstream Wine |
| Elton John Quintos Espinoza | 0421 | | A memory leak in Apple's CrossArchitecture |

## The Linux engine

**voile-lkd** (`source/lkd`, `src/lkd`) is [Zagrios/voile-lkd](https://github.com/Zagrios/voile-lkd), the Linux engine of [Obelisk](https://github.com/Zagrios/Obelisk), by Zagrios and its contributors, with its history up to `23911c4`. It is GPL-3.0; the parts it derives from keep their licenses, listed in its `NOTICE`: HyperLinux (Apache-2.0), FEX-Emu (MIT) and the Linux uapi headers (GPL-2.0 WITH Linux-syscall-note, as numeric ABI facts only). MetalSharp's commits on top of it are marked as such in the branch's history (GPL-3.0, section 5a) and listed in its `NOTICE`:
- Build: FEX's bundled fmt, and its FEX submodule's URL.
- fexdarwin: thunk plugins for native libraries, a fresh host process at each guest `execve`, redirects at block entries, narrower self-modifying-code restarts, full code checks for chosen programs, and diagnostics.
- wsd: a covered window's frames are retired as shown, so its game keeps running.

Its FEX (`source/fex-darwin`) is [Zagrios/FEX](https://github.com/Zagrios/FEX) at `2a17283`: FEX-Emu with Zagrios's Darwin port, MIT. It is a separate tree from `source/fex`, which the ARM64EC and WoW64 builds use. Our commits on it (a 32-bit RIP store, thunk calls at the guest window's base) are not sent upstream.

`wine -linuxhost` also carries, in `lib/linuxhost`:

- **The Linux Wine**: `source/wine` built for x86-64 Linux. Its Linux-only drivers come from [Zagrios/voile-wine](https://github.com/Zagrios/voile-wine), by Zagrios and its contributors (LGPL 2.1 or later, as Wine): `wineobelisk.drv` (display and input through voile-lkd's window server), `wineobeliskaudio.drv`, `nptunix` (Neptune's unix side), the Obelisk gamepad bus in `winebus.sys`, and its ntdll, server and nsiproxy changes for an x86-64 Linux host on 16 KiB pages. The commits keep their authors. configure builds the drivers on Linux hosts only, and the host-page changes are guarded to Linux hosts, so the arm64 macOS build is unchanged.
- **Neptune** (`source/neptune`): [Zagrios/neptune](https://github.com/Zagrios/neptune), its guest DLLs and render server. Neptune is UTM's Direct3D 11, DXGI and Direct3D 12 driver for Windows guests (Copyright Turing Software LLC, MIT); Zagrios's fork adapts it to Wine on the Linux engine, and those changes are GPL-3.0. It comes with its trees of [Mesa](https://mesa3d.org) (Venus, `libvulkan_virtio.so`) and [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer), which keep their MIT licenses, and libepoxy (MIT). Our commits, marked in the branch's history and listed in its README: Venus on MoltenVK (no sync file descriptors), the window server's present in Mesa's headless WSI, the Vulkan library a signed render server opens, the back buffer named to Mullion so its views can take any format of its type group, and directx-native's shared texture descriptor, which d3dmetal-native uses.
- **d3dmetal-native** (`source/d3dmetal-native`): UTM's [d3dmetal-native](https://github.com/utmapp/d3dmetal-native) (Copyright Turing Software LLC, MIT) on [directx-native](https://github.com/osy/directx-native) (Apache-2.0), the engine's D3DMetal lane. Our commit makes it work with the arm64 D3DMetal of Game Porting Toolkit 4.0 beta 4. It opens Apple's framework where the app has it, unmodified: its script that patches a copy of D3DMetal is not used.
- **The session launcher** (`bin/launch.sh`): from [Zagrios/Obelisk](https://github.com/Zagrios/Obelisk)'s `launch.sh`, GPL-3.0. Changed for MetalSharp (its header says how). The front end beside it (`bin/linuxhost`) and the Steam bridge (`tools/steambridge`) are MetalSharp Wine's own.
- **The Debian root** (`root.tar.xz`): Voile's Debian trixie root (`linux-sources.txt`), whose packages keep their own licenses (`usr/share/doc/*/copyright` inside it).
- Mullion's native build, WineMetalGL's Linux engine module, and MetalVulkan's DXVK and VKD3D-Proton built as x86-64 and i386 PE: the same projects as the arm64 side's, under the same licenses.

## Upstream projects and our sources

Where the source of each part we build or change is. Unmodified libraries, fonts and payloads are in [Licenses](LICENSES.md), with their versions.

| Project | Authors | Source of what we ship |
| --- | --- | --- |
| [Wine](https://www.winehq.org/), arm64 | The Wine project; CodeWeavers' macOS work | `source/wine`; `patches/wine` against `wine-11.20`, with Wine 11.22 and 12.0-rc1 merged in |
| Wine, x86_64, on [WineForge](https://github.com/Alien4042x/WineForge)'s Wine 11.22 | The Wine project, Radim Vesely | `source/wine-x86_64`; `patches/wine-x86_64` against WineForge `a05564cf`, then after the merge of WineForge `ce7ab1bc`. Patch 0112 merges Wine 12.0-rc1 |
| [WFDXCompat](https://github.com/Alien4042x/WFDXCompat) | Radim Vesely | `source/wfdxcompat` |
| Native Steam bridge: `lsteamclient` and ntdll's bridge | Valve (Proton's `lsteamclient`), [NotProton](https://github.com/NotProtonNot/NotProton)'s macOS changes, WineForge's contributors | `source/wine` and `source/wine-x86_64`, from WineForge |
| [FEX](https://github.com/FEX-Emu/FEX) | FEX-Emu's contributors | `source/fex`; `patches/fex` against FEX-2610 |
| [Mullion](https://github.com/dttdrv/mullion), on [DXMT](https://github.com/3Shain/dxmt) | Feifan He for CodeWeavers, Mullion's contributors | [aaf2tbz/mullion](https://github.com/aaf2tbz/mullion), branch `metalsharp-2.1-main` |
| [VKD3D-Proton](https://github.com/HansKristian-Work/vkd3d-proton) | Hans-Kristian Arntzen and contributors | [metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan), as patches |
| [DXVK](https://github.com/doitsujin/dxvk) and [d7vk](https://github.com/WinterSnowfall/d7vk) | Philip Rebohle, WinterSnowfall and contributors | [metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan), `dxvk/` |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK) and SPIRV-Cross | The Khronos Group, Brenwill Workshop and contributors | [metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan), as patches |
| [WineMetalGL](https://github.com/metalsharp/WineMetalGL) | MetalSharp | Its repository; `source/winemetalgl` for the arm64 Wine module |
| [MetalCL](https://github.com/metalsharp/MetalCL) | MetalSharp | Its repository, as released |
| [MetalVR](https://github.com/metalsharp/MetalVR) | MetalSharp; ALVR's, OpenHMD's and OpenComposite's contributors | Its repository, with its patches to them |
| D3DMetal pipeline cache, from [MacGameFix](https://github.com/MathiasKowoll/MacGameFix) | Mathias Kowoll, tlzxsun, MetalSharp | [`tools/d3dmetal-cache`](../tools/d3dmetal-cache) |
| [Mesa](https://mesa3d.org)'s KosmicKrisp and Zink | Mesa's contributors | Its release, with `patches/mesa` |
| [GStreamer](https://gstreamer.freedesktop.org) | GStreamer's contributors | Its release, with `patches/gst-plugins-bad` |

A release's binaries are built from the commits that `main` pins at that release. Local debugging changes never go into one.

## Apple's Metal Shader Converter

`lib/libmetalirconverter.dylib` is Apple's Metal Shader Converter library. It is proprietary. MoltenVK loads it at runtime to convert the DXIL shaders of the VKD3D-Proton lane (`GRAPHICS_BACKEND=vkd3d`) into Metal libraries, which skips compiling MSL text at run time ([MSC-BRIDGE-CONTRACT.md](MSC-BRIDGE-CONTRACT.md)). It is used for nothing else. `METALSHARP_MSC=0` turns it off, and if it is missing, shaders go through SPIR-V as before.

Apple's agreement, section 2B, allows installing, using, testing and distributing the library "for the sole purpose of shader conversion", which is what MoltenVK uses it for. The bundle ships only the library, as Apple published it:
- **Unmodified:** section 2E forbids modifying or reverse engineering it. `scripts/package.sh` leaves it out of its rpath rewriting and re-signing, and `scripts/sign-app.sh` keeps Apple's signature on it.
- **Apple hardware only, with its notices:** sections 2C and 2D limit it to Apple-branded systems, which is the only place MetalSharp Wine runs, and require its notices to be kept. Apple's agreement and acknowledgements ship in `share/licenses/metal-shaderconverter/`.

Apple's agreement governs. [MetalVulkan's page](https://github.com/metalsharp/MetalVulkan/blob/main/docs/metal-shader-converter.md) has the details.

## Apple's D3DMetal

`MetalSharp-Wine-x86_64.app` carries D3DMetal from Apple's Game Porting Toolkit 4.0 beta 4: Apple's `external` folder, with `D3DMetal.framework`, and the x86_64 Wine modules (`d3d11`, `d3d12`, `dxgi`, `nvapi64`, `nvngx-on-metalfx` and the rest), in `share/metalsharp/runtime/d3dmetal-gptk4-beta4`, and Game Porting Toolkit 3.0's in `d3dmetal-gptk3`, for macOS below 27. `MetalSharp-Wine.app`, the arm64 build, carries the same Game Porting Toolkit 4.0 beta 4, the first with arm64 code, in `share/metalsharp/runtime/d3dmetal-gptk4-beta4` (`scripts/stage-d3dmetal.sh`): `D3DMetal.framework` and the rest of Apple's `external` folder, and the arm64 Wine modules. Apple's own x86_64 translation layer, CrossArchitecture, comes with it: x86 code runs through FEX, and a 64-bit program's in CrossArchitecture when it is started with `METALSHARP_CROSSARCHITECTURE=1`. Wine loads it from there, as Apple ships it. D3DMetal is proprietary and runs the `GRAPHICS_BACKEND=d3dmetal` lane only, on the arm64 side and, from the same copy, on the Linux engine.

Apple's Game Porting Toolkit license allows distributing it, with these conditions:
- **Non-commercial only (section 2A(iii)):** MetalSharp Wine is free, and D3DMetal is shipped with it for nothing.
- **Shipped whole (section 2C):** the framework may be distributed separately only in its entirety, and the redistributables individually. Both apps carry the framework whole.
- **Apple hardware only (section 2C):** MetalSharp Wine runs only on Macs.
- **Unmodified (section 2D):** neither app modifies or re-signs D3DMetal. `scripts/package-x86_64.sh`, `scripts/package.sh` and `scripts/sign-app.sh` keep Apple's signature on all Apple-signed code.
- **Notices kept (section 2A):** Apple's license and acknowledgements ship next to it and in `share/licenses/d3dmetal/`.

Apple's license governs.
