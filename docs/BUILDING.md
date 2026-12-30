<img src="images/building.svg" alt="" width="100%">

# Building MetalSharp Wine

- [Source](#source)
- [What you need](#what-you-need)
- [Build the arm64 app](#build-the-arm64-app)
- [What it takes from elsewhere](#what-it-takes-from-elsewhere)
- [Each step's script](#each-steps-script)
- [Signing and checks](#signing-and-checks)
- [The x86_64 app](#the-x86_64-app)
- [Testing the D3DMetal pipeline cache](#testing-the-d3dmetal-pipeline-cache)

## Source

The modified sources are kept in this repository as branches, and `main` links them as submodules in `src/`, pinned to the commits each release is built from:

| Submodule | Branch | Contents |
|---|---|---|
| `src/wine` | [`source/wine`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/wine) | Wine 12.0-rc1 + WineForge + MetalSharp. `patches/wine` is the same work as patches against `wine-11.20`; the branch also merges Wine 11.22 and its macOS fixes (#64, #107), and Wine 12.0-rc1 (#203, patch 0285) |
| `src/wine-x86_64` | [`source/wine-x86_64`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/wine-x86_64) | **x86_64 build:** Wine 12.0-rc1 on WineForge's port of Wine 11.22, plus MetalSharp's commits. `scripts/fetch-sources.sh x86_64` fetches it ([`docs/X86_64.md`](X86_64.md)) |
| `src/FEX` | [`source/fex`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/fex) | FEX-2610 + MetalSharp's commits. They are not sent upstream |
| `src/winemetalgl` | [`source/winemetalgl`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/winemetalgl) | WineMetalGL's arm64 Wine module |
| `src/wfdxcompat` | [`source/wfdxcompat`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/wfdxcompat) | WineForge DXCompat, built ARM64EC: the Rockstar launcher companion for Mullion, and the D3D11 frontend for D3DMetal |
| `src/lkd` | [`source/lkd`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/lkd) | `wine -linuxhost`'s engine: [voile-lkd](https://github.com/Zagrios/voile-lkd) by Zagrios, with its history, and our commits (its build; fexdarwin's thunk plugins and host re-exec at execve). Its FEX comes from `source/fex-darwin`, Zagrios/FEX `2a17283` with FEX-Emu's history. It runs x86-64 Linux programs in native arm64 processes: LKD serves their Linux system calls and FEX translates their code. The Linux Wine it runs is `src/wine` built for x86-64 Linux (`build-wine-linuxhost.sh`) |
| `src/neptune` | [`source/neptune`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/neptune) | `wine -linuxhost`'s graphics: [Neptune](https://github.com/Zagrios/neptune) by Zagrios (its Direct3D 11 and 12 guest driver, drawn by Mullion's native build), with its Mesa and virglrenderer, from which `build-venus.sh` builds Venus (the guest's Vulkan, on MetalSharp's MoltenVK) |
| `src/d3dmetal-native` | [`source/d3dmetal-native`](https://github.com/metalsharp/MetalSharp-Wine/tree/source/d3dmetal-native) | `wine -linuxhost`'s D3DMetal lane: UTM's [d3dmetal-native](https://github.com/utmapp/d3dmetal-native), which gives Neptune's render server Direct3D 11 and 12 from Apple's D3DMetal, and our commit for the arm64 D3DMetal of Game Porting Toolkit 4.0 beta 4 |
| `src/mullion` | [aaf2tbz/mullion](https://github.com/aaf2tbz/mullion) `metalsharp-2.1-main` | Mullion (DXMT fork). Developed there and sent upstream to [dttdrv/mullion](https://github.com/dttdrv/mullion) as pull requests |
| `src/metalvulkan` | [metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan) `main` | MetalVulkan: MetalSharp's MoltenVK (Vulkan 1.4 on Metal), and VKD3D-Proton (`GRAPHICS_BACKEND=vkd3d`, D3D12) and DXVK (`dxvk/`, with d7vk: DXGI and Direct3D 11 to 3) on it. VKD3D-Proton and MoltenVK are patches on the upstream projects; DXVK is in the repository, built as ARM64X and i386 for the dxvk lane and the vkd3d lane alike |
| `src/metalvr` | [metalsharp/MetalVR](https://github.com/metalsharp/MetalVR) `main` | MetalVR: an OpenXR runtime for Windows VR games on Mullion's Direct3D 11 (`metalvr_openxr.dll`), and `metalvrd`, the native server that composes and encodes their frames and streams them to a headset through ALVR. `scripts/build-metalvr.sh` builds it with its own scripts and installs it ([its `docs/METALSHARP_WINE.md`](https://github.com/metalsharp/MetalVR/blob/main/docs/METALSHARP_WINE.md)). |

The branches are full source trees with their upstream history (Wine's is large), which is why they are linked rather than merged into `main`. `legacy-1.x` holds the previous MetalSharp Wine (VKMT) history.

The same changes are in `patches/` as git patches against the upstream tags. `patches/wine/0042` is a pointer to WineForge's Steam bridge commit, because that commit vendors about 66 MB.

| Path | Contents |
|---|---|
| `scripts/` | Build, staging, test, audit, benchmark, packaging and signing scripts |
| `patches/` | `wine/`, `fex/`, `mullion/`, `winemetalgl/`, `mesa/` (applied by `build-kosmickrisp.sh`), `gst-plugins-bad/` (GStreamer's VideoToolbox decoder, applied by `build-deps.sh` and `build-deps-x86_64.sh`), and `wine-x86_64/` (the x86_64 build, against WineForge `a05564cf`) |
| `resources/` | The app icon (`MetalSharp-Wine.icon`, an Icon Composer document), and the license texts of what comes as binaries (`licenses/`) |
| `tests/src/` | Smoke tests and benchmarks (native ARM64, x86_64 and i386) |
| `docs/` | These pages. `scripts/docs-images.py` draws their images |

## What you need

- Xcode 26 and its Metal Toolchain (`xcodebuild -downloadComponent MetalToolchain`).
- A macOS 15 SDK (`MacOSX15.x.sdk`, from Xcode 16), as `MACOS15_SDK`. Packaging uses it to hold the payloads that were linked on a newer macOS to macOS 15, after checking they need nothing newer (`scripts/macos-floor.py`).
- These Homebrew tools: cmake, ninja, meson, pkgconf, bison, flex, nasm, gettext, gperf, zstd, xz, osslsigncode and gh (signed in), plus llvm, spirv-llvm-translator and libclc for KosmicKrisp and Zink, and a Rust toolchain (`cargo`, from rustup) for MetalVR.
- For an app that runs, a Developer ID certificate (`SIGN_IDENTITY`) and a provisioning profile with the cross-architecture entitlement (`PROFILE`, or the first one in `signing/`).

## Build the arm64 app

```bash
git clone --recurse-submodules https://github.com/metalsharp/MetalSharp-Wine.git
```

Or, in an existing clone:

```bash
zsh scripts/fetch-sources.sh
```

Then:

```bash
MACOS15_SDK=<path>/MacOSX15.5.sdk SIGN_IDENTITY=<Developer ID> zsh scripts/build-all.sh
```

That builds `dist/MetalSharp-Wine.app`, with everything the release carries, in this order (`build-all.sh --list`):
1. The toolchain (llvm-mingw 20261020, `fetch-toolchain.sh`), and the dependencies.
2. Wine, then FEX.
3. Mullion, with its NGX core and NVAPI.
4. WineMetalGL and WFDXCompat.
5. The VKD3D-Proton lane with MetalSharp's MoltenVK and the DXBC converter (`build-vkd3d-proton.sh`), and DXVK (`build-dxvk-macos.sh`), both from `src/metalvulkan`.
6. The shader compilers, Mono and Gecko, the fonts, innoextract and cabextract.
7. The MetalSharp app's payloads, KosmicKrisp, Zink and MetalVR.
8. The tests.
9. The Mach-O audit, the package (`dist/metalsharp-wine-<version>-arm64`, and its tarball), and the signed app.

It checks the tools, `MACOS15_SDK` and `src/` before it starts. Each step logs to `logs/build-all/<n>-<step>.log`. When one fails, the run stops and names its log, and `build-all.sh <step>` carries on from there. `SKIP="metalvr zink"` leaves steps out.

## What it takes from elsewhere

Some steps take what this repository does not build:
- **Mullion's NGX core** (DLSS on MetalFX) has to carry Mullion's signature, so `build-mullion.sh` needs one of:
  - `MULLION_NGX_SIGNING_KEY_FILE`, the signing key.
  - `MULLION_SIGNED_NGX_DIR`, a signed core.

  Without either, `build-all.sh` fetches the newest core Mullion's `sign-ngx` workflow signed for an `src/mullion` whose NGX sources are the same (`fetch-signed-ngx.sh`, from `aaf2tbz/mullion`'s draft releases, so `gh` must be signed in as a collaborator). That script says how to sign one when none matches. `MULLION_NGX_UNSIGNED=1` builds without DLSS.
- **The MetalSharp app's payloads** (Goldberg, the Steam installer, FNA/XNA, Unity Mono, SDL3, the shims, the host runtime) come from MetalSharp's bundles in `downloads/metalsharp-bundles/extract` when they are there. Otherwise `fetch-metalsharp-assets.sh` takes them from a MetalSharp Wine release: from `fetch-metalsharp-assets.sh <MetalSharp-Wine.app>`, or, with no argument, from the 8.0 tarball (about 1 GB, checked against its SHA-256).

## Each step's script

WineMetalGL's `opengl32.dll` is installed as the builtin `opengl32` (`lib/wine`), as Mullion's DLLs are, so a prefix's System32 copy is WineMetalGL's. Wine's own is in `lib/wine-opengl`, for `OPENGL_BACKEND=wine`. Run `build-winemetalgl.sh` again after `build-wine.sh install`, which puts Wine's back.

MetalCL's `opencl.dll` is the builtin `opencl` in the same way, with Wine's own in `lib/wine-opencl` for `OPENCL_BACKEND=wine`. `stage-metalcl.sh` downloads MetalCL's release for both Wines, and `package.sh` and `package-x86_64.sh` put it in the app (`install-metalcl.sh`). They stop when it is missing; `NO_METALCL=1` builds the arm64 app without it.

Each step is also its own script:
- `build-deps.sh`, `build-wine.sh` and `build-fex.sh`
- `build-llvm23.sh` (which `build-mullion.sh` and `build-mullion-x86_64.sh` run when needed; it fetches LLVM 23.1.7's sources) and `build-mullion.sh`
- `build-winemetalgl.sh`
- `build-wfdxcompat.sh` (after `build-mullion.sh`)
- `wine -linuxhost`'s Linux engine (`SKIP=linuxhost` leaves all of it out; needs `zig` and `meson`):
  - `build-lkd.sh`: voile-lkd (`fexdarwin-run`, `wsd`, `wsdctl`, `obelisk-input`) in `build/lkd/stage`, with its x86-64 tests
  - `build-wine-linuxhost.sh`: `src/wine` for x86-64 Linux (zig cc for glibc 2.36, llvm-mingw for the PE side), with the pinned Debian trixie root and the sysroot of `linux-sources.txt`. `build-wine.sh` configures `src/wine` in its own tree, so this builds from a clean copy in `build/linux/src/wine`
  - `build-neptune.sh`, then `build-venus.sh`: Neptune's guest DLLs and render server, then Venus (the render server with `-Dvenus=true`, and Mesa's `libvulkan_virtio.so` for the guest)
  - `build-mullion-native.sh`: Mullion's native build, which draws Neptune's Direct3D
  - `build-d3dmetal-native.sh`: d3dmetal-native, which draws it on the D3DMetal lane with the framework `stage-d3dmetal.sh` puts in the app
  - `build-winemetalgl-linuxhost.sh`: WineMetalGL's Linux engine module (the guest `winemetalgl.so` and the bridge that runs the arm64 core)
  - `build-dxvk-vkd3d-linuxhost.sh`: MetalVulkan's DXVK and VKD3D-Proton as x86-64 and i386 PE (the engine can't load ARM64X)
  - `stage-linuxhost.sh`: their layout in `install/lib/linuxhost`, which the package carries; the Debian root goes in as one archive (`root.tar.xz`, which macOS's own `tar` unpacks)
- `build-metalvr.sh`: VR. `metalvr-prefix.sh` then makes MetalVR a prefix's OpenXR runtime
- `build-vkd3d-proton.sh`, which runs `src/metalvulkan`'s own scripts, then `stage-moltenvk.sh` and `stage-vkd3d-proton.sh`
- `build-dxvk-macos.sh` then `stage-dxvk.sh`
- `stage-shader-compilers.sh`
- `stage-d3dmetal.sh`: Apple's D3DMetal, from a copy of Game Porting Toolkit 4.0 beta 4's `redist/lib` with its `License.rtf` and `Acknowledgements.rtf` in `downloads/d3dmetal-gptk4-beta4` (or `D3DMETAL_ARM64`). It is Apple's download, so nothing fetches it; without it the app has no D3DMetal lane
- `fetch-addons.sh` (Mono and Gecko) and `fetch-fonts.sh`
- `build-innoextract.sh` and `build-cabextract.sh`
- `fetch-metalsharp-assets.sh`, `stage-metalsharp-assets.sh` and `stage-metalsharp-redist.sh`
- `build-kosmickrisp.sh`, which fetches Mesa and applies `patches/mesa`, then `build-zink.sh`
- `build-tests.sh`, `audit-macho.sh`, `package.sh` (with `stage-licenses.sh`), `sign-app.sh`, `smoke-routes.sh`, `smoke-steam.sh` and `smoke-linuxhost.sh`

## Signing and checks

`sign-app.sh` builds `MetalSharp-Wine.app` with the hardened runtime and compiles the icon (`actool`, from Xcode). It needs a Developer ID certificate and a provisioning profile with the cross-architecture entitlement.

**`smoke-routes.sh <app>`** runs last, on the signed app (build-all.sh's `smoke` step; `package-x86_64.sh` runs it on the x86_64 app). For each graphics lane (Mullion, VKD3D / DXVK, and D3DMetal where the app carries it, on macOS 27 and later for the arm64 one) it starts the D3D11 probe and NVAPI probe from a folder with a `.metalsharp/launch.env` and DLSS, both directly and from `cmd.exe` as Steam starts games, and fails unless they get the launch environment (`GRAPHICS_BACKEND`, `MTL_HUD_ENABLED`), the NVIDIA GPU (RTX 4080), NVAPI and, on Mullion, Mullion's log. It also fails when a program's OpenCL is not MetalCL. It needs the Mac's GPU, so it runs where the apps are built, not in CI; an app it fails is not released.

**`smoke-steam.sh <app> [Steam folder]`** starts Steam, logged out, in a new prefix three times and waits for its window. It reads an installed Windows Steam from `STEAM_DIR`, without its login, games or settings. `build-all.sh` needs `STEAM_DIR` when `SIGN_IDENTITY` is set, and skips the step for an ad hoc build without it.

**`smoke-linuxhost.sh <app>`** (build-all.sh's `smoke-linuxhost` step) checks `wine -linuxhost` on the signed app, in a prefix of its own: the Linux Wine starts, and the programs in `tests/linuxhost` render and present a window through each route: Direct3D 11 and 12 through Neptune (on Mullion, and on D3DMetal on macOS 27 and later), OpenGL 4.6 through WineMetalGL, Vulkan through Venus, Direct3D 11 through DXVK and Direct3D 12 through VKD3D-Proton, plus a 32-bit program. Its first run unpacks the Debian root and makes the prefix (a few minutes).

## The x86_64 app

**The x86_64 build** (`MetalSharp-Wine-x86_64.app`) has its own scripts, all named `*-x86_64.sh`: `build-wine-x86_64.sh`, `build-deps-x86_64.sh`, `build-mullion-x86_64.sh`, `build-winemetalgl-x86_64.sh` and `package-x86_64.sh`. The steps are in [`docs/X86_64.md`](X86_64.md).

## Testing the D3DMetal pipeline cache

The cache ([options](OPTIONS.md#pipeline-cache)) needs a full Wine build with its library. To check it with a local Game Porting Toolkit 4.0 beta 4 installation:

```bash
bash scripts/test-d3dmetal-cache.sh /absolute/path/to/D3DMetal.framework/Versions/A/D3DMetal
```

Pass `x86_64` as the second argument to test the x86_64 slice. There is no check for a toolkit or CrossOver version: only the Metal API of the Mac it runs on matters. The cache separates executable names, GPUs, macOS versions and D3DMetal builds. Classic mode (`1`) leaves Metal 4 archives alone and does not count them in its size limit. Its GPLv3 license, source and build files ship in `share/licenses/d3dmetal-cache`.
