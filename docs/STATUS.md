<img src="images/status.svg" alt="" width="100%">

# Design

How MetalSharp Wine runs Windows programs on Apple silicon: the problems macOS poses, how each is solved, and what is still open. It is for people who work on it. [Features](FEATURES.md) lists what the apps have.

- [The two apps](#the-two-apps)
- [Native ARM64 Wine on macOS](#native-arm64-wine-on-macos)
- [32-bit programs and the signed app](#32-bit-programs-and-the-signed-app)
- [The FEX fork](#the-fex-fork)
- [How a program gets its graphics lane](#how-a-program-gets-its-graphics-lane)
- [Build choices](#build-choices)
- [Payloads for the MetalSharp app](#payloads-for-the-metalsharp-app)
- [Known gaps](#known-gaps)

## The two apps

| | arm64 | x86_64 |
|---|---|---|
| Wine | Native ARM64, with ARM64EC, ARM64 and i386 Windows DLLs | x86_64, on WineForge's port, under Rosetta 2 |
| x86_64 code | FEX, or Apple's CrossArchitecture | Rosetta 2 |
| 32-bit code | FEX, through WoW64 | Rosetta 2, through WoW64 |
| Linux engine | Yes | No |
| More | This page | [The x86_64 build](X86_64.md) |

Both share prefixes, `.metalsharp/launch.env`, the graphics lanes and the game fixes. The rest of this page is about the arm64 app.

**It uses no Rosetta and no hardware TSO.** FEX is built without its Unix library, so it never turns hardware TSO on. x86's memory ordering is kept with LRCPC and LSE instructions, and the ordering test reports no violations.

## Native ARM64 Wine on macOS

The patches are in `patches/wine`, on the branch `source/wine`.

**x18 and the TEB.** Windows on ARM64 keeps the thread pointer in x18, which macOS clears at every system call. The kernel keeps x18 only when the main program's SDK version is 12.0 or older, so the loader is linked with `-platform_version macos 15.0 12.0`.

**The first 4 GB.** Without an entitlement, nothing below 4 GB can be mapped, and Windows' shared user data (`0x7ffe0000`) is there.
- It moves to `0x17ffe0000`. Wine publishes the new address as `__wine_user_shared_data`.
- ARM64 loads from the old address are emulated in the fault handler.
- FEX changes constant addresses when it translates the code: 0.3 ns for a read, not 1.7 µs.

**16 KB pages, and memory that is both writable and executable.**
- Wine's ARM64 modules are linked with 64 KB sections. winegcc had dropped that alignment for ARM64EC; with it, `wineboot` went from 305 s to 29.
- x86 images are never executable on the host, as only FEX runs their code.
- Pages that need both rights switch between them when they fault. Stores from code into its own page are emulated, with LSE atomics and exclusive stores.
- `NtFlushInstructionCache` makes a page executable again, so a JIT costs one fault for each block it compiles.

**CPU features.** macOS does not let a program read the ARM64 ID registers. Wine builds them from the `hw.optional.arm.FEAT_*` sysctls, and FEX picks its fast paths by them.

**Startup.** Wine no longer looks up the Mac's own `.local` name over multicast DNS when a program starts, which took 5 seconds. [Changes](CHANGES.md) has the startup work of each release.

## 32-bit programs and the signed app

32-bit code needs the first 4 GB of the address space. On macOS 26.4 and later, Apple's `com.apple.developer.cross-architecture-support` entitlement gives it, with 4 KB pages. In a process that has it:

- 32-bit programs run.
- Shared user data is at its real address.
- Pages are 4 KB, so none of the 16 KB workarounds are in use. `WINE_4K_PAGES=0` or `1` overrides that.

macOS grants the entitlement only to a program whose own bundle has a matching provisioning profile. Every Windows process runs in Wine's inner loader, so `scripts/sign-app.sh` gives that one a bundle of its own, `lib/wine/aarch64-unix/wine.app`.

The loaders are signed with the hardened runtime and these entitlements: `cross-architecture-support`, `allow-jit`, `allow-unsigned-executable-memory`, `disable-library-validation`, and `disable-executable-page-protection`, as Wine maps Windows DLLs from disk as executable code.

**In an unsigned build,** x86_64 and ARM64 programs work and 32-bit ones do not. Pages are 16 KB, so tests of 4 KB memory fail, as they do on Linux with 16 KB pages. ARM64 programs with 4 KB sections run slower.

## The FEX fork

FEX-2610 with MetalSharp's changes, in `patches/fex` and on the branch `source/fex`. They are not sent upstream. The first ones made it work here:

| Change | Why |
|---|---|
| Shared user data's address is changed at translation | See above |
| `FlushCodeWrites()` after the JIT writes code | Wine can make the page executable without a fault: cold JIT takes 20 % less time |
| `pop` to memory moves RSP after the store | A fault in the store starts the instruction again cleanly |
| DF and AF are kept in ARM64EC exception contexts | Handlers see the right flags |
| Ending a thread of another process is ignored | It read that process's TEB and crashed |
| All eight x87 exception flags survive a state load | `fetestexcept` read 0 in 32-bit programs |

The later ones are in [Changes](CHANGES.md).

## How a program gets its graphics lane

Wine's `ntdll` picks the lane from `GRAPHICS_BACKEND` when a program starts, and loads the lane's DLLs from the app. Nothing is copied into game folders.

- **Mullion** is the default when `GRAPHICS_BACKEND` is not set. It is ARM64X, so one build serves ARM64 and x86_64 programs, with an i386 build beside it. Its `d3d9.dll` is used too, unless `MULLION_D3D9=0`.
- **D3DMetal** is Apple's arm64 build. WFDXCompat's Direct3D 11 frontend is in front of it for x86_64 programs, and shares textures through NT handles. 32-bit programs get Mullion.
- **VKD3D-Proton** converts most shaders with Apple's Metal Shader Converter, as the [bridge contract](MSC-BRIDGE-CONTRACT.md) says.
- **The Rockstar Games Launcher** and `SocialClubHelper.exe` run on Mullion with WFDXCompat's launcher companion, which `ntdll` loads into those two programs only.
- **OpenGL and OpenCL:** WineMetalGL's `opengl32.dll` and MetalCL's `opencl.dll` are Wine's builtins of those names. Wine's own are kept in `lib/wine-opengl` and `lib/wine-opencl`.

## Build choices

- **No LTO.** lld can't resolve ARM64EC symbols from archives under ThinLTO, and LTO drops `BTCpuSimulateImpl` from FEX's WoW64 build. FEX's own CI builds without it too.
- **Generic ARMv8 tuning.** `-mcpu=apple-m1` hits an LLVM bug in ARM64EC unwind data. The JIT still picks its instructions by the Mac's CPU.
- **llvm-mingw's tools come first.** `scripts/env.sh` puts `toolchain/mingw-shims` ahead of Homebrew. GNU `dlltool` writes import libraries for which lld ignores `-delayload`, and 32-bit programs crashed on the load order that made.
- **macOS 15 is the floor.** `scripts/audit-macho.sh` checks every Mach-O file: arm64 only, macOS 15.0 or lower, no newer system symbols, and no library paths outside the app.

## Payloads for the MetalSharp app

`share/metalsharp` has what the [MetalSharp](https://github.com/metalsharp/MetalSharp) app puts in a game's folder or prefix. Wine itself does not use it.

- **From MetalSharp's bundles** (`stage-metalsharp-assets.sh`): the Steam emulator, Steam's installer, FNA, XNA, Mono, SDL 3, the shims, the launchers and the compatibility rules.
- **Built or fetched here** (`stage-metalsharp-redist.sh`): the host runtime, Microsoft's Visual C++ installers and the core fonts.

Some shims are x86_64 only, for the app's Rosetta routes. The core fonts' installers do not run under Wine; `bin/cabextract` unpacks them:

```bash
cabextract -L -d "$WINEPREFIX/drive_c/windows/Fonts" arial32.exe
```

[Licenses](LICENSES.md#what-the-metalsharp-app-uses) lists every part.

## Known gaps

- **32-bit programs without the entitlement.** They would need an address window in FEX and in every WoW64 call, about 1,000 places. That is not planned.
- **16 KB pages.** One write fault for each compiled block is left, and ARM64 programs with 4 KB sections use the slower store emulation. The signed app has neither.
- **WFDXCompat's Direct3D 12 frontend,** for GTA V Enhanced on D3DMetal, is not ported to arm64.
- **kernel32's `loader` test 7** fails on every ARM64 system, as the test itself is wrong. [Conformance testing](TESTING.md#not-port-bugs) has the details, and the other failures by cause.
