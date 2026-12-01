# Minecraft: Java Edition: native glue for WineMetalGL

Minecraft creates its window and OpenGL context through LWJGL, with SDL3 in
26.x and with GLFW in 1.21.x and earlier, and on macOS gets Apple's OpenGL
4.1. The glue in this folder runs it on WineMetalGL's arm64 core instead,
natively, without Wine. Minecraft then gets an OpenGL 4.6 core context.
Shader mods (Iris) and renderers (Sodium) load as usual, and so do
Iris's [shader packs](#shader-packs).

| File | What it is |
|---|---|
| `glue.m` | `SDL_GL_*` (SDL3, Minecraft 26.x) on WineMetalGL: a `CAMetalLayer` on SDL's window, a WineMetalGL surface and contexts, swaps |
| `glue_glfw.m` | GLFW's context functions (Minecraft 1.21.x) on WineMetalGL: windows created without a context (`GLFW_NO_API`), each given a `CAMetalLayer`, surface and context from the OpenGL hints |
| `install.sh` | Builds the glue and the GL stubs, and installs them with the core into one folder |

The GL stubs come from the OpenMW folder's `gen_stubs.py`. LWJGL is pointed
at the libraries with two JVM arguments, so the game, the launcher and the
Java runtime are not modified:

- 26.x: `-Dorg.lwjgl.sdl.libname=…/libSDL3.dylib` loads the glue. It re-exports
  LWJGL's own SDL3, which it keeps as `libSDL3-real.dylib`, and overrides
  `SDL_GL_*`.
- 1.21.x: `-Dorg.lwjgl.glfw.libname=…/libglfw.dylib` loads the GLFW glue
  instead. It re-exports LWJGL's own GLFW (`libglfw-real.dylib`) and
  overrides window creation, the context calls and swaps.
- `-Dorg.lwjgl.opengl.libname=…/libwmglhost.dylib` replaces
  `OpenGL.framework`: each `gl*` symbol jumps to the core's function.

## Installing

WineMetalGL Settings installs it (Game Fixes → Arm64 Fixes → Minecraft): the
core and the prebuilt glue, and the JVM arguments in every Prism Launcher
instance, Minecraft Launcher installation and Modrinth App instance, which
it removes again when the fix is turned off. By hand:

```sh
brew install sdl3 glfw                              # headers only
scripts/stage-arm64-core.sh /tmp/wmgl-arm64        # builds build/arm64-release
"Game Specific Patched Files/Minecraft (Java Edition)/install.sh"
```

`install.sh` takes LWJGL's SDL3 and GLFW from the official launcher's,
Prism Launcher's or Modrinth App's libraries (each glue is built when its library and headers
are there), installs into `~/.local/share/winemetalgl/minecraft` (or the
folder given as its first argument), and prints the JVM arguments for each
Minecraft generation. The default path has no spaces, so the arguments need no quoting.
Run it again after rebuilding the core.

The Java runtime must load ad-hoc-signed libraries. Mojang's runtimes have
the `disable-library-validation` entitlement and work: Java 25
(`java-runtime-epsilon`, 26.x) and Java 21 (`java-runtime-delta`, 1.21.x),
which Prism Launcher downloads too. So does Azul Zulu, the Java Modrinth App
downloads.

### Prism Launcher

In the instance's **Settings → Java**, set the Java installation to Mojang's
runtime and add the two arguments to **JVM arguments**. Remove them to run
the same instance on Apple's OpenGL for comparison.

### Official launcher

In **Installations → (installation) → More options**, set **Java executable**
and add the two arguments to **JVM arguments**.

### Modrinth App

In the instance's **Settings → Java and memory**, turn on **Custom Java
arguments** and add the two arguments. Modrinth's own Java (Zulu) loads the
glue, so the Java installation can stay as it is. WineMetalGL Settings
writes them into Modrinth's `app.db` (`instance_launch_overrides`) while
Modrinth App is closed. Tested with Modrinth App 0.22.0, Minecraft 26.3,
Fabric, Sodium 0.9.3 and Iris 1.11.7: `4.6.0 WineMetalGL Core Profile`.

## Shader packs

24 Iris shader packs load and render on WineMetalGL 4.6, from packs written
for GLSL 1.20 to ones that need compute shaders, storage buffers, image
load/store, geometry and tessellation shaders. Each was run by
[`tests/games/minecraft-shaders`](../../tests/games/minecraft-shaders/README.md):
Minecraft 26.3 with Fabric 0.20.1, Sodium 0.9.3 and Iris 1.11.7 on an M6 with
16 GB (macOS 27.3), a 1280x720 window, render distance 12, the same frozen
lake at midday, vsync off and WineMetalGL's frame rate limit at 120. A pack
counts as working when Iris keeps it enabled (it turns shaders off when one
program fails to compile or link), the core logs no error, and the frame
looks right. Frame rates are medians of the second half of a 75 second run.

