# Hybrid build plan: one MetalSharp Wine, with the Linux engine behind `-linuxhost`

**Goal.** One MetalSharp-Wine release that does both:

- **Default** (as today): the arm64 Wine with ARM64EC and FEX. Every game that does not need it keeps running exactly as now.
- **`wine -linuxhost …`**: the Linux engine. An x86-64 Linux Wine runs in native macOS processes (voile-lkd: LKD for the
  system calls, FEX for the code). It is for games whose Easy Anti-Cheat supports Linux, and it is proven with Rocket League
  (EAC enabled in game).

Shipping it as one build means one tree, one source branch for Wine, one package, one signature, and one switch.

## Status (2026-11-29)

| Phase | State |
|---|---|
| 1 Clean slate | Done. `source/wine` PR #159 (Linux module host and Proton's EAC removed); this branch removes `src/linuxhost`. Smoke routes unchanged. BattlEye kept |
| 2 One Wine tree | Done on `source/wine` branch `hybrid/unify` (on #159): the 48 `source/wine-linux` commits with their authors (the module-host one dropped), plus one commit that keeps the host-page changes to Linux hosts. The arm64 build's smoke routes are unchanged; the Linux build runs Rocket League with EAC on |
| 3 Build steps | Done: `build-wine-linuxhost.sh` (from `src/wine`), `build-venus.sh`, `build-winemetalgl-linuxhost.sh`, `build-dxvk-vkd3d-linuxhost.sh`, all `build-all.sh` steps (`SKIP=linuxhost`) |
| 4 One package | Done: `lib/linuxhost` from `stage-linuxhost.sh`, about 1 GB (the root as a 337 MB archive, unpacked on first use: risk 3's option b). The Linux Wine is a tree of its own: its x86-64 PE files can't sit in `lib/wine/x86_64-windows`, where ARM64EC Wine looks for x86-64 builtins, and its i386 files are not shared |
| 5 The switch | Done: `-linuxhost`, `wine-linuxhost`, `WINE_LINUXHOST=1` in `tools/wine/wine.c` (the `bin/wine` launcher); the front end `bin/linuxhost` |
| 6 Signing | Tested: the engine signed with the Developer ID and the hardened runtime runs Rocket League with EAC on and all graphics routes, with `fexdarwin-run` given only `allow-jit` and `allow-unsigned-executable-memory`. The render server opens MoltenVK by path (`source/neptune` 318b82b). Notarization not run yet |
| 7 The app | `linux_engine` lane uses `wine-linuxhost` (MetalSharp#858), the separate runtime as fallback |
| 8 CI, tests, docs | `smoke-linuxhost.sh` and `tests/linuxhost`: all 7 routes pass on a signed app with `lib/linuxhost`, and Rocket League starts with EAC on through its `wine-linuxhost`. Docs. CI for the engine steps not done |

Before merging: WineMetalGL#108 and mullion#10 merge and their pins move (the bridge needs the core's `wmgl_surface_present_bytes`), #159 and then `hybrid/unify` merge into `source/wine` with the pin PR, then a full `build-all.sh` and a `-linuxhost` game from the packaged, signed app.

**What exists** (PR #158 and its satellites; everything pushed):

| Piece | Where now |
|---|---|
| Engine: LKD, fexdarwin (thunks, host re-exec), wsd, obelisk-input | `source/lkd`, FEX in `source/fex-darwin` |
| Linux Wine: `source/wine` + 36 Obelisk commits + our fixes | `source/wine-linux` (separate branch) |
| Direct3D: Neptune guest DLLs + render server; Vulkan: Venus | `source/neptune` |
| D3D11/12 backend: Mullion native | aaf2tbz/mullion#10 |
| OpenGL: WineMetalGL bridge (thunks to the arm64 core) | metalsharp/WineMetalGL#108 |
| Launcher: `launch.sh`, `metalsharp-linux-engine` | PR #158 `scripts/linux-engine/` |
| App lane | metalsharp/MetalSharp#858 |

The runtime that works today is `~/.metalsharp/linux-engine/runtime`. It is about 3.1 GB, partly assembled by hand.

---

## Phase 1: Clean slate (this branch, `hybrid/linuxhost`, from `main` 5b57fe3)

Strip the earlier EAC work, which the engine replaces:

- `src/linuxhost` (`source/linuxhost`), `scripts/build-linuxhost.sh`, the `linuxhost` step of `build-all.sh`,
  `lib/linuxhost` in the package, and their docs (BUILDING, PROVENANCE, CHANGES).
- In `source/wine`: the Linux module host (`load_linux_host`, `LINUXHOST_RUNTIME_DIR`, `ntdll/unix/loader.c`,
  `loadorder.c`, `ntdll/loader.c`, `signal_arm64ec.c`), the EAC parts of Proton's port (`PROTON_EAC_RUNTIME` and the EAC
  runtime paths in `kernelbase/process.c`, `lsteamclient`, `steam.exe`, `winemac.drv`, `ws2_32/protocol.c`). Each is a
  `source/wine` PR, then a pin PR (the source-branch rule).
- **Exit check:** the arm64 build and `smoke-routes.sh` pass unchanged, and a game that never used EAC still runs.

**Open question:** BattlEye's Proton port (`belauncher.exe`, the BattlEye redirect). It isn't EAC. Keep it, or strip it too?

## Phase 2: One Wine source tree

Fold `source/wine-linux` into `source/wine`, so one tree builds both:

- The arm64 macOS build: `build-wine.sh`, unchanged.
- The x86-64 Linux build: `build-wine-linux.sh`, renamed `build-wine-linuxhost.sh`, now from `src/wine`.

How:

- **Linux-only modules** (`wineobelisk.drv`, `wineobeliskaudio.drv`, `nptunix`) are gated in configure on a Linux host, so
  the macOS build doesn't build them.
- **Common-code commits** (the Obelisk ntdll/server/kernelbase changes and ours: exe mapping, USD block, SUD range,
  preferred base, main-exe relocation, headless wsd surface) get reviewed one by one. Each is guarded by host
  (`__linux__`, or a run-time host check like `host_is_darwin()`) or shown harmless on macOS. That review is the riskiest
  work in the plan, and phase 1's exit check runs again after it.
- **Authors** are kept on every Obelisk commit (the contributor-credit rule).
- Then `src/wine-linux` and `source/wine-linux` are retired.

## Phase 3: Build steps in `build-all.sh`

New steps (each skippable with `SKIP=`, so the default build is never blocked by the engine):

| Step | Script | Makes |
|---|---|---|
| `lkd` | `build-lkd.sh` (exists) | `fexdarwin-run`, `wsd`, `wsdctl`, `obelisk-input` |
| `linux-root` | new, from `linux-sources.txt` | the pinned Debian trixie root, the sysroot (+ libdrm-dev, libvulkan) |
| `wine-linuxhost` | `build-wine-linuxhost.sh` | x86-64 Linux Wine: `x86_64-unix` (ELF), `x86_64-windows`, `i386-windows` |
| `neptune` | `build-neptune.sh` + Venus | Neptune's DLLs; render server with `-Dvenus=true`; Mesa Venus for the guest (today's `build/venus-cross` setup, made a script) |
| `mullion-native` | `build-mullion-native.sh` (exists) | `libmullion-native.dylib` (after mullion#10 merges and its pin moves) |
| `winemetalgl-linuxhost` | WineMetalGL's `build-linux-engine-module.sh` | guest `winemetalgl.so` + `libwinemetalgl_bridge.dylib` (after WineMetalGL#108 merges) |
| `dxvk-x86_64`, `vkd3d-x86_64` | `stage-dxvk.sh`, `stage-vkd3d-proton.sh` | MetalVulkan's x86-64 DXVK and VKD3D-Proton (the engine can't load ARM64X) |

Each of the hand steps from today becomes a script line: the render server's rpaths, `virtio_icd.json`, and the Venus
compiler wrapper for zig's `--version-script`.

## Phase 4: One package

Inside `MetalSharp-Wine.app/Contents`, reusing what the app already ships:

```
bin/wine                      arm64 loader; -linuxhost hands over (phase 5)
lib/wine/aarch64-unix, aarch64-windows     unchanged
lib/wine/i386-windows         shared by both if the two builds' i386 PE files match (check), else lib/linuxhost/i386-windows
lib/wine/x86_64-unix          new: the Linux Wine's ELF side (ntdll.so, wine, wine-preloader, wineserver, winemetalgl.so)
lib/wine/x86_64-windows       new: x86-64 PE (no collision: the arm64 build ships ARM64X under aarch64-windows)
share/wine                    shared: fonts, Mono, Gecko, wine.inf
lib/libMoltenVK.dylib         shared: the render server's Venus loads the app's MetalVulkan MoltenVK
lib/linuxhost/
  engine/                     fexdarwin-run, wsd, wsdctl, obelisk-input
  graphics/                   virgl_test_server, virgl_render_server, libvirglrenderer, libepoxy, libmullion-native
  opengl/                     libwinemetalgl_bridge.dylib (loads the app's arm64 WineMetalGL core)
  vulkan/                     libvulkan_virtio.so + ICD json
  windows/                    Neptune's d3d11/dxgi/d3d12; x86-64 DXVK and VKD3D-Proton
  root.tar.zst or root/       the Debian root (1.3 GB): see "Risks"
  bin/                        launch.sh, the -linuxhost front end
```

- **Guest view:** a bind map instead of copies. `/opt/wine/lib/wine` comes from `Contents/lib/wine` (read-only; the guest
  Wine never looks at `aarch64-*`) and `/opt/wine/share/wine` from `Contents/share/wine`.
- **Size:** debug sections stripped from the Linux build's PE files (they carry DWARF today), and the root trimmed to what
  Wine and the engine use. Target: well under 2 GB added.

## Phase 5: The `-linuxhost` switch

- **In the arm64 loader** (`loader/main.c` of the macOS build): `wine -linuxhost <program> [args]`, or `wine-linuxhost`
  as `argv[0]` (a hard link in `bin/`, for callers that only take a Wine path, like legendary's `--wine`), or
  `WINE_LINUXHOST=1`. All three exec `lib/linuxhost/bin/linuxhost` with the rest of the arguments and the environment.
  The switch is decided before any other Wine start-up, so the default path stays exactly as it is.
- **The front end** (today's `metalsharp-linux-engine`, generalized):
  - Any `WINEPREFIX` name, not only `…/prefix`: binds the prefix and a home of its own separately.
  - `wineboot`, `wineserver -k` and `-w`, `winecfg`, `reg` work through it.
  - It passes `WINEDEBUG`, `WINEDLLOVERRIDES` (merged with the engine's own), `LC_ALL`, `DXVK_*`, `VKD3D_*` and the
    diagnostics variables, and returns the program's exit status.
- **Prefixes:** a prefix belongs to one side, because wineboot rewrites `system32` for its own Wine. The front end marks a
  prefix it creates (`.linuxhost`). It refuses a prefix the arm64 side made, with a clear message, rather than corrupting
  it. The app keeps a separate prefix per game for `-linuxhost`, as the lane does now.
- **Renderer per game:** Neptune (D3D11/12 on Mullion), DXVK or VKD3D-Proton on Venus, chosen like the arm64 side's
  `GRAPHICS_BACKEND` (`-linuxhost` default: Neptune).

## Phase 6: Signing and notarization (Developer ID)

- Every Mach-O under `lib/linuxhost` is signed with the release identity and the hardened runtime.
- `fexdarwin-run` needs JIT (`allow-jit`, possibly `allow-unsigned-executable-memory` for the guest window). The thunk
  plugins and MoltenVK load because they carry the same team ID, so `disable-library-validation` should not be needed.
- **Must be verified under the hardened runtime** (today's runtime is ad-hoc signed):
  - LKD's cross-process memory and ptrace emulation (no `task_for_pid` may be needed);
  - the host re-exec;
  - `OBJC_DISABLE_INITIALIZE_FORK_SAFETY`;
  - the render server finding MoltenVK. `DYLD_FALLBACK_LIBRARY_PATH` is ignored under the hardened runtime, so the path
    goes into virglrenderer's loader explicitly.
- Notarization uploads the whole bundle: the root's ELF files are data to it, but its size and file count matter (see
  "Risks").

## Phase 7: The app

- The `linux_engine` lane (MetalSharp#858) becomes `--wine <MetalSharp Wine>/bin/wine-linuxhost`.
- The separately installed runtime (`~/.metalsharp/linux-engine`) goes away; the existing lane prefixes stay (they are
  already Linux-side prefixes).
- The Game Settings dialog gets the engine switch, and later Steam games.

## Phase 8: CI, tests, release

- **CI:** the engine steps on the macOS runner (zig, the pinned Debian root, meson), cached by their stamps.
- **`smoke-routes.sh`** gets `-linuxhost` routes, the test programs from today: D3D11 and D3D12 through Neptune, GL 4.6
  through WineMetalGL, Vulkan with a window through Venus, D3D11 through DXVK, D3D12 through VKD3D-Proton, and a 32-bit
  program.
- **Manual before release:** Rocket League (Epic) with EAC enabled in game, through the app lane; and the arm64 side's
  usual games.
- **Docs:** BUILDING (new steps), USAGE (`-linuxhost`), PROVENANCE (voile-lkd, Neptune, Mesa, virglrenderer, Obelisk's
  launcher: GPL-3.0, MIT, NOTICE files), CHANGES, and a release note.

---

## Order and gates

1 → 2 → 3 → 4 → 5 → 6 → 7 → 8, in one PR per phase, or a few phases together where they only make sense as one.
The merge gate stays: nothing merges until a `-linuxhost` game runs from the packaged, signed app on this Mac. PR #158
and its satellites become the source of the phases. PR #158 is closed (not merged) once phase 4 replaces its layout.

## Risks and open questions

1. **Wine unification (phase 2):** Obelisk's common-code changes could change the arm64 side. Mitigation: per-commit host
   guards and the smoke routes before and after.
2. **Hardened runtime (phase 6):** the engine has never run signed for distribution. This is the biggest unknown. Test it
   early, right after phase 3, with a signed dev build.
3. **The Debian root in the bundle:** 1.3 GB and tens of thousands of files to sign and notarize. Options:
   - (a) inside the app, trimmed;
   - (b) one compressed archive in the app, unpacked into `~/.metalsharp` on first `-linuxhost` start (checked by SHA-256);
   - (c) downloaded on first use.

   (b) keeps "one build" and avoids sealing thousands of files.
4. **Naming:** the flag is `-linuxhost`, which the stripped Linux module host also used; phase 1 removes the old meaning
   first, so nothing is ambiguous.
5. **i386 sharing:** if the two builds' i386 PE files differ, the Linux side ships its own (+0.5 GB).
6. **The x86_64 (Rosetta) MetalSharp-Wine build:** the engine doesn't need Rosetta, so `-linuxhost` ships in the arm64
   build only. Is that right?
7. **Not in scope:** Steam games on the engine (Steam's web UI still crash-loops in Chromium's software rasterizer) and
   audio (`wineobeliskaudio.drv` is not loaded in game yet): separate work, after the hybrid build lands.
