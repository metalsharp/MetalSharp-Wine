<img src="images/options.svg" alt="" width="100%">

# Options and environment variables

Every option here is optional. Most games need only a [graphics lane](USAGE.md#graphics-lanes), and many need nothing.

This page covers MetalSharp Wine 18.0.1. Options can change between releases.

**Using the MetalSharp app?** Use its **Game Settings** instead. The variables on this page also go in **Game Settings > Advanced > Environment variables**. MetalSharp's own [list](https://github.com/metalsharp/MetalSharp/blob/main/docs/environment-variables.md) says which ones have a setting.

**How to set them**

- [Set a variable](#set-a-variable)
- [Settings for one game](#settings-for-one-game)
- [Mac options in the registry](#mac-options-in-the-registry)
- [Replace a DLL](#replace-a-dll)

**What you can set**

- [Common fixes](#common-fixes)
- [General](#general)
- [Mullion](#mullion)
- [VKD3D / DXVK](#vkd3d--dxvk)
- [D3DMetal](#d3dmetal)
- [OpenGL](#opengl)
- [OpenCL](#opencl)
- [Metal Reflex](#metal-reflex)
- [MetalVR](#metalvr)
- [FEX](#fex)
- [Metal HUD](#metal-hud)
- [Logs](#logs)

## Set a variable

Type it before the command. It applies to that start only:

```bash
MTL_HUD_ENABLED=1 GRAPHICS_BACKEND=dxmt "$WINE" Game.exe
```

Use quotes around a value with spaces or `;` in it:

```bash
DXVK_CONFIG="dxvk.maxFrameRate = 60" GRAPHICS_BACKEND=dxvk "$WINE" Game.exe
```

Use `export` to keep it until you close the Terminal window:

```bash
export GRAPHICS_BACKEND=dxmt
```

- Names are case-sensitive.
- A program passes its variables on to the programs it starts. A launcher that is already open keeps the ones it was started with.

## Settings for one game

A file beside a game sets variables for that game only, whoever starts it: you, Steam or another launcher.

1. Find the folder with the game's `.exe`. If there are several, use the one the store starts.
2. In it, make a folder named `.metalsharp`.
3. In that, make a text file named `launch.env` with one `NAME=value` on each line.

In Terminal, from the game's folder:

```bash
mkdir -p .metalsharp && touch .metalsharp/launch.env && open -e .metalsharp/launch.env
```

An example file:

```ini
# Portal 2
GRAPHICS_BACKEND=vkd3d
MTL_HUD_ENABLED=1
DXVK_CONFIG=dxvk.maxFrameRate = 60
-WINEDEBUG
```

- Do not put quotes around values. They would become part of the value.
- `-NAME` removes a variable. Lines that start with `#` are ignored.
- The file wins over variables set on the command line or by the launcher.
- The programs the game starts get its settings too.
- Examples on this page with only a `NAME=value` line are written for this file. On the command line, put quotes around the value.
- The file also tells MetalSharp Wine that this program is a game. DLSS on MetalFX and MetalFX upscaling are then set up for it.
- Finder hides folders that start with a dot. Press <kbd>⌘</kbd><kbd>⇧</kbd><kbd>.</kbd> to show them.

**If you also use the MetalSharp app,** it rewrites `launch.env` each time it starts the game. Put your own lines in `launch.local.env` in the same folder. MetalSharp Wine reads it after `launch.env`, so it wins.

## Mac options in the registry

Some Mac options are kept in the prefix's registry instead. Set one with `reg add`, then [quit everything](USAGE.md#quit-everything) and start the game again.

For every program in the prefix:

```bash
"$WINE" reg add 'HKCU\Software\Wine\Mac Driver' /v LeftCommandIsCtrl /d y /f
```

For one program, with its `.exe` name:

```bash
"$WINE" reg add 'HKCU\Software\Wine\AppDefaults\Game.exe\Mac Driver' /v NativeFullscreenCaptioned /d y /f
```

To go back to the default:

```bash
"$WINE" reg delete 'HKCU\Software\Wine\Mac Driver' /v LeftCommandIsCtrl /f
```

The values are `y` and `n`.

### Screen

| Option | Default | What it does |
|---|---|---|
| `RetinaMode` | `n` | Shows programs the display's full resolution. Sharper, and slower in games. For the whole prefix only. |
| `NativeFullscreen` | `y` | Gives fullscreen games a macOS full screen Space of their own. |
| `NativeFullscreenCaptioned` | `n` | The same for a game that only has a window with a title bar, such as EverQuest. Its window has to be as large as the screen. macOS then draws the title bar, even with `Decorated=n`. |
| `UseNotchArea` | `n` | Uses the strip beside the camera on a MacBook's screen. For the whole prefix only. |
| `CaptureDisplaysForFullscreen` | `n` | Blacks out the other displays in full screen. |
| `AllowVerticalSync` | `y` | Lets OpenGL programs use VSync. |

### Keyboard

| Option | Default | What it does |
|---|---|---|
| `LeftCommandIsCtrl`, `RightCommandIsCtrl` | `n` | Makes that Command key the Ctrl key. By default it is Alt. |
| `LeftOptionIsAlt`, `RightOptionIsAlt` | `n` | Makes that Option key Alt. By default it types special characters. |

### Mouse and controllers

| Option | Default | What it does |
|---|---|---|
| `UseGCMouse` | `y` | Reads the mouse through Apple's Game Controller framework. Try `n` if the mouse misbehaves in a game. |
| `UsePreciseScrolling` | `y` | Smooth scrolling from a trackpad or Magic Mouse. |
| `MacStyleScrollWheel` | `y` | A mouse wheel scrolls in macOS's direction, with its acceleration. `n` turns it as Windows does, one step per notch. |
| `ScrollMomentum` | `y` | A trackpad or Magic Mouse keeps scrolling after you lift your fingers. |
| `DisableControllerGestures` | `y` | Keeps macOS from using a controller's buttons itself. |

## Replace a DLL

Some mods come with a DLL, such as `dinput8.dll`, that goes beside the game. Tell Wine to use it instead of its own:

```bash
WINEDLLOVERRIDES="dinput8=n,b" "$WINE" Game.exe
```

| Value | What it does |
|---|---|
| `n` | The game's DLL |
| `b` | Wine's own |
| `n,b` | The game's, or Wine's if there is none |
| `d` | None |

Put `;` between several: `dinput8=n,b;version=n,b`. In a settings file, write `WINEDLLOVERRIDES=dinput8=n,b`. To keep one for a program in the prefix, use **Libraries** in `"$WINE" winecfg`.

Do not override `d3d9`, `d3d11`, `d3d12` or `dxgi` unless a mod needs it. They are the graphics lane.

## Common fixes

Try one at a time, and remove it if it does not help.

| Problem | Where | Try |
|---|---|---|
| The game does not start, or draws wrongly | Anywhere | Another [graphics lane](USAGE.md#graphics-lanes) |
| Stutter the first time an effect appears | Mullion | `MULLION_ASYNC_PSO=1`. Objects can appear a frame or two late. |
| Stutter that comes back at every launch | D3DMetal, macOS 26 or later | [`METALSHARP_PIPELINE_CACHE=1`](#pipeline-cache). Experimental. |
| A Direct3D 12 game runs out of memory | Mullion, M2 or later | `MULLION_LOSSY_TEXTURES=1` |
| Crash or freeze with ray tracing | Mullion | `MULLION_D3D12_RAYTRACING=0` |
| Crash or freeze with ray tracing | VKD3D | `VKD3D_CONFIG=nodxr` |
| "Lacking support for single texel alignment" in the log | VKD3D | `WINEDEBUG=-all` |
| A Direct3D 12 game draws wrongly on macOS 26 or later | Mullion | `MULLION_D3D12_METAL4=0` |
| An old OpenGL game runs too fast | OpenGL | `WINEMETALGL_MAX_FRAME_RATE=60` |
| A 64-bit game crashes or runs badly | arm64 app | `METALSHARP_CROSSARCHITECTURE=1` |
| Wrong physics or graphics in an old 32-bit game | arm64 app | `FEX_X87REDUCEDPRECISION=0`. Slower. |
| The mouse is stuck in a fullscreen game's window | Anywhere | `METALSHARP_CONFINE_CURSOR=0` |

## General

| Variable | Values | What it does |
|---|---|---|
| `WINEPREFIX` | A folder; default `~/.wine` | The prefix to use. |
| `GRAPHICS_BACKEND` | `dxmt`, `vkd3d`, `dxvk`, `d3dmetal`, `wine` | The [graphics lane](USAGE.md#graphics-lanes). Default: `dxmt` in the arm64 app, `wine` in the x86_64 app. |
| `WINEMSYNC` | `1` on, `0` off | Faster synchronization (msync). On by default in the arm64 app, and **off** by default in the x86_64 app. Use the same value for everything in a prefix. |
| `WINEDLLOVERRIDES` | A list (above) | Uses a game's DLL instead of Wine's. |
| `WINEDEBUG` | Channels, such as `+seh,+loaddll` | Wine's log. `-all` turns it off. |
| `METALSHARP_CROSSARCHITECTURE` | `1` on, default off | Runs a 64-bit x86 program in Apple's CrossArchitecture instead of FEX. arm64 app, macOS 27 or later. |
| `METALSHARP_CONFINE_CURSOR` | `0` off, `1` on | Keeps the mouse inside a fullscreen game. On by default for a game Steam or MetalSharp starts. Cmd+left click in a window also switches it. |
| `SharpVK_Switch` | `1` on, default off | Uses Mesa's KosmicKrisp instead of MoltenVK for Vulkan. macOS 26 or later. |
| `SharpGL_Switch` | `1` on, default off | Uses Mesa's Zink instead of WineMetalGL for OpenGL. |
| `WINDOWS_SCROLL` | `1` on, default off | Scrolls as Windows does: a mouse wheel moves one step per notch, in the direction it turns, and a trackpad stops with your fingers. By default scrolling is macOS's. `windows_scroll` works too. |
| `WINEMAC_FKEYS` | `windows` | Makes the top row F1 to F12 while the program is in front. |
| `WINEMAC_DESKTOP_FRAME` | `0`, `fullscreen` | How Wine's virtual desktop shows: without its movable frame, or centered on a black screen. |
| `GST_PLUGIN_FEATURE_RANK` | `vtdec_hw:NONE,vtdec:NONE` | Decodes video in software, for a game whose videos show wrongly. |

## Mullion

Older `DXMT_` names still work: `DXMT_LOG_LEVEL` is read as `MULLION_LOG_LEVEL`.

### Performance and memory

| Variable | Values | What it does |
|---|---|---|
| `MULLION_D3D9` | `0` off, default on | Uses Wine's own Direct3D 9 instead of Mullion's for a program on the Mullion route. |
| `MULLION_ASYNC_PSO` | `1` on, default off | Skips drawing an object while its shaders compile, so the game does not wait. |
| `MULLION_COMPILER_THREADS` | A number; default twice the Mac's cores | Limits the threads that compile shaders. |
| `MULLION_LOSSY_TEXTURES` | `1` on, default off | Halves the memory of large HDR textures, with a small loss of precision. M2 and later. |
| `MULLION_RESIDENCY_HEARTBEAT` | `0` off, default on | Keeps the game's GPU memory in place while it is idle. |
| `MULLION_BUDGET_FACTOR` | `0.25` to `0.95`, default `0.7` | The share of GPU memory the game is told it can use. |
| `MULLION_SHADER_CACHE` | `0` off, default on | Keeps converted shaders on disk. Turn it off only to test. |

### Compatibility

| Variable | Values | What it does |
|---|---|---|
| `MULLION_D3D12_METAL4` | `0` off, default on | Uses Metal 4 for Direct3D 12, on macOS 26 and later with an M3 or later. `0` uses Metal 3. |
| `MULLION_D3D12_RAYTRACING` | `0` off, default on | Reports ray tracing to the game. With `0`, a game that requires feature level 12_2 will not start. |
| `MULLION_D3D12_MESH_SHADERS` | `0` off, default on | Reports mesh shaders to the game. |
| `MULLION_D3D12_TILED_RESOURCES` | `0` to `4`, default `4` | The tiled resources tier reported to the game. Below `2`, a game that requires feature level 12_0 will not start. |
| `MULLION_D3D12_SHADER_MODEL` | `6.0` to `6.8` | Reports a lower shader model than the default. |
| `MULLION_SHADER_BLEND` | `1` on, default off | Follows Direct3D's exact blending rules for floating-point targets. Slower. |

### DLSS and MetalFX

| Variable | Values | What it does |
|---|---|---|
| `MULLION_ENABLE_NVEXT` | `1` on, `0` off | Shows the game an NVIDIA GPU, so it offers DLSS, which runs on MetalFX. |
| `METALSHARP_DLSS_SCALE` | `ultra_performance`, `performance`, `balanced`, `quality`, `ultra_quality`, `dlaa`, or `0.25` to `1` | The render scale for every DLSS mode, for a game that picks the mode itself. |
| `MULLION_METALFX_SPATIAL_SWAPCHAIN` | `1` on | Renders the game at half the display's size and scales it up. For another factor, see below. |

To pick the MetalFX factor, use `MULLION_CONFIG` instead. This one is 1.5:

```text
MULLION_CONFIG=d3d11.metalSpatialUpscale=True;d3d11.metalSpatialUpscaleFactor=1.5
```

The factor works for Direct3D 12 too.

### Other options

`MULLION_CONFIG` sets any option from [`mullion.conf`](https://github.com/aaf2tbz/mullion/blob/metalsharp-2.1-main/mullion.conf), with `;` between options:

```text
MULLION_CONFIG=d3d11.preferredMaxFrameRate=60;d3d12.preferredMaxFrameRate=60
```

### Mullion logs

| Variable | Values | What it does |
|---|---|---|
| `MULLION_LOG_LEVEL` | `none`, `error`, `warn`, `info` (default), `debug`, `trace` | How much Mullion logs. |
| `MULLION_TRACE_GPU` | `1` or `heavy` | GPU errors and hangs |
| `MULLION_TRACE_MEMORY` | `1` or `heavy` | Memory use, and paging to disk |
| `MULLION_TRACE_SHADER` | `1` or `heavy` | Slow shaders, and shaders that fail |
| `MULLION_TRACE_PRESENT` | `1` or `heavy` | Late frames |
| `MULLION_TRACE_SYNC` | `1` or `heavy` | Hangs and deadlocks |
| `MULLION_TRACE_RESOURCE` | `1` or `heavy` | Textures and buffers made wrongly |
| `MULLION_TRACE_PASS` | `heavy` | Every render pass |
| `MULLION_TRACE_API` | `1` or `heavy` | Mullion's own messages about each call |
| `MULLION_TRACE_CPU` | `1` | Where each frame's CPU time goes |

`heavy` slows the game and writes large logs. Mullion's logs go to `~/Library/Logs/Mullion/<program>/`.

## VKD3D / DXVK

This lane runs Direct3D 12 with VKD3D-Proton, and Direct3D 11 and older with DXVK. Both run on MoltenVK.

### Direct3D 12 (VKD3D-Proton)

| Variable | Values | What it does |
|---|---|---|
| `VKD3D_CONFIG` | A list, with commas between items (below) | Turns features on and off. |
| `VKD3D_FRAME_RATE` | A number; `0` is no limit | Frame rate limit. |
| `VKD3D_METALFX_SPATIAL` | `1` on, `0` off | MetalFX upscaling, whatever the config file says. |
| `VKD3D_SWAPCHAIN_PRESENT_MODE` | `IMMEDIATE`, `MAILBOX`, `FIFO`, `FIFO_RELAXED`, `FIFO_LATEST_READY` | Forces a present mode, where it is supported. `FIFO` is VSync. |
| `VKD3D_DEBUG` | `none`, `err`, `info`, `fixme`, `warn`, `trace` | How much VKD3D-Proton logs. |

Useful `VKD3D_CONFIG` items:

| Item | What it does |
|---|---|
| `nodxr` | Hides ray tracing from the game. |
| `dxr` | Offers ray tracing even where it is considered unsafe. |
| `single_queue` | Does not use separate compute and copy queues. |
| `skip_application_workarounds` | Turns off fixes for specific games. For testing. |

### Direct3D 11 and older (DXVK)

| Variable | Values | What it does |
|---|---|---|
| `DXVK_HUD` | `1`, `full`, or a list such as `fps,devinfo,frametimes` | Shows DXVK's own HUD. |
| `DXVK_CONFIG` | Options, with `;` between them | Sets any option from [`dxvk.conf`](https://github.com/metalsharp/MetalVulkan/blob/main/dxvk/dxvk.conf). |
| `DXVK_ENABLE_NVAPI` | `1` on | Does not hide an NVIDIA GPU from the game. |
| `DXVK_SHADER_CACHE` | `0` off, default on | Keeps shaders on disk. Turn it off only to test. |
| `DXVK_PIPELINE_REPLAY` | `0` off, default on | Builds the shaders of earlier sessions again in the background. |
| `DXVK_LOG_LEVEL` | `none`, `error`, `warn`, `info`, `debug`, `trace` | How much DXVK logs. |

To limit the frame rate, in a settings file:

```text
DXVK_CONFIG=dxvk.maxFrameRate = 60
```

Below macOS 27, a Direct3D 9 game needs `d3d9.shaderModel = 3`. Keep it when you add your own option:

```text
DXVK_CONFIG=d3d9.shaderModel = 3; dxvk.maxFrameRate = 60
```

### MoltenVK

These work for both halves of the lane.

| Variable | Values | What it does |
|---|---|---|
| `MVK_CONFIG_ENABLE_EXPERIMENTAL_RAY_TRACING` | `1` on, `0` off | Ray tracing. |
| `METALSHARP_VULKAN_DLSS` | `1` on | DLSS Super Resolution and Ray Reconstruction on MetalFX for Vulkan programs, such as RTX Remix games. MetalSharp sets it for those. `METALSHARP_DLSS_SCALE` above sets their render scale too. |
| `MVK_CONFIG_MAXIMUM_PRESENT_FRAME_RATE` | A number | Shows at most this many frames a second. The result is the display's refresh rate divided by a whole number: on 120 Hz, `50` gives 40. |
| `MVK_CONFIG_MAX_VRAM_SIZE_MB` | Megabytes | The most video memory the game is told about, for games that pick settings the Mac cannot hold. |
| `MVK_CONFIG_MEMORY_BUDGET_FACTOR` | `0.25` to `1`, default `0.7` | The share of GPU memory the game is told it can use. |
| `MVK_CONFIG_CONSERVATIVE_RASTERIZATION` | `0` off, default on | `0` hides a slow, emulated feature. A game that requires feature level 12_1 will then not start. |
| `METALSHARP_MSC` | `0` off, `compute`, default on | Apple's Metal Shader Converter for Direct3D 12 shaders. `0` uses the older path, to test wrong graphics. |
| `METALSHARP_TRACE` | A list: `shader`, `present`, `memory`, `resource`, `sync`, `gpu`, `cpu`, `api`, `pass` or `all` | Writes logs for VKD3D-Proton and MoltenVK. Add `+heavy` to an item for more: `gpu+heavy`. |

The full list is in [MetalVulkan's runtime guide](https://github.com/metalsharp/MetalVulkan/blob/main/docs/runtime.md).

## D3DMetal

D3DMetal is Apple's. Use the [Metal HUD](#metal-hud) to check performance. `MULLION_`, `DXVK_` and `VKD3D_` variables do not change how it draws.

| Variable | Values | What it does |
|---|---|---|
| `METALSHARP_PIPELINE_CACHE` | `0` off (default), `1`, `full`, `hack` | Selects one [cache mode](#pipeline-cache) for the game. |
| `METALSHARP_PIPELINE_CACHE_MAX_MB` | MiB | Limits each archive folder (default `10240`) or each native store in `hack` mode (default `8192`). |

### Pipeline cache

If the same stutter comes back at every launch, try classic pipeline archives first. Put these lines in [the game's settings file](#settings-for-one-game) and restart the game.

```ini
GRAPHICS_BACKEND=d3dmetal
METALSHARP_PIPELINE_CACHE=1
```

These experimental modes work in both native Wine apps with the cache library. They have no effect on other graphics lanes or with `-linuxhost`. The first run and the first start after an OS update can still take time. Set the switch to `0` or remove it to turn the feature off. Unrecognized values also leave it off.

#### Pipeline archives (`1` or `full`)

- On macOS 26 or later, `1` keeps classic Metal pipelines. `full` also keeps Metal 4 pipelines, which can make compiling slower. Go back to `1` if the game stalls. Both modes leave Metal's own shader budget unchanged.
- Wine saves pipelines after the game stops making them for about 10 seconds. Saved pipelines survive a crash or a forced quit.
- The limit applies to each folder under `$(getconf DARWIN_USER_CACHE_DIR)metalsharp-wine/pipelines/`. Wine separates games, GPUs, OS versions and D3DMetal builds. Classic mode excludes Metal 4 archives from its limit. Both modes leave at least 10 GB free on the disk.
- Look for `metalsharp: pipeline cache:` in Wine's output. Turning off the cache leaves the files in place.

#### Native shader budget (`hack`)

If a large game keeps evicting compiled shaders, change the switch to `METALSHARP_PIPELINE_CACHE=hack`. This raises Metal's own budget from 1 to 8 GiB per store and turns off both archive writers. Metal manages the files, cache keys, eviction and invalidation.

- The limit applies separately to the `functions` and `libraries` stores under `d3dm/<program>/shaders.cache/`. For example, `METALSHARP_PIPELINE_CACHE_MAX_MB=4096` requests 4 GiB for each matching store. Total disk use can exceed this setting. The archive modes' free-space reserve does not apply.
- Values above 8192 MiB are capped at 8192. Invalid sizes and values of 1024 MiB or less leave the budget unchanged. This mode does not resize `archiveUsage.db`.
- This uses a private CoreFSCache interface described by [PhantomBladeZeroMacShaderOpt](https://github.com/tlzxsun/PhantomBladeZeroMacShaderOpt). It only changes the recognized 1 GiB configuration on macOS 27.2 through 27.x. Other configurations pass through unchanged. OS updates may break compatibility.
- Look for `metalsharp: shader cache:` in Wine's output. An open result of `0` confirms that the store opened successfully. It does not measure cache hits.

The [source](../tools/d3dmetal-cache/pipeline_cache.mm) is adapted from [MacGameFix #393](https://github.com/MathiasKowoll/MacGameFix/pull/393), including [#392](https://github.com/MathiasKowoll/MacGameFix/pull/392), under GPL-3.0. [Building](BUILDING.md#testing-the-d3dmetal-pipeline-cache) has how to test it.

## OpenGL

OpenGL games use WineMetalGL on every lane.

| Variable | Values | What it does |
|---|---|---|
| `WINEMETALGL_MAX_FRAME_RATE` | A number, such as `60` or `59.94` | Frame rate limit, for games whose physics break at high frame rates. |
| `WINEMETALGL_UPSCALE` | `quality`, `balanced`, `performance`, `ultra`, a percentage such as `75%`, or `off` (default) | Renders fullscreen games smaller and scales them up with MetalFX. |
| `WINEMETALGL_METALFX` | `0` off, or a factor up to `4` | MetalFX scaling of the game's window. |
| `WINEMETALGL_EMULATE_MODES` | `0` off, default on | Emulates resolution changes, so the Mac's display does not switch. |
| `WINEMETALGL_FORCE_COMPAT_PROFILE` | `1` on, default off | Gives the game the compatibility profile when it asks for the core one. |
| `WINEMETALGL_SAFE_MATH` | `1` safe, `0` fastest; unset is in between | How strict shader math is. Try `1` for wrong colors or lighting. It can be much slower. |
| `WINEMETALGL_EXTENSIONS_LENGTH` | Bytes; `0` is no limit | Shortens the extension list, for old games that crash at startup. Games that ask for OpenGL 1.x or 2.x already get `3900`. |
| `WINEMETALGL_VENDOR`, `WINEMETALGL_RENDERER` | Any text | The GPU vendor and name the game sees. |
| `WINEMETALGL_LOG` | `0` errors, `1` warnings, `2` information, `3` everything | How much WineMetalGL logs. |
| `WINEMETALGL_STATS` | `1` on | Logs timing for each frame. |
| `SharpGL_Switch` | `1` on | Uses Mesa's Zink (OpenGL on Vulkan) instead of WineMetalGL. |
| `OPENGL_BACKEND` | `wine` | Uses Wine's own OpenGL instead of WineMetalGL. |

The full list is in [WineMetalGL's environment table](https://github.com/metalsharp/WineMetalGL/blob/main/docs/building.md#environment).

## OpenCL

[MetalCL](https://github.com/metalsharp/MetalCL) (OpenCL 3.1 on Metal) is the default, for 64-bit and 32-bit programs. On macOS 15, where MetalCL has not been run, 64-bit programs get Wine's own OpenCL unless `OPENCL_BACKEND=metalcl` is set.

| Variable | Values | What it does |
|---|---|---|
| `OPENCL_BACKEND` | `wine` | Uses Wine's own OpenCL, which is Apple's OpenCL 1.2, instead of MetalCL. 64-bit programs only. |
| `OPENCL_BACKEND` | `metalcl` | Uses MetalCL where it is not the default: 64-bit programs on macOS 15. |

## Metal Reflex

Frame pacing in the way of NVIDIA Reflex, done on Metal: for Vulkan (MoltenVK's `VK_NV_low_latency2`, which DXVK and VKD3D-Proton use) and for Mullion (NVAPI's Reflex calls in Direct3D 11 and 12). A game that has a Reflex setting uses it by itself; the variables force it for games that have none.

| Variable | Values | What it does |
|---|---|---|
| `METALSHARP_REFLEX` | `1`, `2`, `off` | `1` paces every frame for low latency, `2` adds boost, `off` turns Metal Reflex off for games that ask for it. |
| `METALSHARP_REFLEX_FPS` | a number | A frame rate limit kept by Metal Reflex. |

## MetalVR

VR games render with [Mullion](#mullion), so its variables work here too. Setting up a headset is done in the MetalSharp app.

| Variable | Values | What it does |
|---|---|---|
| `METALVR_HEADSET_WAIT` | Seconds | Waits this long for a headset before telling the game there is none. |
| `METALVR_METALFX_SPATIAL` | A factor such as `1.5`, at most `4`; `on`; `0` off | Renders each eye smaller and scales it up with MetalFX. |
| `METALVR_INTERACTION_PROFILE` | A path such as `/interaction_profiles/htc/vive_controller` | The controller layout to prefer, when a game has several. |
| `METALVR_LOG` | `1` on | Logs the VR runtime's messages. |

## FEX

FEX runs x86 code in the arm64 app. The x86_64 app uses Rosetta instead, and ignores these.

MetalSharp Wine already sets the best-tested values. Change them only for a game that has a problem.

| Variable | Values | Default | What it does |
|---|---|---|---|
| `FEX_TSOENABLED` | `1` on, `0` off | `1` | Keeps memory operations in the order x86 promises. `0` can be faster, but many games hang or crash without it. |
| `FEX_VECTORTSOENABLED` | `1` on, `0` off | `0` | Does the same for vector operations. Try `1` for random crashes. Slower. |
| `FEX_MEMCPYSETTSOENABLED` | `1` on, `0` off | `0` | Does the same for `REP MOVS` and `REP STOS` memory copies. Slower. |
| `FEX_HALFBARRIERTSOENABLED` | `1` on, `0` off | `1` | Uses a faster method for unaligned memory. Try `0` for random crashes. |
| `FEX_X87REDUCEDPRECISION` | `1` on, `0` off | `1` in 32-bit programs, `0` in 64-bit ones | Runs old x87 math in 64-bit precision. `0` is exact and much slower. |
| `FEX_MULTIBLOCK` | `1` on, `0` off | `1` | Compiles larger pieces of code at once. `0` can shorten compile stutter, but lowers speed. |
| `FEX_MAXINST` | A number | `5000` | The most instructions compiled as one block. |
| `FEX_SMCCHECKS` | `none`, `mtrack`, `full` | `mtrack` | How FEX notices code that changes itself. `full` is the safest and very slow. |
| `FEX_HOSTFEATURES` | `disableavx`, and other `enable…` or `disable…` names | Detected | Hides or shows a CPU feature. `disableavx` hides AVX from the game. |
| `FEX_JITFEATURES` | `enablex87fip` | None | Keeps the address of the last x87 instruction, which some copy protection reads (SecuROM). Slower in old games. Set for Split/Second. |
| `FEX_HIDEHYPERVISORBIT` | `1` on, `0` off | `1` | Hides that the game runs under an emulator. |
| `FEX_SILENTLOG` | `1` silent, `0` logs | `1` | `0` prints FEX's messages. |

- The three `TSO` variables after `FEX_TSOENABLED` do nothing when it is `0`.
- `FEX_DISABLEL2CACHE` and `FEX_DYNAMICL1CACHE` are both set to `0` by MetalSharp Wine for speed. `1` saves memory and can add stutter.
- `METALSHARP_CROSSARCHITECTURE=1` runs a 64-bit game in Apple's CrossArchitecture instead of FEX, on macOS 27 or later. The `FEX_` variables then do nothing for it.
- Every FEX option has a variable: `FEX_` and the option's name in capitals. They are listed in [FEX's options file](https://github.com/metalsharp/MetalSharp-Wine/blob/source/fex/FEXCore/Source/Interface/Config/Config.json.in).

## Metal HUD

| Variable | Values | What it does |
|---|---|---|
| `MTL_HUD_ENABLED` | `1` on, `0` off | Shows Apple's performance HUD over the game, on any lane. In the x86_64 app, 32-bit games on `vkd3d` and `dxvk` start without it. |
| `MTL_HUD_LOG_ENABLED` | `1` on | Also prints frame times each second. |

Its last line names what draws the game: Mullion, VKD3D-Proton, DXVK, D3DMetal or WineMetalGL. Use it to check that a game runs on the lane you chose.

## Logs

[Report a problem](REPORTING.md) says which log to make for each lane, and what to remove before you share one.

`WINEDEBUG` picks what Wine prints:

| Value | What it shows |
|---|---|
| `-all` | Nothing |
| `+seh` | Crashes |
| `+loaddll` | The DLLs a program loads |
| `+timestamp,+pid` | The time and the program on each line. Add them to others. |
| `+all` | Everything. Too slow to use for a game. |

### Log one game

A launcher hides what its games print. To log a game that a launcher starts, make a file named `trace` beside the game's settings file, with the channels on its first line. From the game's folder:

```bash
mkdir -p .metalsharp && echo "+seh,+loaddll" > .metalsharp/trace
```

The logs go in `.metalsharp/trace-logs`, one for each program. A line such as `limit=500` keeps each one under that many MB. Delete the `trace` file when you are done.