| Pack | Version | Frame rate | |
|---|---|---:|---|
| Complementary Reimagined | r5.10 | 120 (limit) | |
| Complementary Unbound | r5.10 | 120 (limit) | |
| BSL | 10.1.8 | 120 (limit) | GLSL 1.20 |
| Photon | 1.4 | 120 (limit) | 17 samplers in one pass; compute |
| Bliss | 2.1.2 | 120 (limit) | |
| Sildur's Vibrant | 2.02 | 120 (limit) | GLSL 1.20 |
| MakeUp Ultra Fast | 9.6b | 120 (limit) | |
| Mellow | 3.5 | 120 (limit) | |
| Super Duper Vanilla | 1.3.8 | 120 (limit) | |
| Insanity | 1.650 | 120 (limit) | |
| Miniature | 2.19 | 120 (limit) | |
| Pastel | 1.200 | 120 (limit) | |
| Lux | 1.3 | 120 (limit) | GLSL 1.20 |
| Vanilla Plus | 3.3 | 120 (limit) | |
| I Like Vanilla | 1.5.0b | 120 (limit) | |
| Nostalgia | 5.1 | 103 | |
| Solas | 3.9 | 90 | compute |
| Noble | 1.9.9 | 90 | compute, storage buffers |
| AstraLex | 93.0 | 87 | |
| Kappa | 5.3 | 71 | |
| Ebin Resurrected | 1.5.6 | 48 | 17 samplers in one pass; compute |
| Rethinking Voxels | r0.1-beta9 | 17 | voxel path tracing: geometry shaders, compute |
| Shrimple | 0.12 | 17 | tessellation and geometry shaders, compute |
| Soft Voxels Lite | 2.0 | 10 | voxel path tracing: geometry shaders |

The three voxel packs are limited by the GPU (the render thread waits for
it): they voxelize the world in a geometry shader, which Metal does not have
and WineMetalGL runs as compute passes, and then trace it. They also take
the most memory: about 11 GB for Soft Voxels Lite, 4 GB of it Minecraft's
own heap.

Two more packs were tried and do not load with Iris 1.11.7 on Minecraft
26.3, on any driver, because of the source Iris hands the driver. Khronos's
reference compiler (Homebrew's `glslangValidator`, apart from the one
WineMetalGL builds in) refuses the same shaders with the same errors:

- **Arc 0.15.2**: its `begin` compute shaders read `moonPhase` without
  declaring it (`'moonPhase' : undeclared identifier`), and with that
  declared by hand its `deferred5` pass reads an undeclared `lightPos`.
- **RenderPearl 2.7.2**: Iris renames the pack's `modelViewMatrix` to
  `u_ModelViewMatrix`, which Iris's own terrain block declares too
  (`'u_ModelViewMatrix' : redefinition`). The pack declares it together with
  other matrices (`uniform mat4 modelViewMatrix, projectionMatrix, ...;`);
  with it in a declaration of its own, which Iris removes, the pack loads
  and renders at the 120 fps limit with nothing in the core's log. Its
  compute shader, its varyings and one of its outputs needed fixes in
  WineMetalGL, which are in.

The frames were judged by eye, pack by pack, not against another driver:
Apple's OpenGL 4.1 cannot load most of these packs.

## Diagnostics

- `WMGLHOST_TRACE=1` logs the glue's `SDL_GL_*` calls.
- `WMGLHOST_DUMP=dir` saves the back buffer as `dir/frame-N.ppm` every
  `WMGLHOST_DUMP_EVERY` (300) frames.
- `WMGLHOST_FRAMES=file` writes each swap's time, in seconds, one line per
  frame: frame rates and frame-time percentiles for benchmarks.
- `WMGLHOST_SPIN=pixels` (GLFW glue) moves the cursor that many pixels right
  every frame: the camera turns at a steady rate, to reproduce artifacts that
  appear only in motion.
- `WMGLHOST_CORE=/path/to/libwinemetalgl.dylib` tries another core without
  reinstalling.
- The core's own log goes to `~/Library/Logs/WineMetalGL` (see
  [docs/logging.md](../../docs/logging.md)).
- Minecraft's log names the context: `Using graphics backend OpenGL, using
  drivers: 4.6.0 WineMetalGL Core Profile`.

## Performance

Minecraft 26.3 with Sodium 0.9.2 on an M4, 1708×960, one standing view,
vsync off and frame rate uncapped, the last 45 seconds after a warm-up
(`WMGLHOST_FRAMES`; Apple's OpenGL timed the same way by a pass-through
`SDL_GL_SwapWindow`):

| | Apple's OpenGL | WineMetalGL |
|---|---|---|
| Sodium | 153.5 fps | 388.2 fps |
| Sodium and Iris with BSL | 60.0 fps (held at 60), 1% low 49.9 | 82.1–84.4 fps, 1% low 47.7–53.9 |
