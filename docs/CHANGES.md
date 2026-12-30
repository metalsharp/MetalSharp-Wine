<img src="images/changes.svg" alt="" width="100%">

# Changes

The [release notes](https://github.com/metalsharp/MetalSharp-Wine/releases) have the full list for each release.

[18.0.1](#1801) · [18.0](#180) · [17.0](#170) · [16.0](#160) · [15.5](#155) · [15.0](#150) · [14.0](#140) · [13.0](#130) · [12.0](#120) · [11.12](#1112) · [11.0](#110) · [10.5](#105) · [10.0](#100) · [9.0](#90) · [8.0](#80) · [7.0](#70) · [6.5](#65) · [6.0](#60)

## 18.0.1

18.0 with these changes, and nothing else:

- **MetalCL is back in the arm64 app.** 18.0's was packaged without it, so 64-bit programs had Apple's OpenCL 1.2 and 32-bit ones none.
- **Direct3D 9 on Mullion in the x86_64 app** (patch 0235), 64-bit and 32-bit, as in the arm64 app. `MULLION_D3D9=0` keeps Wine's, and a game's own `d3d9.dll` still loads first.
- **Scrolling is macOS's again** (0435, 0234): its direction, acceleration and momentum, and on arm64 a trackpad's speed from before 18.0. `WINDOWS_SCROLL=1` scrolls as Windows does.
- **Split/Second's SecuROM check, in the arm64 app** ([MetalSharp#927](https://github.com/metalsharp/MetalSharp/issues/927)). FEX now has what it asks of the processor in 32-bit programs: opcode `0x82`, `SLDT`, breakpoints in the debug registers and, with `FEX_JITFEATURES=enablex87fip` (set for this game), the address of the last x87 instruction. All but the 32-bit debug registers are FEX's own changes, by Ryan Houdek and Justin Becker. Not tried in the game itself. Rosetta does not keep that address, so the x86_64 app still can't run it.
- **The license texts** that were missing from the apps are in `share/licenses` ([Licenses](LICENSES.md)).

## 18.0

Both builds:

- **C++ time zones** (patches 0415 for arm64, 0216 for x86_64): `__std_tzdb_get_sys_info` on ICU, for programs that use `std::chrono`'s time zones.
- **A fault in a system call leaves other threads' signals alone** (0416, 0218; #364). It returned with `longjmp()`, which on macOS restores the signal mask of the whole process, so a thread could take a signal while it held a lock.
- **Sound follows the default output device** (0418, 0217, by Adam Franke; #386): shared streams move to the new one. Not yet tried with a real change of device.
- **Sound capture** reads in bounds after its buffer overflowed (0409, 0222, #380), and a server timeout far in the future no longer overflows (0414, 0221, by Piotr Caban, #390).
- **Less work in the background** (#402, #403): the controller service looks for a new controller ten times a second rather than every millisecond (0423, 0223). Idle, it uses 0.5 ms of CPU per second rather than 13 on arm64, and 1 ms or less rather than 27 on x86_64.
- **Opening a file** takes a third less time (0425, 0224).
- **Faster startup** (#407, #408): the first program with nothing running yet takes 180 ms rather than 240 on arm64, and 343 rather than 398 on x86_64. Wine loads what it needs while its services start (0430 to 0432, 0229 to 0231), and macOS's list of fonts is kept for the session, so a program loads user32 in 19 ms rather than 29 on arm64 (0429, 0228).
- **Programs that open a window** no longer wait for a signature check of the whole app (metalsharp/MetalVulkan#88). MoltenVK opened a video encoder to see whether there was one, and VideoToolbox checks the app before the first. With the app on an external SSD, a small Direct3D 11 program took 10 s from start to end on arm64 and 14.5 on x86_64, and now takes 0.4 and 0.6 s. With nothing running yet it took 21 s and more than 30, and now takes 1 to 1.6 s.
- **Watching a folder** costs less (0428, 0227): the server uses 1.7 % of a core rather than 5 for a quiet one of 1000 files. A write to a file in a folder that has been quiet for a second may be reported up to half a second later than before; files that are added, removed or renamed are reported at once.
- **DualShock 4 and DualSense pads** keep their own identity for programs that read them directly and work as an XInput pad as well (0422 and 0433, #397, #410; 0232 for x86_64, #416, where XInput games didn't see them at all). By José Luis Huertas, tried with a DualShock 4 over Bluetooth on the arm64 build.
- **Controllers in a prefix whose first setup was cut short** (0427, 0226): none ever worked there. The next update of the prefix now repairs it.

The arm64 build:

- **Waits with msync** no longer block signals with system calls (0424). Setting an event and waiting for it takes 44 ns rather than 738 in 64-bit programs, and 114 rather than 858 in 32-bit ones.
- **Memory that a program only reserves** no longer costs page table memory (0426; 0225 for x86_64). A 64-bit program with 100 waiting threads takes 54 MB rather than 74.
- **System calls return to emulated code without a signal** (0407, 0408 and 0419, #371), which is slow on macOS.
- **ARM64EC code uses acquire and release accesses** in `winnt.h` (0417, #377).
- **Heap**: remote frees are batched and unused pages inside a heap are given back (0404 to 0406, #359 to #361), and 32-bit programs no longer lose bits of the 64-bit bitmaps (0412, #388).
- **Windows and pads**: OpenGL surfaces stay attached between frames (0410, #383), native full screen windows keep a normal level (0411, #384), and xusb gamepads stay where hidraw is preferred (0413, #389). Trackpads scroll by the exact distance (0420, #385), about a third slower than before.
- **Apple's CrossArchitecture**, an option for each game, no longer leaks memory in programs that run many instructions x86_64 doesn't have (0421, #391). Only for the build in Game Porting Toolkit 4.0 beta 4.
- **FEX**:
  - 64-bit integers that 32-bit programs copy through x87 keep all their bits (0159). With reduced precision, the default there, they kept 53.
  - A translation is reused when the same code comes back (0156, 0157, #374), and a page that a program keeps rewriting is checked inline rather than by faults (0158 and 0160, #382).
  - x64 export thunks start with a REX.W jump, as on Windows (0155, #373), and redundant barriers within a block are left out (0154, #362).
  - A swap across 16 bytes is translated rather than handled in an exception (0161, #396).
  - Memory that a program keeps rewriting is no longer write protected: its code is checked when it is entered, and translations are kept by content (0164, 0165, #398, by rescosta). Rewriting a function and calling it takes 1.7 µs rather than 34. In Age of Empires IV, rescosta measured 37 s to the main menu rather than 82, and 23 s rather than 35 to load a mission.
  - A thread that waits in a loop for another one to patch that loop gets out of it in rewritten code, and a jump to itself that is patched ends in any code (0167, #414).
  - A swap across 16 bytes is a full barrier again (0166, #399, by rescosta).
  - A new thread sets its lookup tables up with fewer calls (0162, #404).
  - The disk cache of translated code never uses another build's code, notices code that changes while it is looked up, and writes what is left when a program ends (0163, #404). It stays off by default, as 32-bit Steam didn't log on with it.

The x86_64 build:

- **Threads that fault while they are suspended** keep running (0219, #365): a signal whose delivery faults under Rosetta is run again.
- **Execute breakpoints that another thread sets** stop the thread (0220, #367), in 64-bit programs. Rosetta can't step over a 32-bit call without damage to the stack, so 32-bit programs are as before.

The parts:

- **Mullion `bc19ddf2`** (from `aaa41972`): upstream's work until 29 December (aaf2tbz/mullion#42) with ours on top, and Direct3D 9 accepts any SDK version, such as EverQuest's 31 (aaf2tbz/mullion#40, #306).
  - Shader caches are built again once, and Macs with 16 GB or less report all their graphics memory unless `dxgi.maxDeviceMemory` is set.
  - `MULLION_D3D12_PARALLEL_RENDER`, `MULLION_D3D12_UPLOAD_CHECK`, `MULLION_D3D12_SPRITE_SHADERS` and `MULLION_PIPELINE_REPLAY_THREADS` are gone.
  - Not yet tried in a game.
- **MetalVulkan `33a4d018`** (from `06d72111`): 14.1, which works where Wine has opened its own MoltenVK first, reports a missing Vulkan device in DXVK rather than crash and decodes VP9 video, and what came after it (metalsharp/MetalVulkan#87). Measured on an M6, not yet tried in a game:
  - Making 400 graphics pipelines returns to the game in 0.7 to 1.1 s rather than 2.0, and 200 heavy compute pipelines in 1.6 rather than 3.4 to 3.8. Compiling them all takes as long as before.
  - Pipelines survive a reinstall of the same shader converter: 1500 take 0.5 s rather than 5.7.
  - Memory: 2 GB that a game frees without drawing is given back (it was all kept), converted shaders take 162 MB rather than 203 on a relaunch, and texel buffer views leave nothing behind.
  - DXVK: `Map` waits for a copy made in a deferred context, which read old data, and a present after a refused one no longer hangs.
  - DLSS Frame Generation: generated frames behind a menu that darkens the scene are right, and without vertical sync they are spaced evenly, for up to one frame of latency (`METALSHARP_FRAME_METERING=0` turns that off).
- **WineMetalGL 4.10.0** (#400, from 4.9.1): a pipeline cache that stays small, where it could take gigabytes, faster passes and shaders, and a frame rate limit that holds while the window is hidden.
- **The CEF wrappers and hooks** are no longer in the apps (#368). Microsoft Defender quarantined two of them, which broke the app's signature.
- **MetalVR `2867a478`** (from `49aebedc`, metalsharp/MetalVR#23 to metalsharp/MetalVR#27, by maerten): swapchain images are protected while Metal still reads them, the head pose is taken after the drawable, and several lighthouse tracking fixes.

The Linux engine, for games with Easy Anti-Cheat:

- **The anti-cheat launcher is found above the game too.** Unreal games keep `start_protected_game.exe` at the top of their install folder and the game in `Binaries/Win64` (Deceit 2), so the game started without it (#413).
- **No old code after a rewrite.** Two threads that wrote and ran code in the same 16 KB of memory could run the code from before the write, which crashes programs that unpack or generate code. A test with four threads ran old code in up to 9 % of its calls, and now in none (#411, #412).
- **Pausing a thread that rewrites its own code** takes 0.2 ms. It took 5 seconds to more than 30 (#411, #412).

## 17.0

Both builds:

- **Metal Reflex**: low latency frame pacing in the way of NVIDIA Reflex, on Metal. MoltenVK has `VK_NV_low_latency2` (metalsharp/MetalVulkan#82) and Mullion answers NVAPI's Reflex calls for Direct3D 11 and 12 (aaf2tbz/mullion#39); `METALSHARP_REFLEX` forces it for games without the setting. Not yet tried in a game.
- **Gamepads**: Steam Controller, Nintendo (Switch Pro, Joy-Con), Xbox 360 protocol pads and 8BitDo pads through winebus on a Mac (#346, #347). 3D mice pass through, and pen tablets reach Wintab programs. None of it has been tried with the hardware.
- **MetalVR**: a VR game's sound goes to the headset, a game in the headset never takes the Mac's focus, Skyrim VR's frozen view is fixed (`WTSSessionInfoEx`), and windows can be screens in the headset's home (#344, #345, metalsharp/MetalVR#22).
- **Memory speed**: a heap keeps one empty subheap and its last freed large block, and `mprotect_range()` skips runs of equal pages; `GetCursorPos` reuses the pointer's place for a few milliseconds (#348, #349). Measured on FEX: allocating, touching and freeing 1 MB 96 µs to 9.7 µs, `GetCursorPos` at rest 9.7 µs to 2.6 µs.
- **OpenCL on macOS 15**: 64-bit programs get Wine's own OpenCL there, where MetalCL has not been run; `OPENCL_BACKEND=metalcl` asks for MetalCL (#350, #351).
- **Mullion**: a Direct3D 11 timestamp query inside a render pass no longer splits the pass (aaf2tbz/mullion#39).
- **OpenCL 3.1 on Metal with [MetalCL](https://github.com/metalsharp/MetalCL) 1.4.0**, for 64-bit and 32-bit programs. Wine's own OpenCL passes Apple's OpenCL 1.2 through; MetalCL has all of OpenCL 3.1 that is required, with images, half precision, sub-groups and SPIR-V, as well as double precision, the optional features of OpenCL C 2.0, command buffers, 64-bit atomics, cooperative matrices and sharing with Direct3D 10 and 11 and OpenGL, and is as fast or faster. It is the default OpenCL of every prefix, new or old, with no setup: its opencl.dll is the builtin one, as WineMetalGL's opengl32.dll is, and it is registered as an OpenCL driver for programs that bring the Khronos loader. Games Steam starts get it too; Proton's rule had turned OpenCL off for them. `OPENCL_BACKEND=wine` gives a 64-bit program Wine's own. The build scripts put MetalCL in both apps and stop without it, and `smoke-routes.sh` checks that programs get it.
- **Releases of the parts** (2026-12-19): MetalVulkan 14.0 is the pinned `06d72111`, MetalVR 0.4.0 the pinned `49aebedc`, and MetalCL 1.4.0 (an iOS core to build from source; nothing changes for Wine) is what both builds carry.
- **WineMetalGL 4.9.1, `33c86afd`** (from `35491bba`, #354): with VSync off the newest finished frame is shown, up to one refresh sooner (metalsharp/WineMetalGL#177); the shader cache survives copying, re-signing and reinstalling the same build (metalsharp/WineMetalGL#174); shaders that use the names of Metal's type traits compile (metalsharp/WineMetalGL#178); `GLFW_COCOA_RETINA_FRAMEBUFFER` is respected (metalsharp/WineMetalGL#179).
- **WineMetalGL 4.9.0, `35491bba`** (from `5aa7c4ec`, #314, #327 and #339): Minecraft's Distant Horizons renders (metalsharp/WineMetalGL#171). New extensions, among them sparse textures, `GL_EXT_direct_state_access` and fragment shader barycentrics (metalsharp/WineMetalGL#170). A window that grows shows the edge of its last frame in the new part, which could flash magenta (metalsharp/WineMetalGL#168), and OpenGL drawn under a transparent child window shows (metalsharp/WineMetalGL#169), both by eric-3ds. MetalCL can use OpenGL buffers and textures without copies (metalsharp/WineMetalGL#166). A crash while the pipeline cache saved its files is fixed (metalsharp/WineMetalGL#163, metalsharp/WineMetalGL#164), and an abort in another program's signal handler is no longer reported as a WineMetalGL crash (metalsharp/WineMetalGL#165, by pparanoiidd).
- **The Metal HUD names WineMetalGL** and its version (metalsharp/WineMetalGL#167), as it does Mullion, DXVK and VKD3D-Proton.
- **A third mode for the D3DMetal cache, `METALSHARP_PIPELINE_CACHE=hack`** (#304, by tlzxsun), on macOS 27.2 and later. It gives Metal's own shader cache 8 GB for each store instead of 1, so a large game loses fewer of its compiled shaders between launches, and writes no pipeline archives. Off by default (docs/OPTIONS.md).
- **MetalVulkan `03260925`** (from `12a93c53`, metalsharp/MetalVulkan#80 and metalsharp/MetalVulkan#81), for path traced games and DOOM Eternal:
  - [RTX Remix](https://github.com/NVIDIAGameWorks/rtx-remix)'s shaders build: 64-bit atomics in ray tracing stages, and ray payloads with arrays of packed vectors (216 of its 217 ray tracing shaders, from 164).
  - Portal with RTX's textures load: RTX IO unpacks them on the GPU, and its decompressor waited for ever on a lost event, did not compile, and ran every lane's code.
  - DLSS Super Resolution and Ray Reconstruction for Vulkan programs, on MetalFX, with `METALSHARP_VULKAN_DLSS=1`. RTX Remix games use Ray Reconstruction for their upscaling and denoising, and `METALSHARP_DLSS_SCALE=ultra_performance` renders them at a third of the width: about half the frame time in a test room seen through glass.
  - Quake II RTX starts: it asks for pipeline statistics queries, which Apple GPUs don't have, and never uses them.
  - DOOM Eternal with ray tracing on no longer hangs: meshes with empty parts at null addresses are built.
  - Triangles with a corner at infinity are dropped, as on other GPUs. Apple's stretched them to the edge of the screen, and DOOM Eternal's liquids drew bands of purple over the picture.
  - DLSS works in Vulkan 1.1 programs, presents wait for what a shader writes to the screen's image (the Metal HUD flickered), and the HUD names the driver.
- **Windows' I/O rings** (patches 0381 for arm64, 0192 for x86_64, #329 and #330). NVIDIA's RTX IO reads Portal with RTX's texture packages through them. They run in user mode, as Windows' own do where the kernel has none. Tests in `kernelbase/tests/file.c`.
- **DLSS for Vulkan programs** (patches 0382 for arm64, 0193 for x86_64, #331 and #332). With `METALSHARP_VULKAN_DLSS=1`, Wine has MetalVulkan's NGX core register itself as a program makes its Vulkan instance, so NVIDIA's NGX library finds it. On the arm64 build, native arm64 programs (Remix's renderer is one) now get the VKD3D lane's `nvngx.dll` too. Tried with Remix on the arm64 build; the x86_64 build's was only compiled.
- **DOOM Eternal runs, with DLSS and ray tracing** (patches 0384 to 0386 for arm64, 0194 to 0197 for x86_64, #338 and #341):
  - Its launcher was a gray window. It is an Electron program, and those now composite in software, as Battle.net's browser does. WebGL keeps the GPU.
  - Vulkan names the RTX 4080 that Direct3D and Windows' device list already show a game that comes with DLSS. The launcher starts the game only on a GPU maker it knows, and the game offers DLSS only on NVIDIA's.
  - The game is shown the extension by which it knows that a GPU has ray tracing.
  - On the x86_64 build, `METALSHARP_VULKAN_DLSS=1` now has MetalVulkan's NGX core with every Direct3D backend. Only `GRAPHICS_BACKEND=vkd3d` did. The game itself was played on the arm64 build only.
- **`NativeFullscreenCaptioned` works with `Decorated=N` set too** (patches 0378 for arm64, 0190 for x86_64, #318 and #319). It was ignored then, as macOS has to draw the title bar of a window it takes to full screen. It now does when the option is on (#306).

arm64 build:

- **Direct3D 9 on Mullion** (patch 0383, #335 and #336): programs on the Mullion route get Mullion's own `d3d9.dll`, 64-bit and 32-bit. `MULLION_D3D9=0` keeps Wine's. Tried with Portal, Portal 2 and Portal with RTX. Mullion is `6765ab90`, with upstream's open pull requests.
- **32-bit programs no longer get a wrong integer from a float** (FEX patch 0153, #317). With reduced x87 precision, their default, storing a float as a 64-bit integer looked at the unused half of the register as well, and what was left there could turn a good number into 0x8000000000000000. Programs from older Microsoft compilers convert every float that way and read it as 0. 15.0, 15.5 and 16.0 have the bug. Found while looking into EverQuest's crash at character select (#306).
- **Steam games on the Linux engine start again after Steam updates itself.** Their prefix kept the Steam libraries it was made with, which can't talk to a newer client: Rocket League closed with an error as it called Steam. `linuxhost` now renews them at each launch.
- **The Metal HUD names the driver on the Linux engine**: Mullion, D3DMetal, DXVK, VKD3D-Proton, WineMetalGL or plain Vulkan, with its version. The HUD belongs to the engine's window server there, which didn't know what drew the window; the drivers now tell it.

x86_64 build:

- **Below macOS 27, GPTK 3.0's D3DMetal is the default** (patch 0213, #353). A game that the Steam client started could have no `D3DMETAL_RUNTIME_DIR` from MetalSharp, and then ran on GPTK 4.0 beta 4, which is macOS 27's (metalsharp/MetalSharp#921). Not run on macOS 26.

## 16.0

arm64 build:

- **Suspending a thread no longer hangs with CrossArchitecture** (patch 0371, #293). Apple's emulator could take the signal that suspends a thread without passing it on, when the thread was entering or leaving translated code, and whoever suspended it waited for ever. The server signals such a thread again until it answers. Test `suspend`.
- **Hardware exceptions are caught with CrossArchitecture** (patch 0372, #293). A program that handled a null read or an illegal instruction went on with the wrong registers, or ended with `STATUS_INVALID_UNWIND_TARGET` (0xc0000029). A guard page violation is no longer turned into an access violation either. Test `unwindregs`.
- **Rewritten code runs with CrossArchitecture** (patch 0373, #293) where it is mapped twice, once for writing and once for running, as .NET does with the code it generates. The old code kept running. Test `dualmap`.
- **Programs that map a DLL as data no longer crash with CrossArchitecture** (patch 0374, #293). Phantom Blade Zero crashed that way as it started. Test `datamap`.
- **Textures shared through NT handles on D3DMetal** (patch 0369, #294 and #295): WFDXCompat's D3D11 frontend is now in front of the arm64 D3DMetal too, for x86_64 programs, and hands out the NT handles D3DMetal doesn't have. Videos played by AVPro Video in Unity games were black: Stella Sora's main menu, for one. Test `sharednt`.
- **Videos converted to BGRA have the right colours** (patch 0368, #296). Two of FFmpeg's ARM64EC functions used one register for two values, and games that play their videos through Media Foundation showed them in green and yellow stripes.
- **Programs that lock their code pages while they run** (FEX patch 0150, #289). When another thread locked a page that FEX was reading to translate it, the fault went to the program as one in FEX's own code, and the program hung or went on with damaged state. It now gets the execute fault a processor raises, which names the right page. Tests `codelock` and `execfault`.
- **A suspended thread keeps its native registers** when its x64 context is read and written back (patch 0367, #290). With FEX, the thread could crash as it went on. Test `ctxroundtrip`.
- **32-bit programs run with FEX in a prefix the x86_64 build made** (patch 0366, #288).
- **[mtld3d](https://github.com/athei/mtld3d) can attach to windows** (#267, by catalinb13). It and DXMT look up the Mac Driver's `macdrv_functions` table, which winemac.so exports (`dlls/winemac.drv/d3dmetal.c`). mtld3d is not included.

Both builds:

- **Full screen for games that only have a window with a title bar** (patches 0370 for arm64, 0187 for x86_64, #297 and #298), such as EverQuest. With the Mac Driver option `NativeFullscreenCaptioned`, off by default, such a window goes to native full screen when it is as large as the screen (docs/OPTIONS.md). Also, a window with a title bar that was given a new size while in full screen no longer comes back too small by the title bar's height.
- **`Decorated` is read from the Mac Driver's options too**, where CrossOver has it (the same patches).
- **An optional pipeline cache for D3DMetal** (#292, by tlzxsun in #287), on macOS 26 and later: Metal pipelines are kept from one launch to the next. Off by default, and turned on for one game at a time (docs/OPTIONS.md).
- **WineMetalGL 4.8.1 and a fix after it, `6d24c700`** (#300). `GL_MAX_SHADER_STORAGE_BLOCK_SIZE` is what the Mac's GPU allows (metalsharp/WineMetalGL#159, by pparanoiidd). Draws whose flat shader outputs are written twice stay on the GPU: Minecraft with the Create mod waited for the GPU in every frame (metalsharp/WineMetalGL#162, by pparanoiidd).
- **The version reads "MetalSharp Wine 16.0"** (#301, #302; patches 0375 and 0188).

## 15.5

arm64 build:

- **Apple's CrossArchitecture as the x86_64 emulator of a program** (patch 0363): with `METALSHARP_CROSSARCHITECTURE=1`, a program's x86_64 code runs in Apple's emulator, which comes with the Game Porting Toolkit 4.0 beta 4's arm64 D3DMetal, instead of FEX, on any graphics lane. macOS 27 and later; where it can't be loaded the program runs on FEX, and the log says so. 32-bit programs stay on FEX. FEX is still the default. `smoke-routes.sh` checks it.
- **FEX `b00ee060`** (from `a30542b0`, patch 0149, #278): a call from x86_64 code to a Windows function keeps the arguments it passes on the stack when the stack isn't aligned. AION 2's anti-cheat makes such calls, and the game crashed as it started. On this build the anti-cheat still closes the game afterwards.
- **A thread stopped in D3DMetal's own arm64 code goes on where it was** (patch 0359, #268). Wine sent it to the x86_64 emulator, and the game could crash when a tool loaded a DLL into it.
- **VRChat with Easy Anti-Cheat no longer stops at a black window on the Linux engine** (#275). `steambridge.exe` now passes on Steam's signal before the rest of a large message, which the game was waiting for.

x86_64 build:

- **The fault AION 2's anti-cheat expects of a CPU check is reported** (patch 0185, #281). The check runs one CPUID in Windows' 32-bit code segment, which macOS doesn't have, and the game hung or closed before it had a window. ntdll now reports the fault Windows does. Based on `ncgate.c` (MIT License) in [Shadow0Broker/aion2-crossover-fix](https://github.com/Shadow0Broker/aion2-crossover-fix).

Both builds:

- **MetalVulkan 13.0, `e9c997fb`** (from `3ae9e30d`). MoltenVK and SPIRV-Cross: faster acceleration structure builds, refits and ray tracing, fixes for compacted and animated meshes and deeper recursion, H.265 and AV1 decoding, H.264 and H.265 encoding, and 13 more Vulkan extensions (222 to 235). VKD3D-Proton keeps separate descriptor bindings on MoltenVK, which now offers mutable ones, unless `VKD3D_MOLTENVK_MUTABLE_DESCRIPTORS=1`. DXVK is the same.
- **The Steam installer no longer freezes when Next is clicked** (patches 0360 for arm64, 0181 for x86_64, #272 and #271). A 32-bit program that listed the GPUs through MetalVulkan's MoltenVK called a function that isn't there, and stopped at its next mouse message.
- **Programs that watch a large folder no longer hold up the whole prefix** (patches 0361 for arm64, 0182 for x86_64, #274 and #273). BeamNG.drive never got past its start, and the Steam client stopped responding with it. Up to 65536 entries are followed, instead of 8192.
- **The network connection's cost is reported** (patches 0362 for arm64, 0183 for x86_64, #276 and #277), as unmetered. VRChat asks for it when it enters a world, and crashed without it.
- **The mouse, keyboard and controllers are there on the first start after a switch between the two builds** (patches 0364 for arm64, 0184 for x86_64, #280 and #279). `winebus` could not load from the other build's files, and was not tried again once the prefix was updated.
- **Mullion `744b3941`** (from `a0a4ddfc`, aaf2tbz/mullion#36, #37 and #38, #269, #270): the 227 commits of dttdrv/mullion's main since the last merge. A crash when a clear is followed by a render pass it can't be folded into is fixed, and an upscaler that resets its history by itself does so for one frame instead of two.
- **The version reads "MetalSharp Wine 15.5"** (#284, #285; patches 0365 and 0186).

## 15.0

arm64 build:

- **D3DMetal on the arm64 build** (patches 0356 and 0357): Apple's D3DMetal from Game Porting Toolkit 4.0 beta 4, the first with arm64 code, as `GRAPHICS_BACKEND=d3dmetal` for 64-bit programs. ntdll loads its modules from the app and winemac.drv has the functions it calls, as on x86_64. `stage-d3dmetal.sh` puts Apple's files in the app as Apple signed them; `smoke-routes.sh` checks the lane. No game uses it unless it is picked.
- **FEX translates very large pieces of code again** (FEX patch 0148). Where one function's ARM64 code came to more than 1 MB, FEX stopped with "Unhandled long bind" and the program ended, or hung with a whole core in use: two of the branches 15.0 sends to the end of a piece of code stayed short when it was made again with long ones. Diablo II: Resurrected's loader has such a function, so the game stopped before its first window on every lane. 32-bit programs had it too. `tests/src/bigblock.c` checks both widths.
- **Divide errors reach 64-bit programs** (FEX patch 0147). A program that divides by zero, or whose quotient doesn't fit, gets `STATUS_INTEGER_DIVIDE_BY_ZERO` or `STATUS_INTEGER_OVERFLOW`, as on Windows. FEX's ARM64EC build did not know the faults its own 15.0 code raised for them and stopped. `tests/src/divfault.c` checks both widths.
- **Wine's stack walk ends at a frame that returns to itself** (Wine patch 0358). It went over the same frame for ever when FEX stopped, so the program hung instead of ending.
- **D3DMetal on the Linux engine**: `GRAPHICS_BACKEND=d3dmetal` with `wine -linuxhost` draws Direct3D 11 and 12 with the app's arm64 D3DMetal, on macOS 27 and later, through UTM's d3dmetal-native (`src/d3dmetal-native`). Without it, or on an older macOS, the game runs on Mullion and the log says so.

x86_64 build:

- **D3DMetal from Game Porting Toolkit 4.0 beta 4** (patch 0180), in place of beta 3, on macOS 27 and later. Below macOS 27 it is Game Porting Toolkit 3.0's, as before.

Both builds:

- **Mullion `a0a4ddfc`** (from `c886b625`, aaf2tbz/mullion#35), for Phantom Blade Zero and other Direct3D 12 games:
  - Pixel shaders that write to resources are clipped by Metal again at one raster sample. Unreal's virtual shadow maps shaded the whole 16384x16384 map for each piece of it; in the new test 1/64 of a map takes 0.5 ms instead of 19 ms.
  - Converted shaders are kept when the Mac restarts. Their names had the GPU's ID on that boot in them, so every restart lost them all. Each game converts its shaders once more after this update.
  - Pipeline archives no longer fill the game's memory, and the pipelines made at launch fit the game's samplers.
- **WineMetalGL `726c9322`** (from `60884986`), by pparanoiidd:
  - Vertex data that is not laid out in whole 4-byte words goes to the GPU as it is, on every Apple silicon Mac, instead of being converted by the CPU for each draw. Minecraft with Iris shaders went from 71 to 74 FPS to 87 to 90, measured on an M3 Pro (metalsharp/WineMetalGL#155).
  - Part of a large vertex buffer changed in the middle of a frame no longer splits the render pass: Minecraft without shaders went from 29 render passes a frame to 22 (metalsharp/WineMetalGL#156).
- **MetalVulkan 9.0, `cc56f74a`** (from `5744f9fb`): VKD3D-Proton is rebased onto upstream `91320c71` and DXVK is 3.2.1, so each Direct3D 11 to 3 game rebuilds its DXVK shader cache once. MoltenVK shares Metal command buffers and render passes across small submissions, does an MSAA resolve in the render pass that drew its source, and runs single dispatches between UAV barriers in serial encoders; aliasing barriers no longer end the render pass (metalsharp/MetalVulkan#38, #39).
- **MetalVulkan 10.0, `2119fb6e`** (from 9.0 above, through 9.1 and 9.2). DXVK's shader compiler changed again, so each Direct3D 11 to 3 game rebuilds its DXVK shader cache once more. MoltenVK saves its pipeline archive to a new file each time, since Metal dropped pipelines when saving one archive twice, and clears the working folders Metal left behind, which grew to gigabytes per game. Direct3D 11 stream output writes whole primitives and its statistics query completes. DXVK's HUD shows again. MoltenVK adds cooperative matrices and bfloat16 for native Vulkan programs; sparse resources, device generated commands and present timing pass the Vulkan CTS; and it no longer crashes waiting for an occlusion query that is still being encoded, or drawing with a pipeline whose compile failed. New MoltenVK settings, all off by default: `MVK_CONFIG_MAXIMUM_PRESENT_FRAME_RATE`, `MVK_CONFIG_LINEAR_TILING_FALLBACK` and `MVK_CONFIG_MAX_VRAM_SIZE_MB` (metalsharp/MetalVulkan#42, #44, #45, #48).
- **MetalVulkan 11.0, `16216d1c`** (from 10.0 above). DXVK compiles graphics pipelines in the background once a game's render targets have been bound for five frames in a row, and skips draws until they are ready, so a stutter becomes a frame or two of missing objects; `DXVK_ASYNC=0`, or `dxvk.enableAsync = False` in `dxvk.conf`, compiles them while the game waits, as before. VKD3D-Proton carries Proton-GE's patches: present waits are bounded while a swapchain is torn down, and the parent process image is no longer read for engine detection, which Easy Anti-Cheat flagged. MoltenVK adds descriptor heaps (`VK_EXT_descriptor_heap`, macOS 15 and later), untyped pointers, device address commands, maintenance10 to 12, long vectors, FP8 and the OCP microscaling types, and builds Quake II RTX's ray tracing pipelines (metalsharp/MetalVulkan#52 to #55, #58, #61 to #63, #65).
- **MetalVulkan 12.0, `01093e18`** (from 11.0 above). Only MoltenVK and SPIRV-Cross changed; DXVK, VKD3D-Proton and the Wine module are 11.0's. MoltenVK adds 27 Vulkan extensions (193 to 220) for native Vulkan programs: cooperative vectors (`VK_NV_cooperative_vector`, `VK_EXT_cooperative_vector`), H.264 decoding on VideoToolbox (`VK_KHR_video_decode_h264`), GDeflate memory decompression (`VK_EXT_memory_decompression`, macOS 13 and later), indirect memory copies, `VK_EXT_map_memory_placed` (which Wine's WoW64 mode uses to give 32-bit programs Vulkan memory), more of `VK_EXT_extended_dynamic_state3`, and depth clamp, depth bias and feedback loop extensions. Descriptor heaps take acceleration structures and ray tracing pipelines. SPIRV-Cross no longer corrupts long vectors kept on the stack in threadgroups of more than 64 threads (metalsharp/MetalVulkan#51, #66 to #74).
- **Mullion `2a8989a3`** (from `9d73e8ae`, aaf2tbz/mullion#32): dttdrv/mullion's "best" line, which catalinb13 brought over (#230), merged into MetalSharp's and built with LLVM 23. Pipelines still compiling no longer stop a game with `MULLION_ASYNC_PSO`, `MULLION_PREWARM` compiles compute shaders when they are created, and pipelines from the archive are queued at their first draw. New defaults: float render targets are blended by Metal's blender (`MULLION_SHADER_BLEND=1` blends in the shader, which Direct3D's NaN and signed-zero results need), tiled resources tier 4, Metal 4 on Apple9 GPUs and later only, and GPU waits between Metal 4 queues. Fixed in review: a wait for another queue's Signal waits on the CPU while that Signal's buffer still has work done on the CPU (a Present's frame latency, GDI drawing, timestamps read back), as ResizeBuffers1's present queues need; kept DLSS scalers keep their depth texture; Metal 4 command buffers begin again after an alias barrier and free their residency set once; and the shader compiler verifies under LLVM 23 again.
- **FEX `a30542b0`** (from `91e29ace`, patches 0054 to 0148): the FEX work catalinb13 gathered (#226, #228, #230): Apple's x86 flag extension (APFLG) for PF and AF, ARM64EC fast paths for small leaf calls and `QueryPerformanceCounter`, FPCR written only when it changes, a two-way L1 lookup cache, reuse of spill slots, the code cache on WoW64, synchronous signals without faults, CMPccXADD, and x87, `popf` and divide-error fixes, with FEX's own fixes from FEX-2610 to 2612. Fixed in review: fast-leaf invalidation no longer holds the thread lock, each thread has one unmapping window, a leaf with an instruction breakpoint is not inlined, and the cache line size comes from the features read from the registry. Fixed after 15.0's first build, on which Steam never opened its window: a block link dropped because its target had been invalidated says where to go, where it ran a stale address, over and over in steamwebhelper (patch 0143); and `SetJump` is marked `returns_twice`, without which the compiler could reuse stack slots that a restarted compile still reads (patch 0144). Two more made games slow and could crash programs that rewrite code: lookups of translated code searched the wrong sets of the two-way L1 cache, so calls from x86_64 code into Wine took up to eight times as long and threads could go on running code another had rewritten (patch 0145); and 64-bit memory freed on one thread and allocated executable on another at the same address could stop being executable (patch 0146).
- **`smoke-steam.sh`** checks that Steam opens its window on a built app. Signed builds need it (`STEAM_DIR`, an installed Windows Steam folder).
- **KosmicKrisp (`SharpVK_Switch=1`) on Mesa `807e901f`** (patches/mesa, #227, #230): catalinb13's series, with work by steamac, Willie Abrams, thorinf, georgii pl and Brian Misiak: it brings transform feedback, sparse binding and residency, sampler min/max reduction before Apple10, and shaders translated and compiled on background threads, with draws left out of a frame while their program compiles (`MESA_KK_ASYNC_DRAWS=0` waits). Metal command buffers are split every 4096 encoders, which Metal 4 otherwise fails with OutOfMemory. Fixed in review: each program has its own Metal pipeline archive (`~/.cache/kosmickrisp/archive-v1/pipelines-<exe>.metallib4`), released on every path; a compute dispatch waits for its program unless `MESA_KK_ASYNC_DISPATCHES=1`, since what it writes can be state the game keeps; a device whose archive can't be set up goes on without it; and a changed series no longer deletes Zink's downloaded zlib, which stopped Zink's next build.
- **`sign-app.sh` signs ad hoc again**: without `SIGN_IDENTITY` it stopped before signing anything.
- **Zink (`SharpGL_Switch=1`) works in native arm64 programs.** `lib/zink/aarch64-windows` held an ARM64EC build, which an arm64 process can't load: `libgallium_wgl.dll` failed with `STATUS_INVALID_IMAGE_FORMAT`, so `OPENGL32.dll` was not found and the program exited before drawing. It is ARM64X now, as DXVK's: ARM64 code for arm64 programs and ARM64EC code for x86_64 ones. 14.0 had the same problem.
- **A new MetalVulkan pin builds its own MoltenVK and VKD3D-Proton.** `build-vkd3d-proton.sh` kept the `src/metalvulkan/sources/` checkouts it found, so a build after a pin change still built the MoltenVK, SPIRV-Cross, VKD3D-Proton and dxil-spirv fetched for the earlier pin. Each checkout now records the revision and patches it was fetched from, and is fetched again when they change.

- **5K and other HiDPI displays: games fill the screen at the right size, and changing resolution no longer crashes** (#235 for arm64, patches 0292 to 0351; #236 for x86_64, patches 0117 to 0175). Display mode changes are emulated by default: the display keeps its own mode and a game's resolution is scaled to it with its aspect kept, as on Windows' GPU scaling. A real mode change on macOS switched the display under every app and captured all displays. On a 5K display it also offered modes at one pixel per point that shrank everything. `HKCU\Software\Wine\X11 Driver\EmulateModeset=N` (or desk.cpl) switches real modes again. The emulated list has every refresh rate the display has at its own size, so 1280x720 at 120 Hz on a 144 Hz display is accepted. Gamma (brightness sliders) reaches the display, and the display the game asked for, not always the main one. A deadlock while waiting for a real mode change is fixed. Refresh rates are reported as Windows reports them, every display's mode can be set, and RetinaMode applies only to a 2x main display.
- **On MacBooks with a notch, full-screen games stay below it.** Windows is shown the area below the camera housing as the screen, saved resolutions and `WINE_DESKTOP_SIZE` are fitted to it, and a virtual desktop's frame stays out of native full screen. The app no longer sets `NSPrefersDisplaySafeAreaCompatibilityMode`, which scaled the whole app.
- **Mouse:**
  - Raw input uses GCMouse, keeping fractional motion. Pointers GCMouse doesn't report keep their raw motion.
  - Button ups match their downs, and motion isn't lost when a clip starts or ends or an app warps the cursor.
  - A clicky wheel turns as on Windows, and momentum scrolling is dropped.
  - The cursor is confined to the foreground window.
  - DirectInput warps a clipped mouse back to the centre.
  - GetRawInputBuffer is aligned for 32-bit programs.
- **Controllers:**
  - The SDL GameControllerDB ships in `share/wine/gamecontrollerdb.txt` (`scripts/fetch-controllerdb.sh`, pinned and checksummed) and is loaded before the registry's and `SDL_GAMECONTROLLERCONFIG`'s mappings, which are now parsed and applied correctly.
  - The x86_64 app links SDL beside winebus.
  - Xbox pads over IOHID aren't presented as XInput gamepads.
  - The Joy-Con (L) is recognised.
  - Sustained vibration keeps going, in XInput and Windows.Gaming.Input.
  - XInput reports full stick and trigger resolution.
  - The Home button no longer opens Launchpad.
- **Frame pacing at every refresh rate.** A game's sync interval counts the refreshes of the screen its window is on, at their exact rate, and follows the window to another screen. At 144 Hz, intervals 1 to 4 give 144, 72, 48 and 36 fps on Mullion, WineMetalGL, Zink, DXVK and VKD3D-Proton, windowed and full screen. `D3DKMTWaitForVerticalBlankEvent`, `D3DKMTGetScanLine` and DXGI's `WaitForVBlank` wait for the display's real vblank (from a CVDisplayLink). Frame caps that divide the refresh rate are paced by the display. Zink (`SharpGL_Switch=1`) honours the swap interval: it presented without vsync before (patches/mesa 0053 to 0056). Wine's threads get latency QoS tier 0, `QpcFrequency` is set, and x86_64 programs under FEX read `QueryPerformanceCounter` without a system call (an ARM64EC fast path).
- **msync (USync 6):**
  - Closing a handle another thread waits on no longer fails the wait (WAIT_FAILED).
  - Relative timeouts aren't restarted when a wait changes method.
  - Waits spin briefly before sleeping.
  - Untimed semaphore and mutex waits stay in process for 250 ms.
- **Mullion `4ad2d723`** (from `2a8989a3`, aaf2tbz/mullion#33): the frame pacing above for Direct3D 11 and 12, and `WaitForVBlank` through D3DKMT.
- **WineMetalGL `abc5657d`** (from `95cfaf79`, metalsharp/WineMetalGL#146, #237): the frame pacing above for OpenGL, including `WINEMETALGL_MAX_FRAME_RATE`.
- **MetalVulkan `3ae9e30d`** (from `01093e18`, metalsharp/MetalVulkan#75): MoltenVK's presents complete when their frame is on screen and follow the window's screen; VKD3D-Proton's frame rate limits apply on MoltenVK; DXVK's display-mode frame rate limit follows the swap chain's refresh rate.
- **A prefix no longer freezes when programs start at the same moment** (#240 for arm64, patches 0352 and 0353; #241 for x86_64, patches 0176 and 0177). Making a new prefix could hang for good. The server threw away a starting process's message if it came while the server waited for another process's, and then waited for it forever; and the port for these messages held only five, so programs starting together could all block on it. Starting 12 programs at once froze nearly every time, and now 4,800 starts in a row pass.
- **OpenGL VR games.** MetalVR shows games that draw with OpenGL, through OpenXR (`XR_KHR_opengl_enable`) or SteamVR's OpenVR (OpenComposite), on WineMetalGL; `OPENGL_BACKEND=wine` and Zink have no VR. By cyan, who played SUPERHOT VR (`-force-glcore`) with it on a Quest 3. VR games built with Microsoft's compiler no longer crash in OpenComposite when they ask for the eye positions or the hidden area, with any graphics API (MetalVR `c7f17cb2`, from `9c76b0b3`, metalsharp/MetalVR#19, #20, #21; metalsharp/WineMetalGL#151).
- **WineMetalGL 4.8.0, `60884986`** (from `abc5657d` above, #239, #243):
  - A shader whose source is replaced after it was compiled links as it was compiled, as OpenGL asks (metalsharp/WineMetalGL#144).
  - Initializers on shader outputs are accepted, as other drivers do (metalsharp/WineMetalGL#145); `WINEMETALGL_STRICT_GLSL=1` refuses them.
  - Clears of several framebuffers and buffer copies between draws no longer cost render passes of their own, by pparanoiidd, who measured up to 20% more frames in Minecraft (metalsharp/WineMetalGL#147, #148). Clears still pending no longer slow down draws that sample textures (metalsharp/WineMetalGL#150).
  - `glMultiDrawElements` with `flat` varyings stays one batch when its index offsets are not whole triangles, as in Minecraft with Sodium and Iris: about 58 to 92 FPS in a busy world, measured by pparanoiidd (metalsharp/WineMetalGL#152).
  - A program waits for the pipeline cache at most once, for 50 ms, and no longer waits for it at exit.
- **Mullion `c886b625`** (from `4ad2d723` above, aaf2tbz/mullion#34), for Direct3D 12 games with MetalFX, seen in Phantom Blade Zero (#209):
  - The image no longer goes soft and sharpens again when a game's textures change size and its picture doesn't, as Unreal's do. The temporal scaler and the frame interpolator go on with the frames they have, instead of starting over.
  - The picture no longer shrinks into the top left while a temporal scaler is made ready: only the picture is scaled then, not the whole texture it is in.
- **Games show their own details on Discord** (#247 for arm64, patch 0354; #248 for x86_64, patch 0178). A game with Discord support connects to `\\.\pipe\discord-ipc-0`, which only Discord for Windows makes. `mountmgr.sys` now makes it and passes each connection on to the Discord app on the Mac, with nothing to install in the prefix. MetalSharp's own display of the game being played (metalsharp/MetalSharp#890) steps aside meanwhile. Games on the Linux engine (`wine -linuxhost`) don't have it.
- **The x86_64 app carries KosmicKrisp and Zink**, as the FEX build does: `SharpVK_Switch=1` and `SharpGL_Switch=1` work on it. Its earlier releases were packaged without them.
- **The version reads "MetalSharp Wine 15.0"** (#250, #251; patches 0355 and 0179).

## 14.0

arm64 build:

- **The Battle.net setup gets past 25%** (#213, patch 0289). Every 32-bit thread's CPU area said it had x86 extended state, which under FEX it has no room for. Wine 12.0-rc1 reads the state the flag promises: a system call read past the thread's stack and the thread ended, so the setup stopped after "Initializing cdn config" with its connections open.
- **Microsoft's VC++ 2022 installers no longer hang at "Updating session"**, which stopped MetalSharp's prefix setup (#212, patch 0288). An exception going to 32-bit code took the same flag, the length of the extended context could not be worked out, and the context was written past the top of the 32-bit stack.

Both builds:

- **A 32-bit program's system calls are no slower under `+seh`** (#165; #210 for arm64, patch 0287; #211 for x86_64, patch 0114). Since Wine 12.0-rc1 `RtlWow64GetCpuAreaInfo` worked out the machine's context length on every system call and traced each one: a loop of 300 `dir` commands wrote 4.7 million lines and took twice as long as untraced. The length is worked out once.
- **A virtual desktop can cover the screen, letterboxed** (metalsharp/MetalSharp#820; #216 for arm64, patch 0290; #215 for x86_64, patch 0115). `WINEMAC_DESKTOP_FRAME=fullscreen` makes a virtual desktop's frame a black borderless window over the main screen, with the menu bar and the Dock hidden while the program is active and the desktop in its middle, below a camera housing. `WINE_DESKTOP_SIZE=<width>x<height>` is the desktop's initial size, so a size that is not a standard one can be set. MetalSharp sets both for a game held to an aspect ratio. Built and run on x86_64; the arm64 change was compiled only.
- **WineMetalGL 4.6.0, `82d0177a`** (from `2070da2a`, #217), with 4.5.1 and 4.5.2: loading WineMetalGL makes no Metal device, so a Direct3D game on D3DMetal keeps its own shader cache (metalsharp/WineMetalGL#121); a program that loads `opengl32.dll` and frees it goes on working (metalsharp/WineMetalGL#123); UpscaleGL leaves WebView2's processes alone (metalsharp/WineMetalGL#124); compute pipelines are kept in the pipeline cache, whose folder is pruned (metalsharp/WineMetalGL#127); and a shader without `#version` that mixes an int into float arithmetic compiles (metalsharp/WineMetalGL#130).
- **WineMetalGL 4.7.1, `95cfaf79`** (from 4.6.0 above, through 4.7.0, #231): mesh shaders (`GL_EXT_mesh_shader`, as Metal object and mesh functions, metalsharp/WineMetalGL#138); 64-bit integers and atomics, float atomics, subgroup operations and sparse buffers (metalsharp/WineMetalGL#137); bindless textures and the other multivendor extensions modern GL programs look for (metalsharp/WineMetalGL#139). EverQuest's screen-space vertex shader, which wined3d builds from two shader objects that both declare `invariant gl_Position;`, links again: it was the one error in #222's log, where everything below a line is fog-grey (not tested in the game). Unity games in VR show each eye its own view, and installs reach the runner copies NotProton made for games that ran before (metalsharp/WineMetalGL#134). Minecraft gets fewer copies per frame, compressed HDR render targets and Voxy's indirect draws kept on the GPU (metalsharp/WineMetalGL#131, metalsharp/WineMetalGL#132, metalsharp/WineMetalGL#136). The iOS core builds again: the MetalFX scale from ntdll is macOS only. 4.7.1 fixes 4.7.0's crash at the first draw on M1 to M4 Macs with macOS 26 and later: depth bounds tests, sampler LOD bias and min/max filtering are only used on Apple10 GPUs (M5), whose Metal does them (metalsharp/WineMetalGL#141, by @pparanoiidd).
- **Mullion `9d73e8ae`** (from `fc6c4d65`):
  - **Phantom Blade Zero's DLSS scaler is not made again each time its inputs change** (#209, aaf2tbz/mullion#28). The game goes between two input sizes for one output, and each change made a new temporal scaler, with frames upscaled spatially until it was ready. The scalers and frame interpolators of the two sets of inputs before the current one are kept.
  - **Diablo II Resurrected no longer takes a null pointer exception right after launch** (aaf2tbz/mullion#30). With LLVM 23, the shader compiler erased an instruction still in use where a sparse buffer read was the end of its block, and the compute pipeline was not made.
  - **The Rust port is reverted** (aaf2tbz/mullion#29, #31): the shader store, DXBC reading, the recording arena and compile scheduling are C++ again. It showed no measurable gain in games and added a second toolchain to every build. `build-mullion.sh`, `build-mullion-x86_64.sh` and `build-mullion-native.sh` no longer ask for `cargo`; MetalVR still needs it.
- **MetalVulkan `5744f9fb`** (from `068b5c83`): a draw after `vkCmdClearAttachments` in a render pass no longer reads the clear colors as descriptor set 0's argument buffer (metalsharp/MetalVulkan#36, #37).
- **MetalVR `9c76b0b3`** (from `4963c57f`): a Vive Pro's wands are identified. Their configuration reads are tried again, with a delay, off the HID run loop (metalsharp/MetalVR#17, by maerten).
- **Video is decoded in hardware.** GStreamer's VideoToolbox decoder (`libgstapplemedia.dylib`: `vtdec_hw`, `vtdec`) is built and packaged, and Media Foundation and DirectShow use it for H.264, HEVC, MPEG-2, JPEG and ProRes in place of FFmpeg's software decoders: about a quarter of the CPU time for 1080p H.264 and 4K HEVC, with identical frames. Upstream's plugin needs GstGL, which this GStreamer is built without, so `patches/gst-plugins-bad` builds the decoder alone with system-memory output. VP9 and AV1 stay on FFmpeg (GStreamer 1.26's decoder doesn't take them). `GST_PLUGIN_FEATURE_RANK=vtdec_hw:NONE,vtdec:NONE` turns it off.
- **The version reads "MetalSharp Wine 14.0"** (#219, #220; patches 0291 and 0116).

## 13.0

arm64 build:

- **Wine starts on macOS versions where every start failed with "dyld cache '(null)' not loaded"** (#201). The arm64 loader's 4 GB reserve after itself, added for Phantom Blade Zero (#135), covered the address macOS keeps the shared system libraries at (0x180000000). macOS 27.3 then gives each Wine process a private copy of them; other versions stop before `main()` with `Library not loaded: /usr/lib/libSystem.B.dylib`, and no prefix can be made. The reserve is now 1.5 GB and ends below that address (patch 0284).
- **The Epic Games Launcher stays signed in** (#200, by multision). It binds its saved sign-in to a P-256 key in the Microsoft Software Key Storage Provider, which lived only as long as the process that made it, so at its next start Epic refused the refresh and the launcher showed "could not connect to server". The key is now kept in the prefix, where the x86_64 build already keeps it (patch 0283).

x86_64 build:

- **Every process in a prefix sees AVX** (#199, by multision). Rosetta shows a process AVX and AVX2 only when it starts with `ROSETTA_ADVERTISE_AVX`, and a prefix's services could be started by a Wine process without it. The Rockstar Games Launcher then showed "Failed to connect to the Rockstar Games Library Service". A process started without the variable now sets it and starts the loader again, once (patch 0111).

Both builds:

- **Wine 12.0-rc1**, from Wine 11.22 (#203 for arm64, patch 0285; #204 for x86_64, patch 0112). The `wine-12.0-rc1` tag is merged into both trees, with the fixes the merge needed to build: user shared data pages are mapped with the new page allocator, win32u's cursor clip takes a DPI, vkd3d's `tpf.c` no longer names two opcodes that became one, and a duplicate `RtlGetEnabledExtendedFeatures` is gone.
- **Mullion `fc6c4d65`** (from `e2da7d29`):
  - **A game no longer stops while DLSS starts** (aaf2tbz/mullion#26). MetalFX loads what a temporal scaler needs at the scaler's first frame, which held the game for a fraction of a second to minutes. The scaler is now made ready on a thread of its own, and frames are upscaled by MetalFX's spatial scaler until it is. `MULLION_METALFX_WARM=0` turns this off.
  - **Phantom Blade Zero no longer runs out of memory** (aaf2tbz/mullion#27). D3D12 format list casting (`RelaxedFormatCastingSupported`), turned on by the upstream merge in `e2da7d29`, is reported only with `MULLION_D3D12_FORMAT_CASTING=1`: a game that sees it makes its textures with format lists, which cost memory here.
  - **Metal's record of archive use is removed before it fills** (aaf2tbz/mullion#26), so Metal stops logging `MDB_MAP_FULL` at every write.
- **MetalVulkan 8.0, `068b5c83`** (from `1d1f2c3a`): the memory budget follows macOS's memory pressure, DXVK builds earlier launches' pipelines ahead of their draws, MoltenVK compiles fragment shaders alongside vertex shaders, D3D12 DXIL compute shaders go to Metal Shader Converter without a SPIR-V compile first, and damaged caches are recovered from (metalsharp/MetalVulkan#34).
- **The version reads "MetalSharp Wine 13.0"** (#206, #207; patches 0286 and 0113).
- **The build scripts find rustup's `cargo` for Mullion**, whose DXBC decoding and scheduling are in Rust: `build-mullion.sh`, `build-mullion-x86_64.sh` and `build-mullion-native.sh` add `~/.cargo/bin` to the build's `PATH`, as `build-metalvr.sh` does.

Earlier pin moves, both builds:

- **Mullion `e2da7d29`** (from `6336fc32`):
  - **GTA V Enhanced starts and plays** (aaf2tbz/mullion#19, by multision). Mullion's D3D12 core exports `D3D12SDKVersion`, its DXGI factory implements `IDXGIFactory7`, the Social Club overlay can hook `ExecuteCommandLists` and `Signal` on ARM64EC, and recorded pipelines are replayed only on a device that has been built (the Rockstar Games Launcher died with a divide by zero on x86_64).
  - **Up to date with upstream** (dttdrv/mullion `8af591ce`, from `0c637785`).
  - **DXBC decoding, the recording arena and compile scheduling are in Rust** (aaf2tbz/mullion#20).
- **MetalVulkan `1d1f2c3a`** (from `f11586d1`): installers for CrossOver and other Wines, which extract `.tar.zst` packages without a pipe, and fixes for code-scanning alerts (metalsharp/MetalVulkan#31, #32, #33).
- **MetalVR `4963c57f`** (from `10ef34b6`): a stalled lighthouse feature request is tried again (metalsharp/MetalVR#16).

## 12.0

arm64 build:

- **Easy Anti-Cheat games that ship NVIDIA Streamline start on the Linux engine.** Wine's exports are hidden from a game that comes with Streamline (The Witcher 3 starts Streamline only without `wine_get_version`), and EAC's bootstrapper tells Wine apart by that same export. Fortnite's bootstrapper (EAC 2.0.0) then took the Mac for Windows, fetched EAC's `win64` module instead of `linux64`, and stopped on "StartService failed with 1275" when its kernel driver could not load. A game with an `EasyAntiCheat` folder or `start_protected_game.exe` beside its program or at its top now keeps Wine's exports, with or without Streamline (patch 0278).
- **A launcher's Easy Anti-Cheat game runs on the Linux engine, signed in through the launcher.** When MetalSharp's `launch.env` beside a game sets `METALSHARP_LINUXHOST_HANDOFF=1`, the game the Epic Games Launcher starts on this Wine is handed to `wine-linuxhost` with the launcher's arguments, its sign-in among them, and its install folder becomes the engine's `/opt/game`. The Wine process stays as a stand-in, so the launcher sees the game running, and the engine's session ends with it (`LINUXHOST_STANDIN_PID`). Only the program's name is logged. Rocket League, installed on an external drive, plays online with EAC on (patch 0279).
- **Phantom Blade Zero no longer stalls on its loading screen** (#189). An asynchronous request could complete into an I/O status block that straddles a 16-byte boundary; the store took an alignment fault, which Wine dispatched on the kernel stack, and the ARM64EC fault handling freed memory under the wait, so the game's HTTP thread looped forever. Wine now writes such a status in two halves and handles a misaligned fault in a system call as one (patch 0281).
- **SteamVR games on MetalVR's SteamVR driver**, which the app now carries (`lib/metalvr/steamvr/metalvr`, #191): `metalvr steamvr` registers it with the Steam prefix's SteamVR, which then sees the headset `metalvrd` drives. MetalVR `10ef34b6`: games set up for OpenComposite get their own `openvr_api.dll` back while the driver is on (they failed at `xrBeginSession` with SteamVR holding the headset), and a VR game's desktop window never comes to the front, which slowed the headset to about ten frames a second.

Both builds:

- **A full-screen game fills the display below the notch** (MetalSharp#820). On a Mac with a notch, macOS puts a window that fills the built-in display below the camera housing, about 33 points shorter than the display Wine reports, so a full-screen game was cut off at the top and bottom and its cutscenes and interface didn't line up. Wine's loader, the x86_64 and FEX apps, and the Linux engine's game apps now set `NSPrefersDisplaySafeAreaCompatibilityMode`: while the game is in front, macOS gives it a display mode that ends below the housing (Wine patches 0280 (arm64) and 0109 (x86_64)).
- **WineMetalGL 4.5.0** (from 4.2.0): Minecraft 26.2 starts in Prism Launcher with the Arm64 Fixes, Sodium 0.9 on Minecraft 26.2 draws its terrain, `GL_ARB_derivative_control` works in shaders below GLSL 4.00 (Distant Horizons' SSAO), and `glMultiDraw*` binds once and draws many instead of rewriting triangle indices on the CPU. Textures in S3TC, RGTC and BPTC are converted on upload for GPUs without BC compression.
- **GTA Vice City on DXVK gets past its black screen** (MetalSharp#866). MoltenVK's SPIRV-Cross didn't pass a sampler's emulated reduction mode to the helper functions that sample through it, so a shader failed to compile with `undeclared identifier 's_samplersReduction'` (metalsharp/MetalVulkan#30).
- **Mullion `6336fc32`** (from `a5469d53`):
  - **Its shader converter is on LLVM 23** (from 15), and Mullion is up to date with upstream (dttdrv/mullion `0c637785`): D3D12 sparse formats, geometry-shader packing on M1, and Direct3D's rasterization rules.
  - **Fewer hitches in Direct3D 12 games**, on by default: a memory-pressure governor with a 0.7 memory budget, QoS for Mullion's threads, more pipelines compiled at once, pipelines recorded and rebuilt ahead at the next start (like Fossilize), and pixel shaders specialized on the root constants a game keeps, built on a background queue so they never hold back the game's own pipelines. In Phantom Blade Zero a frame over 33 ms came every 1.4 s instead of every 0.6 s, and the p99 frame time fell from 82 ms to 36 ms. Each is turned off with its switch `=0` (`MULLION_PRESSURE_GOVERNOR`, `MULLION_THREAD_QOS`, `MULLION_D3D12_CONCURRENT_COMPILE`, `MULLION_PIPELINE_REPLAY`, `MULLION_SPECIALIZE`); `MULLION_BUDGET_FACTOR` sets another budget.
- **WineMetalGL's narrow integer vertex attributes** whose sign doesn't match the shader's are fetched on the GPU (metalsharp/WineMetalGL#120).
- **The version reads "MetalSharp Wine 12.0"** (#194, #195).

## 11.12

arm64 build:

- **`wine -linuxhost`: games whose anti-cheat supports Linux, with the anti-cheat on.** The app carries a second Wine, MetalSharp Wine built for x86-64 Linux, which the Linux engine ([voile-lkd](https://github.com/Zagrios/voile-lkd), Zagrios's engine for Obelisk) runs in native arm64 processes with no virtual machine: LKD serves its Linux system calls and FEX translates its code. Rocket League (Epic) starts with Easy Anti-Cheat enabled. `wine -linuxhost <program>`, `wine-linuxhost` or `WINE_LINUXHOST=1` choose it; nothing else changes. Its graphics: Direct3D 11 and 12 through Neptune on Mullion's native build, OpenGL 4.6 through WineMetalGL (the arm64 core, reached through FEX thunks), Vulkan 1.4 through Venus on MetalSharp's MoltenVK, and DXVK and VKD3D-Proton (`GRAPHICS_BACKEND=dxvk`, `vkd3d`); 32-bit programs run with new WoW64. It keeps prefixes of its own (`docs/ANTI-CHEAT.md`). Sound on it has not been checked. The Linux root it runs in is unpacked on first use with macOS's own `tar`, so nothing has to be installed for it.
- **Steam games on `wine -linuxhost`**, through the arm64 Steam you already use. `steambridge` (`tools/steambridge`) carries the game's Steam client connection from the Linux engine to Steam in the arm64 prefix, so the game is the logged-in user's, goes online, and shows as running in Steam. Steam's Stop ends the game, and the game ending makes Steam show it stopped; if Steam isn't running, the game doesn't start. Saves are shared with the arm64 prefix (its `AppData`, `Documents` and `Saved Games` folders are the game's). With `LINUXHOST_EAC=1` the front end starts the game through its anti-cheat launcher (`start_protected_game.exe`). ELDEN RING runs with Easy Anti-Cheat and goes online; Fall Guys plays. Epic games get a stand-in for the launcher their anti-cheat starter looks for, and an Unreal game's `Engine` folder beside it is mapped in. The mouse moves a game's camera (`wineobelisk.drv` hands each move to win32u at once), and Unity games draw (Neptune names its swap chain's back buffer to Mullion, which then allows the sRGB view of it).
- **The app is over a gigabyte smaller than it would have been**: Wine's Windows modules ship without their debug information (2.4 GB of DLLs became 1.0 GB). Wine's own crash backtraces no longer name functions in those modules.
- **Counter-Strike 2 no longer crashes 25 to 45 seconds in** (#172). Its lock-free queue reads a node's next pointer between two reads of a count, and takes an unchanged count as proof the pointer was current. The game's DLLs list which memory accesses need x86's ordering (MSVC's volatile metadata), FEX orders only those, and that read is not listed: under FEX it could come late, after another thread had freed the node, and the game read through a null pointer (`rendersystemdx11.dll`, `tier0.dll`). For `cs2.exe`, Wine now hides that metadata from FEX, which then orders every access in the game's modules.
- **Phantom Blade Zero no longer hangs at startup** (#135, #164). In an ARM64EC process, memory that x64 code allocates as executable is no longer mapped executable on the host: FEX runs x64 code from its own translations, so those pages only need to be readable and writable. Before, each burst of writes flipped the pages between executable and writable, and macOS retyped each page in the kernel (`sptm_retype`) every time.
- **The Linux engine's parts are credited and licensed in the app**: `lib/linuxhost/licenses/NOTICE.md` and the license texts beside it name voile-lkd (Zagrios, GPL 3.0), Neptune (UTM's driver, Turing Software, MIT; Zagrios's changes GPL 3.0) and voile-wine's drivers (LGPL 2.1 or later). See `docs/LICENSES.md`.
- **The earlier Easy Anti-Cheat work is removed**, in favor of the Linux engine that runs EAC games with EAC enabled (`wine -linuxhost`): the Linux module host (`lib/linuxhost`, `source/linuxhost`), and Proton's EasyAntiCheat runtime support in Wine (`PROTON_EAC_RUNTIME`, the EAC bridge's load order, the EAC launcher marking, and Steam setting the runtime's path). BattlEye's support (`belauncher.exe`, `PROTON_BATTLEYE_RUNTIME`) stays.

Both builds:

- **A crash on a thread Wine didn't create ends the process with that crash's own signal** (#167, #168, #169, by Mason). GStreamer's, CoreAudio's and Metal's threads have no Wine thread data, and a fault, trap or abort on one went through Wine's exception path, which crashed again: the report showed that second fault, and WineMetalGL's crash report claimed it. Wine now prints one line naming the signal, restores its default action and lets it end the process; WineMetalGL reports a breakpoint in host code (glib's `g_error()`) as what it is, and keeps its handler's own frames out of the blame.
- **MetalVR `2c1aecf9`** (from `c83d51fa`, metalsharp/MetalVR#14): smoother SteamVR games, and no more flashes of an old view. `metalvrd`'s frame pacer keeps the headset's refresh grid when a frame is late. Frames holding an old picture are left out so the headset reprojects the last good one. The SteamVR driver sends each frame one `Present` later, once the game has finished drawing it. That costs SteamVR games one refresh of latency (~14 ms at 72 Hz).
- **Mullion `a5469d53`** (from `e2c7adc1`, aaf2tbz/mullion#10, aaf2tbz/mullion#9): **`threadrip.exe`**, a test tool that says where a hung game's threads are when no stack walk can: it stops each thread a moment, takes its context and prints the instruction as module+offset, the registers, the code around it and the return addresses on its stack, then lets it go on. It works on a game spinning in FEX's JIT (Phantom Blade Zero's save-load hang, #135), where `where.exe`'s walk and `lldb` cannot. A native macOS build (`libmullion-native.dylib`) for `wine -linuxhost`: Neptune's render server draws Direct3D 11 and 12 with it, and it allows the sRGB view of a swap chain's back buffer that Neptune names to it. The Windows DLLs share source it touched; they are meant to behave as before. Blade & Sorcery's shoreline renders whole: a built-in profile caps its tessellation factor at 4 (multision).
- **WineMetalGL 4.2.0** (from 4.1.0): legacy CS:GO loads and plays faster (occlusion queries and depth and stencil blits on the GPU), OpenMW's rain, smoke and waterfalls draw (mipmaps of compressed textures), Another Brick in the Mall starts, City of Heroes offers all its graphics features, NEON uploads and readbacks, and per-game frame rate limits in WineMetalGL Settings.


FEX build:

- **`FEX_BLOCKJITNAMING=1` names every guest instruction** (#153). The map FEX writes for a profiler (`/tmp/perf-<pid>.map`) gets each block's lines when it is compiled, one per guest instruction, so a host PC from `sample` resolves to the game's own instruction. Before, a thread's lines waited in a buffer whose time check never passed: a thread spinning in its loop never wrote them, even when the process was killed.

## 11.0

Both builds:

- **Mullion `e2c7adc1`** (from `2702d6e1`):
  - **DLSS Frame Generation without flicker or ghosting.** Generated frames are made from the frame without UI with the presented frame as MetalFX's composited UI, so what the game draws over the scene after it (the blurred, darkened background of Unreal's menus) is kept: Phantom Blade Zero's menus no longer flicker between a sharp, bright frame and a dark one. The interpolator reads depth and motion vectors where their content is in a larger texture (dynamic resolution renders into its top left), which made everything that moved ghost. It is given the camera where a game gives it (`DLSSG.CameraPos` and the like).
  - **A shader cache keeps a newer Mullion's files**, so the FEX and x86_64 builds can share a game's cache (metalsharp/MetalSharp#848) without removing each other's.
- **No more whole-game freezes when a game starts a program** (#141, #142). Wine started each Windows program with two forks. On macOS a fork copies the address space map of the whole process, which takes seconds in a large game, and every thread that allocates memory waits until it finishes: Black Myth: Wukong froze for about 14 s each time. Programs are now started with `posix_spawn`, which copies nothing.
- **DLSS Frame Generation can be turned on in Black Myth: Wukong** (#141, #142). New and updated prefixes have hardware-accelerated GPU scheduling on (`HwSchMode` = 2 under `HKLM\System\CurrentControlSet\Control\GraphicsDrivers`). Wukong reads it and greyed Frame Generation out without it. A value already set in a prefix is kept.

FEX build:

- **Phantom Blade Zero starts** (#135, #137). Wine reserves 4 GB above the aarch64 loader before malloc starts, so a game's low allocations fit on 8 GB Macs, and an executable without relocations at 0x140000000 always maps (Black Myth: Wukong's `c0000018`, #136). Denuvo's code, which rewrites itself with `NtWriteVirtualMemory` and reads firmware tables into pages FEX has write-protected, is told to FEX and retried. V8's `0x04 == old_protection` check passes: a written `PAGE_WRITECOPY` image page made read-only is reported as `PAGE_READWRITE`.
- **Overwatch starts** (#147). FEX stalled the game at startup:
  - **Deadlock.** The flush FEX makes after writing its own code was reported back to FEX, and with its code-invalidation lock held that report waited on a thread that was waiting for the same lock. FEX no longer reports its own flushes.
  - **Null calls.** A guest call through a null pointer jumped to address 0 in FEX's own context, so the game's handler for it got FEX's registers. It now faults with the guest's own state.
- **Two crashes while Overwatch loads into a match are fixed** (#146, #147). Both were already in 9.0. They aren't confirmed in a match yet.
  - **Relocated DLLs.** A DLL Wine couldn't load at its preferred base kept that base in its header, where Windows gives the real one. Overwatch computes addresses from it in Steam's `tier0_s64.dll`.
  - **Parity flag.** It was lost across exception handlers, so the decrypt-on-execute protection branched the wrong way after decrypting a page.
- **Age of Empires II: Definitive Edition starts and plays** (#152, #7). It froze on its splash screen, or crashed soon after. FEX's code invalidation walks the list of the game's threads without the lock that thread creation and exit hold when changing it, so a thread starting or exiting meanwhile sent it into freed memory. The list has a lock of its own now.
- **JIT compiles are faster** (#145). IR blocks are appended without walking the block list, and the per-op IR properties are inline tables. Overwatch's startup code compiles in about 12 s instead of 14.

x86_64 build:

- **Phantom Blade Zero starts** (#138). Rosetta has no debug registers: Wine keeps them per thread and emulates execute breakpoints by making the page non-executable, raising `EXCEPTION_SINGLE_STEP` on a hit and single-stepping the rest of the page. The V8 write-copy fix applies to every image.

## 10.5

x86_64 build:

- **Games Steam starts get their launch environment** (#131). A program started by another Windows program, so every game the Steam client starts, read its `.metalsharp/launch.env` from a wrong path and got none of it: no graphics lane, no Metal HUD, no NVIDIA GPU and so no DLSS, on Mullion, D3DMetal and VKD3D / DXVK. Since 9.0. Games now get all of it, and DLSS shows on every lane.
- **Game Settings > Advanced applies**: `launch.local.env` is read after `launch.env`, as on the FEX build.
- **The FEX build's fixes, ported** (#131):
  - Proton's per-game rules for the programs Steam starts (`share/proton/appcompat.env`), with `DXVK_ENABLE_NVAPI=1`, which DXVK's DLSS needs.
  - God of War Ragnarok's pipeline compiles no longer hang MoltenVK; Hogwarts Legacy is shown no ray tracing, which froze it.
  - A swapchain MetalFX upscales is no longer reported as suboptimal, so VKD3D-Proton and DXVK stop recreating it every frame.
  - MetalFX games and ELDEN RING stay out of native fullscreen.
  - Direct3D 9 describes the GPU Mullion's DXGI does (it showed a GeForce GTX 470, and Counter-Strike 2 called the driver out of date).
  - The fullscreen presentation options no longer loop when focus moves between apps.
  - Battle.net's browser composites in software, so its windows aren't black.
  - Directory changes are reported as they happen, unreadable memory as a partial copy, a process's memory counters are real, `FileAllocationInformation` works, and a path through a file reports the path as not found.
  - A `.metalsharp/trace` log keeps to its `limit=`; MoltenVK logs errors only.
  - With msync on, in-process sync objects no longer keep a file descriptor each.
- **New prefixes get the FEX build's files**: Liberation as `arial`/`times`/`cour` `.ttf` for programs that open fonts by file name (Unity), Japanese, Chinese and Korean font families mapped onto macOS's, and Microsoft's shader compilers (DXC, and the SDK's `d3dcompiler_47` for 64-bit programs).

Both builds:

- **The Wine version reads "MetalSharp Wine 10.5"** (#131, #132).

Building:

- **`scripts/smoke-routes.sh`** checks every graphics lane of a built app, for a program started directly and one started by another program: its `launch.env`, `MTL_HUD_ENABLED`, the NVIDIA GPU (RTX 4080), NVAPI, and Mullion's log. `package-x86_64.sh` and `build-all.sh` (its `smoke` step) run it, and a failure stops the build.
- `package-x86_64.sh` makes the app owner-writable before signing (D3DMetal's trees were read-only, which stopped MetalSharp's DMG staging), and `sign-app.sh` refuses a Developer ID build without its provisioning profile (MetalSharp's FEX DMG requires it).
- `package-x86_64.sh` ships `appcompat.env`, the Liberation copies and the shader compilers (`PREFIX_FILES`, the `fonts` and `shader-compilers` steps' `install/`); `stage-shader-compilers.sh` stages the x64 compilers too.

## 10.0

Both builds:

- **Mullion `2702d6e1`**: textures, render targets and draws are much faster. Some examples, measured on an Apple M6:
  - D3D11 GPU copies into a buffer the render pass read: 147× faster.
  - D3D12 aliasing barriers no longer end the render pass: 74×.
  - D3D12 texture creation: 60×.
  - Big render targets are reused instead of remade: 46× (D3D12) and 8.8× (D3D11).
  - Depth-stencil textures created with initial data: 31×.
  - D3D12 render targets keep Metal's lossless compression: 4.5×.
  - Tessellation is 1.7–1.8× faster in its stages.
  - Sampled-only textures keep lossless compression too; `MULLION_D3D12_COMPRESS_SAMPLED=0` turns that off, and `MULLION_D3D12_TEXTURE_POOL=0` and `MULLION_D3D11_TEXTURE_POOL=0` turn off the render target reuse.
- **msync is WineForge's USync 6**, renamed: more of events, semaphores and mutexes stays in process, including WaitAny and WaitAll on all three. It keeps MetalSharp's fixed 64K mapping granules and its abandoned-mutex fix.
- **USB licence dongles reach Windows programs** (#114, #115): winebus passes USB HID devices with a vendor-defined usage page through, such as EXOCAD's Feitian dongle (#66).
- **`_strerror_s`** is implemented in ucrtbase and the msvcr DLLs, which GTA V Enhanced's Epic bootstrapper needs (by @multision: #109, #110, #111).
- **GTA V Enhanced is shown an AMD Radeon RX 6800 XT** in `winemac.conf` (by @multision: #112).
- **The Wine version reads "MetalSharp Wine 10.0"** in both apps (#126, #127).

x86_64 build:

- **Wine 11.22**, from Wine 11.17: WineForge's `main` (Wine 11.22, WineForge 0.6.0.9) is merged in, with its ports to 11.18 to 11.22, the native Steam bridge, GCMouse and its launcher fixes (#117). All of Wine is now built from `src/wine-x86_64`; the app used to lay eight rebuilt modules over the `bundles` release's Wine (#119).
- **The Rockstar Games Launcher runs**, on Mullion with WFDXCompat's launcher companion, as on the arm64 build (#113: #120, #122, #123). It used to fail to initialize on every route.
- **64-bit programs load `d3d8.dll`**, as on the arm64 build.
- **Licenses**: the app carries `lsteamclient`'s, WFDXCompat's and Wine's `NOTICES.md` (#125).

arm64 build:

- **Wine 11.22**: 9.0 shipped Wine 11.20 (#107).
- **Assetto Corsa with Custom Shaders Patch runs under FEX** (by @multision: #105, #106).
- WFDXCompat's `NATIVE_D3D10` launcher flag is `0x10` now that upstream took `0x8` (#121).

Building:

- `scripts/pins.py`, the pre-commit hook and CI keep every `src/` pin on its branch's tip, with its patches (#116).
- `configure-wine-x86_64.sh` configures the x86_64 Wine's build tree, and `build-wine-x86_64.sh` builds and installs all of it.

## 9.0

Both builds:

- **DLLs that an application's own file system serves now load** (#66). Some protectors and packers serve DLLs that are not on disk by hooking `NtOpenFile` and `NtCreateSection` and handing out their own handles. EXOCAD DentalCAD 3.3 and DentalDB load their main assemblies this way. Wine's loader asked the system about such a section, which failed, and then rejected the DLL as the wrong architecture (`0xc000007b`, or `0x800700c1` in .NET). It now reads the image's details from the mapped section, as Windows' loader does (Wine 0193, x86_64 0079).
- Mullion at `aaf2tbz/mullion` `metalsharp-2.1-main` `2a311095` (from `1581eb8a`), with dttdrv/mullion main merged again. Its NGX core is signed by the fork's CI for DLSS.
- **MetalVulkan 7.0** ([metalsharp/MetalVulkan](https://github.com/metalsharp/MetalVulkan), formerly VKD3D-Proton-MacOS) is MetalSharp's Vulkan: MoltenVK 1.4.3 with VKD3D-Proton, and now DXVK too, which moved in from DXVK-MacOS with its history (`dxvk/`). `src/metalvulkan` replaces `src/vkd3d-proton` and `src/dxvk-macos`. DXVK's `ResolveSubresource` can be detoured on this build too (Custom Shaders Patch), and its D3D9 constant updates, push data, spin waits and d7vk's vertex processing run on NEON.
- **MetalFX upscaling no longer holds games to 48 frames a second on a 144 Hz display.** With MetalFX on, a game's display modes are emulated and the screen keeps its own refresh, so a 60 Hz mode's frames waited three of its refreshes. They now wait two, and the game's own limit holds them to 60. The upscaled frame is also the display's size, where it was the window's size before going fullscreen.
- **DLSS gives MetalFX more of what games pass it**: the bias mask as MetalFX's reactive mask, inputs whose content starts inside their textures, and display-resolution motion vectors read directly (macOS 27). Render sizes are within the scales MetalFX takes on the device, and DLSS's statistics report the scaler's memory.
- **Direct3D 11 tessellates on Metal's tessellator** where it tessellates as Direct3D does, about twice as fast at high factors. A draw whose vertex shader reads what the pass's pixel shaders wrote no longer reads stale data.
- **Shader model 6.8** is reported, with its comparison sampling and start locations, and a 6.8 wave size range the GPU cannot run is refused.
- **Geometry shaders run several invocations a mesh threadgroup** where they fit, as Metal Shader Converter does: points-to-quads shaders about 10% cheaper on the CPU.
- NVAPI answers its ray tracing caps and extended acceleration structure builds. An adapter now has a device ID of its vendor's (AMD's 744c by default, where it was 0000), and `dxgi.customSubSysId` and `dxgi.customRevision` are new.
- New options: `d3d11.samplerLodBias` and `d3d12.samplerLodBias`, as DXVK's; `d3d12.ignoreFailedPipelines` (off by default), which gives a game a pipeline Mullion cannot make as one that draws nothing.
- Shader caches are rebuilt once (converter version 127).
- **WineMetalGL 4.1.0** (from 4.0.0): videos a game decodes on a thread of its own play (Call of Duty 4's Bink videos were pink, #58), City of Heroes' blend-state queries are answered, and image atomics work around a Metal bug on the M6.
- **MetalVR 0.2.5** (from 0.2.1), its latest release: MetalFX spatial upscaling of each eye, SteamVR rendering with the headset's own fields of view and IPD, the tracking sample each frame was rendered with, and Touch controllers without SteamVR's grip offset.

x86_64 build:

- **Ubisoft Connect's WebGL keeps the GPU MetalSharp starts it with** (metalsharp/MetalSharp#824): a Chromium browser whose command line already picks ANGLE's backend (`--use-angle=`) no longer gets MetalSharp Wine's software-drawing switches after it, whose `--use-angle=swiftshader-webgl` Chromium took instead. MetalSharp starts Connect with WebGL on ANGLE's D3D11 for the GPU its login's bot protection checks, and on 8.0 a fresh login was blocked. A browser started without `--use-angle=` gets the switches as before (x86_64 0077).

arm64 build:

- **FEX:** TSO emulation is off by default, which runs games much faster; `FEX_TSOENABLED=1` turns it back on for a game (FEX 0038, 0042). Where it is on, volatile metadata covers every block in its ranges, not only blocks with a listed access: a probe's update loop takes 35 ms where it took 64 (FEX 0039). Code buffers are MAP_JIT, written through macOS's per-thread JIT write window instead of a fault and an `mprotect()` call on every code write (FEX 0041). RDTSCP and RDPID run, where they raised #UD (Blender 5.3; FEX 0043, 0044). A deadlock in thread creation that hung Overwatch is fixed (FEX 0037).
- **NEON in Wine's hot paths**, which x86_64 programs reach as ARM64EC, all with the C code's results: string and memory functions in ntdll and the CRTs (byte at a time before), UTF-8 conversion 16 ASCII characters at a time, GDI's AlphaBlend, HALFTONE stretching and glyph drawing, layered window shapes (0.50 to 0.17 ms per 1080p flush), WIC's premultiply and BGR swaps, d3dx9 to d3dx11's format conversion and filtering, and dsound's upsampler (Wine 0182-0189).
- **DXVK's lane runs 32-bit programs and Direct3D 7 to 3** (d7vk's `ddraw.dll` on DXVK's D3D9), and its `d3d8.dll` (Wine 0191).
- **The VKD3D lane (`GRAPHICS_BACKEND=vkd3d`) is one DXVK from Direct3D 12 down to Direct3D 3.** Its DXGI and Direct3D 11 and 10 were DXVK 2.7.1, while Direct3D 9 to 3 and 32-bit programs came from the DXVK lane's DXVK-MacOS. They are now all one DXVK, the same build as the DXVK lane's, with VKD3D-Proton for Direct3D 12. VKD3D-Proton's descriptor copies, spin waits and Metal Shader Converter argument pushes run on NEON, where the ARM64X build had no SIMD at all: CopyDescriptors' set scan is 3.6 to 4.6 times faster from 32 descriptors.
- **64-bit programs load `d3d8.dll`.** Wine built Direct3D 8 for 32-bit programs only, so a 64-bit one's `LoadLibrary("d3d8.dll")` failed on every lane: the DXVK and VKD3D lanes give DXVK's `d3d8.dll` only in place of a builtin the prefix has. It is now built for arm64 too: those lanes run it on DXVK-MacOS, and the Wine lane on wined3d (Wine 0196).
- **Counter-Strike 2 runs on Mullion.**
  - Its D3D11 renderer crashed 25 to 45 s in: a race in its own lock-free buffer pool, which emulation widens. It now runs its job pool on 4 threads (`-threads 4`, unless its command line names a count), which keeps it stable. With 6 or more threads it crashed (Wine 0195).
  - It no longer says the graphics driver is out of date. Direct3D 9 described a GeForce GTX 470 with a 2010 driver, while DXGI described Mullion's AMD GPU. For games on Mullion, Direct3D 9 now describes the same GPU as DXGI (Wine 0194).
- **Games with a lot of hot code start in seconds with multiblock on.** FEX's code buffer stopped growing at 128 MiB and discarded all compiled code whenever it was full. With multiblock, Overwatch's hot code alone was larger than that: the buffer was cleared 328 times during startup, and its window took about 110 s to appear (23 s with multiblock off). The buffer now grows to 1 GiB, which `FEX_MAXCODEBUFFERSIZE` (MiB) changes, and Overwatch's window appears after 26 s with multiblock on (FEX 0045).
- **WineMetalGL's `opengl32.dll` is the builtin `opengl32`**, as Mullion's DLLs are builtins: it is in `lib/wine`, so a prefix's System32 and SysWOW64 copies are WineMetalGL's where they were Wine's. Wine's own moves to `lib/wine-opengl`, which `OPENGL_BACKEND=wine` or `WINEMETALGL=0` still loads (Wine 0192).
- **Zink (`SharpGL_Switch=1`) on MoltenVK has a depth buffer and OpenGL 3.3.** Every depth/stencil image failed to allocate, so a window had none, and the first `wglMakeCurrent` raised `GL_OUT_OF_MEMORY`. Zink now also translates the 10:10:10:2 vertex formats Metal lacks, which held it to OpenGL 3.2 (`patches/mesa` 0002, 0003). OpenGL 4.0 still needs RGB32 texel buffers.
- `scripts/build-all.sh` builds the whole app, with everything the release carries, from a fresh clone. It checks what it needs first and fetches the toolchain, a signed Mullion NGX core and the MetalSharp app's payloads. Each step is logged, and a run picks up from the step that failed (`docs/BUILDING.md`).
- **Battle.net's login and main windows draw again** (#50): on 8.0 both stayed black on a fresh install, every time. Its pages loaded, but with the GPU in process alone Chromium composited them on the GPU, and that never reached the window. `Battle.net.exe` now gets `--in-process-gpu --disable-gpu-compositing` (WebGL keeps the GPU; the pages composite in software, as on the x86_64 build), whether its Launcher starts it or it is started directly (Wine 0190).

## 8.0

Both builds:

- **Two switches for other graphics drivers**, off unless set to `1`:
  - `SharpGL_Switch=1`: OpenGL through Mesa's **Zink** (OpenGL on Vulkan) in WineMetalGL's place (Wine 0175, x86_64 0072; `scripts/build-zink.sh`).
  - `SharpVK_Switch=1`: Vulkan through Mesa's **KosmicKrisp** (Vulkan on Metal, macOS 26 and later) in MoltenVK's place. The arm64 launcher points the Vulkan loader at it; the x86_64 Wine opens the Khronos loader the app now carries (x86_64 0074; `scripts/build-kosmickrisp.sh`).
- **Windowed mode's virtual desktop is a window you can move** (metalsharp/MetalSharp#805): a titled frame the desktop's size, whose windows move with it. `WINEMAC_DESKTOP_FRAME=0` leaves it at the screen's top-left as before (Wine 0177, x86_64 0073).
- **Windows function keys** (metalsharp/MetalSharp#802): `WINEMAC_FKEYS=windows` has the top row send F1-F12 while the program is active, and puts the keyboard's own setting back when it isn't (Wine 0177, x86_64 0073).
- **Steam no longer stops responding when SteamVR starts**: gdi32 exports `D3DKMTGetProcessSchedulingPriorityClass` and `D3DKMTSetProcessSchedulingPriorityClass`, whose absence crashed the 32-bit `steamservice.exe` (Wine 0179, x86_64 0075).
- **MetalVR 0.2.1** ships in both apps (`lib/metalvr`, `bin/metalvrd`): the OpenXR runtime and the server that streams VR games on Mullion to a headset.
- **Mullion alpha 4** ([dttdrv/mullion#297](https://github.com/dttdrv/mullion/pull/297) on `aaf2tbz/mullion` `metalsharp-2.1-main` at `f62d816`): native tessellation, pipelines and archives made at first draw, one pipeline archive per converter version, and the other merged PRs, and performance improvements: faster shader cache and pipeline loads, ray tracing pipelines converted once and compiled up front, compiles moved off the draw path, less work per frame, and DXIL results that match Direct3D's. Its NGX cores are signed by the fork's CI.
- **WineMetalGL 4.0.0**: Foundry Mari's viewport shaders, per-game settings in `winemetalgl.conf` beside a game's `.exe`, 100, 120 and custom frame rate limits, and `opengl32.dll`'s version resource SteamVR checks for.
- **DXVK-MacOS 3.1.1-macos.4**, on the MoltenVK of VKD3D-Proton-MacOS 6.0.
- WFDXCompat at `32e5e73`: the D3D11 frontend for D3DMetal shares resources within a process.

arm64 build:

- **x86_64 programs that ship their own x64 C runtime no longer crash in Wine's DLLs** (#57: EXOCAD's .NET WinForms, in `ImageList_Duplicate`). The compiler gave ARM64EC calls to `memcpy`, `memmove` and `memset` it makes itself no exit thunk, so when such a call reached x64 code it ran the module's first byte; 542 of 7.0's ARM64X modules had them. winecrt0 now gives each module the three exit thunks (Wine 0176).

Also in 8.0, from after 7.0:


x86_64 build. Assetto Corsa with Custom Shaders Patch runs and joins servers (Wine 11 regressions from Wine 10):

- **CSP initializes:** dbghelp's PDB reader returns public symbols again and names functions the linker folded by their own name; CSP finds Assetto Corsa's functions through them (x86_64 patch 0065).
- **Assetto Corsa starts:** d3dx11 creates shader resource views from files, memory and resources, and saves textures to memory and files, DDS with the DX10 header and every mip and layer (0064).
- **Shaders:** vkd3d-shader reads SM4 `call`, `callc` and label registers, and `D3DReflect` keeps a shader's resources when it can't scan its code (0066); `D3DCompile`'s standard includes are found next to sources named with either path separator, which CSP's sky, clouds and post-processing shaders are (0069).
- **Online:** winevulkan gives DXVK-MacOS functions that fail for Win32 handles of extensions MoltenVK lacks, instead of NULL, which it called for D3D11 shared resources (0067).
- **Dialogs over fullscreen:** a window a program opens while its fullscreen window is on screen (CSP's "Failed to launch the race") shows in front of it (0068).
- **D3DMetal:** WFDXCompat's new D3D11 frontend refuses block-compressed render targets as the D3D11 runtime does; D3DMetal created them, and CSP's track textures rendered with black squares (0070, `source/wfdxcompat`).

Both builds:

- Mullion merged with upstream [dttdrv/mullion](https://github.com/dttdrv/mullion) main (`aaf2tbz/mullion` `metalsharp-2.1-main` at `1581eb8a`), with nothing of upstream's left out; its NGX core is signed by the fork's CI for DLSS.
- **SteamVR games show in a headset** (Mullion `998c32a6`, [aaf2tbz/mullion#3](https://github.com/aaf2tbz/mullion/pull/3)). With `MULLION_METALVR` set, which MetalVR's setup does for the Steam prefix (`metalvr steamvr`), Mullion shares Direct3D 11 buffers and Direct3D 12 textures between processes: SteamVR's compositor learns from such a buffer which of a game's eye images is current, and without it a game ran but was black. Without the variable nothing changes.
- VKD3D-Proton-MacOS 5.4 → 6.0.

arm64 build:

- **32-bit programs read their clocks and `cpuid` again** ([#32](https://github.com/metalsharp/MetalSharp-Wine/issues/32)). Both broke when a program keeps the data it writes on a page with its code (one section, or DEP off), which FEX write-protects to catch self-modifying code.
  - A system call writing to such a page failed with an access violation, so `QueryPerformanceCounter`, `GetSystemTimeAsFileTime`, `GetSystemTime`, `GetLocalTime` and `time()` returned 0. Wine now makes the page writable for the call's write, then puts its protection back and tells FEX it changed (Wine patch 0173).
  - A fault on `mov` to or from an absolute address resumed at an earlier instruction, so `cpuid` ran again with EAX overwritten and answered for the wrong leaf (leaf 1's features read as the vendor string). That `mov` now gets its own resume point (FEX 0036).
- **Battle.net loads again** ([#50](https://github.com/metalsharp/MetalSharp-Wine/issues/50)). 7.0 gave it the software drawing arguments every Chromium browser gets, and with them it crashed in `vkCreateBuffer`. It gets `--in-process-gpu` alone again, as in 6.x (Wine patch 0174). The Mullion above (`959aa5ec`) fixes the 32-bit D3D11 path its login and store draw through, which 7.0's Mullion broke.
- **Faster Wine code on Apple Silicon (NEON)** ([#73](https://github.com/metalsharp/MetalSharp-Wine/pull/73), Wine 0182-0188). x86_64 programs reach this code through ARM64EC, so they get the speedups too. Results are bit-exact with the code it replaces.
  - **String and memory functions** in ntdll, msvcrt and ucrtbase: `strlen`, `wcslen`, `memchr`, `memcmp`, `strchr`, `strcmp` and `memmove`. They are 5-17x faster above 32 bytes; `strlen` of 1 KB from an x86_64 program is 240 -> 18 ns.
  - **UTF-8 conversion of ASCII text** (`MultiByteToWideChar`, `WideCharToMultiByte`) is 5-28x faster.
  - **GDI on 32-bit DIBs:**
    - HALFTONE scaling: 3.4x;
    - anti-aliased text: 3.5x;
    - AlphaBlend: 1.4-1.9x;
    - layered-window shape masks: 3x.
  - **WIC** premultiply, unpremultiply and BGR swaps: 4-7x.
  - **d3dx9/10/11:**
    - format conversion between 8-bit channel formats: about 100x;
    - box-filtered mipmaps of 8-bit UNORM formats: 17x.
  - **DirectSound** resampling to a higher rate: 3.2x.
- **Programs that use `rdtscp` or `rdpid` no longer stop with an illegal instruction** ([#70](https://github.com/metalsharp/MetalSharp-Wine/pull/70); Blender 5.3's Cycles render). Both now run and return the processor number Wine reports. CPUID still doesn't advertise them, because the call that answers them is slower (about 45 ns). `FEX_CPUINDEXINTPIDR=1` reads the number from the register macOS keeps it in instead: after a startup check of that undocumented layout, they cost about 8 ns and CPUID advertises them. If the check fails, they stay on the slower path (FEX patches 0043-0044, `tests/src/rdtscp.c`).
- **Overwatch no longer hangs in FEX** ([#65](https://github.com/metalsharp/MetalSharp-Wine/pull/65)): memory, read-file and self-modifying-code notifications and debug register reads no longer wait on the thread list's lock. FEX also writes its code into `MAP_JIT` memory when ntdll offers it, instead of flipping page protections (`METALSHARP_NO_MAPJIT=1` turns that off). Blocks in an image's volatile-metadata ranges no longer fall back to full TSO, and TSO emulation is off by default (`FEX_TSOENABLED=1` turns it back on per game) (FEX patches 0037-0042).

## 7.0

Both builds.

- Steam's window no longer freezes under FEX after it loads. Its web helper runs SwiftShader for WebGL only (`--use-angle=swiftshader-webgl`), as on the x86_64 runtime, instead of compositing Steam's UI through ANGLE on SwiftShader (Wine patch 0164).
- Ubisoft Connect no longer freezes under FEX. Its browser (`upc.exe`) gets the same arguments as Steam's web helper and draws its UI in software, instead of through ANGLE on Direct3D 11 (Wine patch 0165).
- Every Chromium-based program (CEF, Chrome, Edge/WebView2, and the Rockstar, EA and Battle.net launchers) draws its UI in software with the arguments Steam and Ubisoft Connect get, so none of them freezes under FEX the way those two did (Wine patch 0166).
- Programs built on Microsoft Edge WebView2, such as NoHesi Launcher, work on both builds:
  - **The runtime:** the first time such a program runs in a prefix, Wine installs the WebView2 Runtime from Microsoft with the bootstrapper the app now carries. This takes about a minute, once per prefix.
  - **No DirectComposition:** WebView2 draws without DirectComposition, which Wine lacks.
  - **x86_64:** the x86_64 build also gets the software drawing every Chromium browser gets under FEX.
  - **WebView2's window** (a child of its program's window, drawn from another process) now shows, with its cursor, on both builds (Wine patches 0167–0168, x86_64 0060–0061).
- Wine Mono 11.3.99, its main branch at `c019b64ba8` (11.3.0 and the 57 commits after it), on both builds. The packages are in MetalSharp Wine's [`wine-mono-11.3.99`](https://github.com/metalsharp/MetalSharp-Wine/releases/tag/wine-mono-11.3.99) release (Wine patches 0170, x86_64 0063).
- Assetto Corsa's launcher works on both builds:
  - **Its assemblies:** `HKCU\Software\Wine\AppDefaults\<program>.exe\Mono` `PrivatePath` adds folders a .NET program's assemblies are found in. MetalSharp sets `launcher\support` for Assetto Corsa, where the launcher keeps `CEF3.dll` (Wine patches 0169, x86_64 0062).
  - **Its culture and menus:** Wine Mono 11.3.99 lets it change its starting culture's number format, and its menus no longer freeze.
  - **Under FEX:** freed memory is no longer treated as DEP-promoted when it's reused. Mono's JIT code there had been left non-executable, so the launcher crashed in CEF startup (FEX 0035).

## 6.5

Both builds. Proton's Wine changes and the test-suite fixes are the arm64 build's; Mullion and VKD3D-Proton-MacOS 5.4 are both builds'.

- Proton's Wine. Programs Steam starts get Proton's per-game rules for 198 games (`share/proton/appcompat.env`), and Valve's EasyAntiCheat and BattlEye support is ported: the BattlEye launcher redirect and `belauncher.exe`, `PROTON_EAC_RUNTIME` and `PROTON_BATTLEYE_RUNTIME`, and the EasyAntiCheat bridge load order. Easy Anti-Cheat's EOS bootstrapper loads EAC's Linux module into itself, as under Proton, through the Linux module host (`lib/linuxhost`). With Elden Ring, EAC starts and keeps running and the game boots, but plays offline: EAC's in-game client never gets into the game. BattlEye has not been tested with a game. The port is [metalsharp/Proton](https://github.com/metalsharp/Proton), branch `proton_11.0-macos`.
- Fourteen fixes found by running Wine's test suite: network data received into write-watched memory (the .NET heap) was lost, four socket bugs could hang a program, socket options now have Windows' values and sizes, and copy-on-write protection of a read-only file view works. Native ARM64 failures in the six core modules went from 301 to 227, and every unit finishes ([`docs/TESTING.md`](TESTING.md)).
- Steam starts again under FEX after Steam's November 2026 update. Its web helper now gets `--disable-gpu-early-init`, which switched off all of Wine's Steam browser flags, so its sandboxed storage service crashed in a loop (Wine patch 0163).
- Mullion rebased onto upstream [dttdrv/mullion](https://github.com/dttdrv/mullion) main, on both builds, with its NGX core signed for DLSS.
- VKD3D-Proton-MacOS 5.3 → 5.4 on both builds.

## 6.0

- The x86_64 build, `MetalSharp-Wine-x86_64.app`: x86_64 Wine 11.17 under Rosetta 2 with every graphics lane, DLSS on MetalFX and Apple's D3DMetal (Game Porting Toolkit 4.0 beta 3 on macOS 27, 3.0 below).
- FEX runs x86 code more like an x86 CPU: x64 debug registers, code that protectors unlock on execute, undefined flags as Intel sets them, x87 state across exceptions, and the TSC's frequency in CPUID.
- Faster x86 callbacks and cold program starts.
- VKD3D-Proton-MacOS 5.3 with the Metal Shader Converter bridge, WineMetalGL 3.9.0 and a newer Mullion.
