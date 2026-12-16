# Provenance and licenses

MetalSharp Wine combines its own work with code from several projects. This file records where that code comes from, who wrote it, and the license it is under. The original copyright and license notices in each source file take precedence over this summary.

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

0099 (Wine brought to the front when it shows a window), 0100 (wined3d's Vulkan renderer at feature level 10 and above on MoltenVK) 0101 (a NativeFullscreen Mac Driver option for WineForge's native fullscreen, off for ELDEN RING) and 0102 (a game's saved resolution fitted to the main display after it changed) are MetalSharp Wine's own.

## Proton

Patches 0141–0143 and 0159–0161 come from the port of Valve's [Proton](https://github.com/ValveSoftware/Proton) 11.0 to macOS in [metalsharp/Proton](https://github.com/metalsharp/Proton), branch `proton_11.0-macos`.

| Patch (`patches/wine/`) | Origin |
| --- | --- |
| 0141 per-game rules | Written for the port. The rules file it reads (`resources/appcompat.env`) is generated from Proton's launcher, `proton` (BSD-3-Clause, Valve Corporation), by metalsharp/Proton's `appcompat/extract.py` |
| 0142 EasyAntiCheat and BattlEye | The final state of 17 commits in [Valve's Wine](https://github.com/ValveSoftware/wine) (LGPL 2.1 or later), ported to Wine 11.20 as one commit; `programs/belauncher` is Valve's, unchanged. metalsharp/Proton's `ledger/` names the Valve commits |
| 0143 Linux system calls | Written for the port's Linux module host |
| 0159 anti-cheat runtime exports | Valve's Wine: the ntdll exports Valve's EasyAntiCheat and BattlEye runtimes import, ported to Wine 11.20 |
| 0160–0161 loading the Linux module host | Written for the port's Linux module host |

Patches 0144–0157 are fixes to MetalSharp Wine found by running Wine's test suite, 0158 set the version to 7.0, 0162 sets it to 6.5, the version that release ships as, 0163 fixes Steam's browser flags after Steam's November 2026 update, 0164 has Steam's web helper run SwiftShader for WebGL only, 0165 does the same for Ubisoft Connect's browser, 0166 for every Chromium browser, 0167 installs the Edge WebView2 Runtime for the programs that use it and keeps WebView2 off DirectComposition, and 0168 shows a child window drawn from another process than its parent's (Edge WebView2's) through a remote layer, leaving CrossOver's shared-memory surface (0091) for a child the driver gives none. 0169 adds the folders of a program's `AppDefaults` Mono key to the ones its assemblies are found in, 0170 moves Wine Mono to 11.3.99 (its main at `c019b64ba8`), and 0171 sets the version to 7.0.

The Linux module host (patches 0143 and 0160–0161, `source/linuxhost`, `lib/linuxhost`) and the Easy Anti-Cheat half of patch 0142 are removed again (reverted in later patches): Easy Anti-Cheat games move to MetalSharp's Linux engine. BattlEye's half of 0142 and the exports of 0159 stay.

## voile-lkd

The Linux engine (`source/lkd`, `src/lkd`) is [Zagrios/voile-lkd](https://github.com/Zagrios/voile-lkd), Voile's Linux engine for [Obelisk](https://github.com/Zagrios/Obelisk), by Zagrios and its contributors, with its history up to `23911c4`. It is GPL-3.0; the parts it derives from keep their licenses, listed in its `NOTICE`: HyperLinux (Apache-2.0), FEX-Emu (MIT) and the Linux uapi headers (GPL-2.0 WITH Linux-syscall-note, as numeric ABI facts only). MetalSharp's commits on top of it are marked as such in the branch's history (GPL-3.0, section 5a) and listed in its `NOTICE`:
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

## Other upstream projects

| Project | Authors | License | Source of what we ship |
| --- | --- | --- | --- |
| [Wine](https://www.winehq.org/) | The Wine project | LGPL 2.1 or later | `source/wine` branch; `patches/wine/` against the upstream tag |
| CrossOver macOS work | CodeWeavers | LGPL 2.1 or later (as part of Wine) | Same |
| Wine (x86_64 build), on [WineForge](https://github.com/Alien4042x/WineForge)'s Wine 11.22 | The Wine project, Radim Vesely | LGPL 2.1 or later | `source/wine-x86_64` branch; `patches/wine-x86_64/` against WineForge `a05564cf`, then after the merge of WineForge `ce7ab1bc`; Wine 12.0-rc1 is merged in by patch 0112 |
| [WFDXCompat](https://github.com/Alien4042x/WFDXCompat) | Radim Vesely | LGPL 2.1 or later | `source/wfdxcompat` branch |
| Native Steam bridge (x86_64 build): `lsteamclient` and ntdll's bridge | Valve (Proton's `lsteamclient`), [NotProton](https://github.com/NotProtonNot/NotProton)'s macOS adaptations, WineForge contributors | `lsteamclient`: Valve's Steamworks SDK license (`share/licenses/lsteamclient`); ntdll's bridge: LGPL 2.1 or later | In `source/wine-x86_64`, from WineForge's Wine 11.22 |
| [FEX](https://github.com/FEX-Emu/FEX) | FEX-Emu contributors | MIT | `source/fex` branch; `patches/fex/` |
| [Mullion](https://github.com/dttdrv/mullion), based on [DXMT](https://github.com/3Shain/dxmt) | Feifan He for CodeWeavers, Mullion contributors | LGPL 2.1 or later | aaf2tbz/mullion, branch `metalsharp-2.1-main` |
| [VKD3D-Proton](https://github.com/HansKristian-Work/vkd3d-proton) | Hans-Kristian Arntzen and contributors | LGPL 2.1 | metalsharp/VKD3D-Proton-MacOS |
| [MoltenVK](https://github.com/KhronosGroup/MoltenVK), SPIRV-Cross | The Khronos Group, Brenwill Workshop and contributors | Apache 2.0 | metalsharp/VKD3D-Proton-MacOS (`sources/MoltenVK`) |
| [DXVK](https://github.com/doitsujin/dxvk) | Philip Rebohle and contributors | zlib | Unmodified release |
| WineMetalGL | MetalSharp | LGPL 3.0 | `source/winemetalgl` branch |
| GStreamer, FreeType, GnuTLS, SDL2, FFmpeg and the other libraries in `deps/` | Their authors | Their own licenses | Unmodified upstream releases, but gst-plugins-bad's applemedia plugin, which `patches/gst-plugins-bad` cuts down to the VideoToolbox decoder |
| DXC, d3dcompiler_47 | Microsoft | Microsoft redistribution terms | Unmodified redistributables |
| Edge WebView2 Evergreen bootstrapper (`share/wine/webview2`) | Microsoft | Microsoft Edge WebView2 distribution terms | Unmodified; it downloads the WebView2 Runtime from Microsoft when a program needs it |
| Metal Shader Converter library (`libmetalirconverter.dylib`, 4.0 beta 3) | Apple Inc. | Apple's Software License Agreement for Metal Shader Converter (proprietary) | Unmodified and Apple-signed, from metalsharp/VKD3D-Proton-MacOS's `deps-metal-shaderconverter-4.0b3` release |
| D3DMetal (Game Porting Toolkit 4.0 beta 4, and 3.0 in the x86_64 build for macOS below 27) | Apple Inc. | Apple's Game Porting Toolkit license (proprietary, non-commercial distribution) | Unmodified and Apple-signed, from Apple's Game Porting Toolkit |

### Apple's Metal Shader Converter

`lib/libmetalirconverter.dylib` is Apple's Metal Shader Converter library. It is proprietary and the only closed-source component in the bundle. MoltenVK loads it at runtime to convert the DXIL shaders of the VKD3D-Proton lane (`GRAPHICS_BACKEND=vkd3d`) into Metal libraries, which skips compiling MSL text at run time ([MSC-BRIDGE-CONTRACT.md](MSC-BRIDGE-CONTRACT.md)). It is used for nothing else. `METALSHARP_MSC=0` turns it off, and if it is missing, shaders go through SPIR-V as before.

Apple's agreement, section 2B, allows installing, using, testing and distributing the library "for the sole purpose of shader conversion", which is what MoltenVK uses it for. The bundle ships only the library, as Apple published it:
- **Unmodified:** section 2E forbids modifying or reverse engineering it. `scripts/package.sh` leaves it out of its rpath rewriting and re-signing, and `scripts/sign-app.sh` keeps Apple's signature on it.
- **Apple hardware only, with its notices:** sections 2C and 2D limit it to Apple-branded systems, which is the only place MetalSharp Wine runs, and require its notices to be kept. Apple's agreement and acknowledgements ship in `share/licenses/metal-shaderconverter/`.

Apple's agreement governs; the details are in VKD3D-Proton-MacOS's README, under third-party licenses.

### Apple's D3DMetal

`MetalSharp-Wine-x86_64.app` carries D3DMetal from Apple's Game Porting Toolkit 4.0 beta 4: Apple's `external` folder, with `D3DMetal.framework`, and the x86_64 Wine modules (`d3d11`, `d3d12`, `dxgi`, `nvapi64`, `nvngx-on-metalfx` and the rest), in `share/metalsharp/runtime/d3dmetal-gptk4-beta4`, and Game Porting Toolkit 3.0's in `d3dmetal-gptk3`, for macOS below 27. `MetalSharp-Wine.app`, the arm64 build, carries the same Game Porting Toolkit 4.0 beta 4, the first with arm64 code, in `share/metalsharp/runtime/d3dmetal-gptk4-beta4` (`scripts/stage-d3dmetal.sh`): `D3DMetal.framework` and the rest of Apple's `external` folder, and the arm64 Wine modules. Apple's own x86_64 translation layer, CrossArchitecture, comes with it: x86 code runs through FEX, and a 64-bit program's in CrossArchitecture when it is started with `METALSHARP_CROSSARCHITECTURE=1`. Wine loads it from there, as Apple ships it. D3DMetal is proprietary and runs the `GRAPHICS_BACKEND=d3dmetal` lane only, on the arm64 side and, from the same copy, on the Linux engine.

Apple's Game Porting Toolkit license allows distributing it, with these conditions:
- **Non-commercial only (section 2A(iii)):** MetalSharp Wine is free, and D3DMetal is shipped with it for nothing.
- **Shipped whole (section 2C):** the framework may be distributed separately only in its entirety, and the redistributables individually. Both apps carry the framework whole.
- **Apple hardware only (section 2C):** MetalSharp Wine runs only on Macs.
- **Unmodified (section 2D):** neither app modifies or re-signs D3DMetal. `scripts/package-x86_64.sh`, `scripts/package.sh` and `scripts/sign-app.sh` keep Apple's signature on all Apple-signed code.
- **Notices kept (section 2A):** Apple's license and acknowledgements ship next to it and in `share/licenses/d3dmetal/`.

Apple's license governs.

Every bundle carries these licenses in `share/licenses/`, and next to each runtime in `lib/` (for example `lib/mullion/LICENSE` and `lib/wfdxcompat/LICENSE`; the x86_64 app has WFDXCompat's in `share/metalsharp/runtime/wfdxcompat/LICENSE`). Wine's `NOTICES.md`, with the notices of the third-party code Wine imports, is in `share/licenses/wine/`.

A release's binaries are built from the commits of the branches above at the time of that release, and the modified LGPL components' source is published there. Local debugging changes that aren't committed never go into a release build.
