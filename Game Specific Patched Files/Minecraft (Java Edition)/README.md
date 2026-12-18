# Minecraft: Java Edition: native glue for WineMetalGL

Minecraft creates its window and OpenGL context through LWJGL, with SDL3 in
26.3 and later and with GLFW in 26.2 and earlier, and on macOS gets Apple's OpenGL
4.1. The glue in this folder runs it on WineMetalGL's arm64 core instead,
natively, without Wine. Minecraft then gets an OpenGL 4.6 core context.
Shader mods (Iris) and renderers (Sodium) load as usual, and so do
Iris's [shader packs](#shader-packs).

| File | What it is |
|---|---|
| `glue.m` | `SDL_GL_*` (SDL3, Minecraft 26.3 and later) on WineMetalGL: a `CAMetalLayer` on SDL's window, a WineMetalGL surface and contexts, swaps |
| `glue_glfw.m` | GLFW's context functions (Minecraft 26.2 and earlier) on WineMetalGL: windows created without a context (`GLFW_NO_API`), each given a `CAMetalLayer`, surface and context from the OpenGL hints |
| `ShaderOsAgent.java` | A Java agent: Iris tells shader packs `MC_OS_WINDOWS` instead of `MC_OS_MAC` ([Shader packs and macOS](#shader-packs-and-macos)), and [Distant Horizons](#distant-horizons) renders |
| `build-agent.sh` | Builds the agent's jar, `wmgl-shader-os.jar` |
| `install.sh` | Builds the glue, the GL stubs and the agent, and installs them with the core into one folder |

The GL stubs come from the OpenMW folder's `gen_stubs.py`. LWJGL is pointed
at the libraries with two JVM arguments, so the game, the launcher and the
Java runtime are not modified:

- 26.3 and later: `-Dorg.lwjgl.sdl.libname=…/libSDL3.dylib` loads the glue. It re-exports
  LWJGL's own SDL3, which it keeps as `libSDL3-real.dylib`, and overrides
  `SDL_GL_*`.
- 26.2 and earlier: `-Dorg.lwjgl.glfw.libname=…/libglfw.dylib` loads the GLFW glue
  instead. It re-exports LWJGL's own GLFW (`libglfw-real.dylib`) and
  overrides window creation, the context calls and swaps.
- `-Dorg.lwjgl.opengl.libname=…/libwmglhost.dylib` replaces
  `OpenGL.framework`: each `gl*` symbol jumps to the core's function.

The window library's argument must be the one the game loads: with the other,
or none, no glue makes a context, and the first `gl*` call says so on stderr
and aborts. Both arguments may be given together.

A third argument, `-javaagent:…/wmgl-shader-os.jar`, is for shader packs and
Distant Horizons: see [Shader packs and macOS](#shader-packs-and-macos) and
[Distant Horizons](#distant-horizons).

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
Minecraft generation. With a JDK (`JAVA_HOME`, or the one
`/usr/libexec/java_home` finds) it builds the shader agent too. The default path has no spaces, so the arguments need no quoting.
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

26 Iris shader packs load and render on WineMetalGL 4.6, from packs written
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
| RenderPearl | 2.7.2 | 120 (limit) | compute with 40 KB of shared memory; varyings packed by component |
| Nostalgia | 5.1 | 104 | |
| Solas | 3.9 | 90 | compute |
| Noble | 1.9.9 | 90 | compute, storage buffers |
| AstraLex | 93.0 | 87 | |
| Kappa | 5.3 | 71 | |
| Shrimple | 0.12 | 65 | tessellation and geometry shaders, compute |
| Arc | 0.15.2 | 57 | 21 samplers in two passes; compute, storage buffers, geometry shaders |
| Soft Voxels Lite | 2.0 | 50 | voxel path tracing: geometry shaders |
| Ebin Resurrected | 1.5.6 | 48 | 17 samplers in one pass; compute |
| Rethinking Voxels | r0.1-beta9 | 33 | voxel path tracing: geometry shaders, compute |

The voxel packs voxelize the world in a geometry shader and then trace it,
and Shrimple tessellates the terrain as well. Metal has no geometry shaders:
WineMetalGL runs one as a mesh function, the vertex stage with it. A
tessellation control shader runs as a kernel, the vertex stage with it, in
front of Metal's tessellator. Sodium draws the terrain as multi-draws of
about a thousand chunk sections a frame, which are drawn as one each.
Rethinking Voxels is limited by the GPU. The voxel packs also take the most
memory: about 11 GB for Soft Voxels Lite, 4 GB of it Minecraft's own heap.

Two of the packs ship GLSL that the specification does not allow and the
drivers they were written on let through. WineMetalGL compiles such a shader
without the text at fault, where leaving it out changes nothing the shader
does, and says so in the shader's log and its own
([`core/shader/tolerance.h`](../../src/core/shader/tolerance.h)):

- **Arc** reads uniforms it never declares (`moonPhase`, `lightPos`,
  `waterScatterColor`) in functions nothing calls: the functions `main()`
  cannot reach are left out. Its final pass gives `textureLodOffset` an
  offset that is a function's parameter, not a constant: the offset is
  applied to the coordinates instead.
- **RenderPearl** reaches the driver, through Iris 1.11.7, with
  `u_ModelViewMatrix` declared both in Iris's uniform block and again as a
  plain uniform: the second declaration is left out.

The frames were judged by eye, pack by pack, not against another driver:
Apple's OpenGL 4.1 cannot load most of these packs.

## Shader packs and macOS

Iris gives every shader pack one of `MC_OS_MAC`, `MC_OS_LINUX` and
`MC_OS_WINDOWS`, from the system Java reports. Packs take `MC_OS_MAC` to mean
Apple's OpenGL 4.1 and turn features off: Complementary's colored lighting
(Advanced Color Tracing) draws "Colored Lighting is not supported on Apple
devices" over the game instead. None of that holds on WineMetalGL's OpenGL
4.6.

`ShaderOsAgent.java` is a Java agent that rewrites that one constant in
Iris's `StandardMacros` as the class loads, so packs are told
`MC_OS_WINDOWS`. Java, LWJGL, Minecraft and its mods still see macOS. It
needs no mod and no mod loader's help. It is loaded with a third JVM argument, which
WineMetalGL Settings adds with the other two and `install.sh` prints:

```
-javaagent:…/wmgl-shader-os.jar
```

When it has changed Iris, Minecraft's log says so: `[WineMetalGL] Shader
packs are told MC_OS_WINDOWS, not MC_OS_MAC`. Leave the argument out to have
packs see macOS again. The jar is built by `build-agent.sh` (a JDK 9 or
later), and runs on Java 8 and later.

The [results above](#shader-packs) were recorded without the agent.

## Distant Horizons

Distant Horizons 3.4.1 renders with the same agent, which changes two
classes as they load:

- **Its OpenGL renderer** (seen on Minecraft 1.21.1) makes no shader for
  clouds and beacons on macOS, then uses it in the same frame. The exception
  turns all of its rendering off. `GlGenericObjectRenderer` compares the
  system with Windows instead, and makes the shader.
- **Minecraft 26.3** itself leaves `glReadBuffer(GL_NONE)` behind when it
  copies a depth texture, which Distant Horizons has it do. The next
  screenshot or world icon is then `GL_INVALID_OPERATION`, and the game ends
  with "Couldn't perform copyTobuffer for texture". The agent takes that
  call out; 26.4 no longer has it.

Tested with NeoForge 21.1.268 (Minecraft 1.21.1) and 26.3.0.119 (26.3), with
Sodium and Iris installed and no shader pack. In chat the mod recommends
another garbage collector than Java's default: add `-XX:+UseZGC` to the JVM
arguments (Java 21 also takes `-XX:+ZGenerational`).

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
