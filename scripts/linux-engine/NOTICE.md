<img src="https://raw.githubusercontent.com/metalsharp/MetalSharp-Wine/main/docs/images/linux-engine.svg" alt="" width="100%">

# wine -linuxhost: notices

`wine -linuxhost` (this folder, `Contents/lib/linuxhost`) is MetalSharp Wine's Linux engine. Most of it is the work of
**Zagrios and the contributors of [Obelisk](https://github.com/Zagrios/Obelisk)**, whose Linux engine this is, on the
projects named below, and it is distributed here under their licenses. The license texts are beside this file.

## From Obelisk's projects

| Part | Here | From | License |
|---|---|---|---|
| The engine: LKD (the Linux system calls), `fexdarwin-run`, `wsd` and `wsdctl` (the window server), `obelisk-input` | `engine/` | [Zagrios/voile-lkd](https://github.com/Zagrios/voile-lkd) | GPL-3.0 (`voile-lkd.txt`); the works it derives from are in `voile-lkd-NOTICE.txt` |
| FEX with the Darwin port | inside `engine/fexdarwin-run` | [Zagrios/FEX](https://github.com/Zagrios/FEX), from [FEX-Emu](https://github.com/FEX-Emu/FEX) | MIT (`fex.txt`) |
| Neptune: Direct3D for the guest, and the render server | `windows/d3d11.dll`, `dxgi.dll`, `d3d12.dll`, `graphics/` | [Zagrios/neptune](https://github.com/Zagrios/neptune): UTM's Direct3D driver, Copyright Turing Software LLC, adapted by Zagrios to Wine on the Linux engine | Neptune itself: MIT (`neptune-MIT.txt`). Zagrios's changes: GPL-3.0 (`neptune.txt`) |
| The Linux Wine's drivers for the engine: `wineobelisk.drv`, `wineobeliskaudio.drv`, `nptunix`, the Obelisk gamepad bus, and the changes for an x86-64 Linux host on 16 KiB pages | `wine/` | [Zagrios/voile-wine](https://github.com/Zagrios/voile-wine) | LGPL-2.1-or-later, as Wine (`wine.txt`, `wine-LGPL.txt`) |
| The session launcher | `bin/launch.sh` | [Zagrios/Obelisk](https://github.com/Zagrios/Obelisk), `crates/game-runtime/src/wine/linux_engine/launch.sh` | GPL-3.0 (the text of `voile-lkd.txt`) |
| The Debian root | `root.tar.xz` | [Zagrios/voile](https://github.com/Zagrios/voile)'s Debian trixie root | each package's own, in `usr/share/doc/*/copyright` inside it |

## From other projects

| Part | Here | From | License |
|---|---|---|---|
| Mesa: Venus, and the trees Neptune builds on | `wine/lib/vulkan/`, `graphics/` | [Mesa](https://mesa3d.org) | MIT (`mesa.rst`) |
| virglrenderer | `graphics/` | [virglrenderer](https://gitlab.freedesktop.org/virgl/virglrenderer) | MIT (`virglrenderer.txt`) |
| libepoxy | `graphics/lib/` | [libepoxy](https://github.com/anholt/libepoxy) | MIT (`libepoxy.txt`) |
| SDL 3 | inside `engine/obelisk-input` | [SDL](https://libsdl.org) | zlib (`sdl3.txt`) |
| Wine, built for x86-64 Linux | `wine/` | MetalSharp Wine's own Wine (`source/wine`) | LGPL-2.1-or-later (`wine.txt`, `wine-LGPL.txt`) |
| Mullion's native build | `graphics/lib/libmullion-native.dylib` | [Mullion](https://github.com/aaf2tbz/mullion), a DXMT fork; its native build has the work of Zagrios and osy from [Zagrios/dxmt](https://github.com/Zagrios/dxmt) | LGPL-2.1-or-later (`mullion.txt`) |
| d3dmetal-native | `graphics/lib/libd3dmetal-native.dylib` | [utmapp/d3dmetal-native](https://github.com/utmapp/d3dmetal-native), Copyright Turing Software LLC, with [directx-native](https://github.com/osy/directx-native) | MIT (`d3dmetal-native.txt`), Apache-2.0 (`directx-native.txt`) |
| DXVK and VKD3D-Proton | `windows/dxvk/`, `windows/vkd3d-proton/` | MetalVulkan's builds | zlib (`dxvk.txt`), LGPL-2.1 (`vkd3d-proton.txt`) |
| WineMetalGL's bridge | `opengl/` | [WineMetalGL](https://github.com/metalsharp/WineMetalGL) | LGPL-3.0 |

## MetalSharp Wine's own

The front end (`bin/linuxhost`) and the Steam bridge (`wine/share/steambridge/steambridge.exe`) are MetalSharp Wine's,
under the AGPL-3.0.

## Source

The source of everything here, with MetalSharp's changes to it, is in
[metalsharp/MetalSharp-Wine](https://github.com/metalsharp/MetalSharp-Wine): the branches `source/lkd`,
`source/fex-darwin`, `source/neptune`, `source/d3dmetal-native` and `source/wine`, at the commits its `main` branch
pins, and `main` itself
(`scripts/linux-engine`, `tools/steambridge`). `VERSION`, in this folder, names the commits a build was made from.
