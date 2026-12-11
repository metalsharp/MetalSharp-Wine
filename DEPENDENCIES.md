# Pinned dependencies

The package vendors the source required to build without fetching during
configuration:

| Component | Revision | Purpose |
| --- | --- | --- |
| SPIRV-Cross | `bccaa94db814af33d8ef05c153e7c34d8bd4d685` | SPIR-V to GLSL/MSL translation |
| glslang | `46ef757e048e760b46601e6e77ae0cb72c97bd2f` | GLSL parsing and SPIR-V generation |
| Reference tessellator (Microsoft, MIT; from Mesa) | Mesa `65c2dc5a634b6ee31979546ec5eb5212d6ffe721` | GL tessellation (`vendor/tessellator`) |

x87sidecar (athei, MIT; `LICENSES/x87sidecar-MIT.txt`), the native helper of
`WINEMETALGL_X87`, is not vendored: `scripts/build-x87sidecar.sh` (run by
`scripts/build-wine-module.sh`) fetches github.com/athei/x87sidecar at
`third_party/x87sidecar/REVISION` and applies
`third_party/x87sidecar/serve-pid.patch`, which adds `--serve-pid=<pid>`, a
cooperative attach to a process that is already running.

Local changes to vendored sources (each marked `WineMetalGL:` in the code):

- glslang `glslang/MachineIndependent/linkValidate.cpp`, `checkStageIO`: the
  Vulkan "every input has a matching output" check skips built-in blocks
  (`gl_PerVertex`) and redeclared built-in inputs (`gl_ClipDistance`), which
  GL provides implicitly, and inputs (and input blocks) the stage never
  reads, which GL does not require to be written.
- glslang `glslang/MachineIndependent/linkValidate.cpp`, `TBuiltInIdTraverser`:
  built-in blocks (`gl_PerVertex`) share one ID across the compilation units
  of a stage. A unit that redeclares a member (`invariant gl_Position;`, which
  wined3d puts in both objects of a vertex shader) holds its own copy of the
  block, and two units' copies became two `gl_PerVertex` outputs, which Metal
  rejects (two `[[position]]` outputs).
- glslang `glslang/MachineIndependent/linkValidate.cpp`, `addUsedLocation`:
  vertex shader inputs may alias locations under the relaxed Vulkan rules
  WineMetalGL's OpenGL code generation uses, as they may in OpenGL.
- glslang `glslang/MachineIndependent/linkValidate.cpp`,
  `computeTypeLocationSize` and `addUsedLocation`: 64-bit integer 3- and
  4-vectors take two locations, and their components count twice, as for
  `dvec3` and `dvec4` (GL_ARB_gpu_shader_int64).
- glslang `glslang/MachineIndependent/linkValidate.cpp`, `isIoResizeArray`:
  per-patch tessellation evaluation inputs (`patch in`) are not arrayed per
  vertex, so `patch` arrays match their control-stage outputs at link time.
- SPIRV-Cross `spirv_glsl.cpp`, `type_to_packed_alignment` and
  `type_to_packed_size`: std140 rounds a matrix column (or row) up to the
  alignment of a float vec4 (16 bytes), as GL 4.6 section 7.6.2.2 rule 4
  says, not of a vector of the matrix's component type; double matrices with
  two rows otherwise fail the layout check when geometry shaders are
  translated to GLSL. Float layouts are unchanged.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`, `fixOffset`: an
  atomic counter whose offset puts it past `gl_MaxAtomicCounterBufferSize` is
  a compile-time error, as GLSL 4.20 requires.
- glslang `glslang/MachineIndependent/Versions.{h,cpp}`: `GL_ARB_shader_subroutine`
  is a known extension (and predefined macro); WineMetalGL lowers subroutines
  before glslang parses a shader (`src/core/shader/subroutines.h`).
- glslang `glslang/MachineIndependent/{Versions.h,Versions.cpp,ParseHelper.cpp}`:
  `GL_ARB_arrays_of_arrays` is a known extension (and predefined macro) that
  allows arrays of arrays below GLSL 4.30.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`, `redeclareBuiltinBlock`:
  `gl_PerVertex` may be redeclared from GLSL 1.50, as desktop drivers allow,
  instead of only from 4.10 or with `GL_ARB_separate_shader_objects`.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`, `setLayoutQualifier`:
  `layout(binding)` is also accepted with `GL_ARB_shader_atomic_counters` or
  `GL_ARB_shader_storage_buffer_object`, which add it for atomic counters and
  storage blocks (Mesa accepts both).
- glslang `glslang/MachineIndependent/ParseHelper.cpp`,
  `vkRelaxedRemapUniformVariable`: an atomic counter without an offset takes
  its binding's default offset (`layout(binding = b, offset = o) uniform
  atomic_uint;`) under relaxed Vulkan rules too, as `fixOffset` gives it
  otherwise.
- glslang `glslang/MachineIndependent/ShaderLang.cpp`, `DeduceVersionProfile`:
  GLSL ES 3.00 shaders compile to SPIR-V under relaxed Vulkan rules (GL 4.3
  `GL_ARB_ES3_compatibility`), instead of requiring ES 3.10.
- SPIRV-Cross `spirv_msl.{hpp,cpp}`: an MSL option, `native_texture_atomics`,
  emits image atomics as MSL 3.1 texture atomics instead of emulating them
  through a buffer that aliases the texture.
- SPIRV-Cross `spirv_msl.cpp`, `OpImageWrite`: a write to a `read_write`
  texture is followed by `fence()`, so the invocation's later loads see it.
- SPIRV-Cross `spirv_msl.cpp`, `InterpolateAtOffset`: the GLSL offset is
  biased by 1/2 (upstream uses 7/16 for Intel GPUs), so on Apple GPUs an
  offset of `gl_SamplePosition - 0.5` interpolates exactly at the sample.
- glslang `glslang/MachineIndependent/Initialize.cpp`: the
  `GL_EXT_texture_shadow_lod` lookups with a bias (`texture` of
  `sampler2DArrayShadow` and `samplerCubeArrayShadow`, `textureOffset` of
  `sampler2DArrayShadow`) are declared for fragment shaders only, as every
  lookup with a bias is.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`: `textureOffset` of
  `sampler2DArrayShadow` without a bias is accepted before GLSL 4.30 when
  `GL_EXT_texture_shadow_lod` is enabled (the check allowed only the form
  with a bias).
- glslang `glslang/MachineIndependent/{Versions.h,Versions.cpp,Initialize.cpp}`:
  `GL_ARB_texture_query_levels` (`textureQueryLevels` from GLSL 1.30 with the
  extension, as before from 4.30 without).
- glslang `glslang/MachineIndependent/ParseHelper.cpp`, `invariantCheck`:
  desktop GLSL 4.20 and later accept `invariant` on inputs outside the vertex
  stage, as desktop drivers do; only ESSL 3.00 and later restrict it to
  outputs.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`, `layoutTypeCheck`:
  an image's `layout(binding)` is checked against `gl_MaxImageUnits` (the
  image units it names) instead of `gl_MaxCombinedTextureImageUnits`.
- glslang `glslang/MachineIndependent/linkValidate.cpp`, `finalCheck`: a
  std140/std430 block whose non-last member is an array sized only by its
  largest constant index gets its member offsets recomputed once that size is
  known (they were assigned when the block was declared).
- glslang `glslang/MachineIndependent/ParseHelper.cpp` and
  `localintermediate.h`, `vkRelaxedRemapUniformVariable`: every global
  uniform declared with `layout(location)` is recorded with the number of
  locations it spans (`getExplicitUniformLocations`), for the linker's GL 4.3
  uniform location assignment; the Vulkan rules drop the qualifier.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`,
  `vkRelaxedRemapUniformVariable`: an unsized uniform array (any dimension
  of an array of arrays) takes its sizes from its initializer before the
  Vulkan rules drop the initializer (the values are applied from the default
  block, `applyUniformInitializers`).
- SPIRV-Cross `spirv_glsl.cpp`, `bitcast_expression`, and `spirv_msl.cpp`,
  `emit_atomic_func_op`: atomic operands are read unpacked, so an element of a
  scalar array in a std140 block (padded to a vector) is passed as a scalar.
- SPIRV-Cross `spirv_msl.cpp`, `get_argument_address_space`: `coherent`
  storage no longer becomes `volatile` (only `volatile` does): Metal has no
  element access on volatile matrices, and MSL's barriers and atomics give
  GL's coherent visibility.
- SPIRV-Cross `spirv_msl.cpp`, `add_composite_variable_to_interface_block`:
  a one-dimensional array of matrices (`in mat2x3 d[2]`) is flattened into one
  input or output per column instead of being rejected.
- SPIRV-Cross `spirv_msl.cpp`, `emit_array_copy`: an array member of a struct
  in threadgroup memory is an `spvUnsafeArray`, so copies to and from it pass
  its `.elements`.
- SPIRV-Cross `spirv_glsl.{hpp,cpp}`, `replace_illegal_names`: the prefix for
  identifiers that clash with GLSL keywords and built-in functions is
  configurable (`illegal_name_prefix`); WineMetalGL uses its own escape prefix
  when it translates emulated stages back to GLSL, so a sampler named
  `texture` keeps its name.
- SPIRV-Cross `spirv_glsl.cpp`, `to_function_name` and `to_function_args`:
  GLSL has no `textureLod` for rectangle textures and their `texelFetch`
  takes no level, so a level-0 sample (glslang's `texture()` outside fragment
  shaders) is written as `texture()` and a fetch without a level, when
  geometry and tessellation control stages are translated back to GLSL.
- SPIRV-Cross `spirv_msl.cpp`, `get_reserved_keyword_set` and
  `replace_illegal_names`: the C++ keywords GLSL does not reserve (`new`,
  `delete`, `operator`, `explicit` and the rest) are reserved in MSL too, and
  function names are checked against the reserved keywords as well as the
  illegal function names, so a GLSL function named `vertex` or a variable
  named `new` (Minecraft's BSL shaders through Iris) is renamed instead of
  failing to compile.
- glslang `glslang/MachineIndependent/ParseHelper.cpp`,
  `handleFunctionDeclarator`: a desktop shader that redefines a built-in
  function is not held to the built-in's parameter precision. Under the
  Vulkan rules a desktop shader's parameters default to `highp` and a
  built-in's have none, so `float round(float)` in a `#version 330` shader
  (Miniature and Bliss shaders) was refused.
- SPIRV-Cross `spirv_msl.cpp`, `extract_global_variables_from_function`: an
  atomic operation on a global itself (`atomicAdd(count, 1)` on a compute
  shader's `shared int`) counts as a use of that global, so a function other
  than the entry point takes it as an argument (Rethinking Voxels).
- SPIRV-Cross `spirv_msl.cpp`, `replace_illegal_names`: more of the Metal
  Standard Library's function names that GLSL does not have are renamed when
  a shader uses them (`length_squared`, `distance_squared`, `log10`, `max3`
  and others): Photon's `length_squared(vec3)` and Noble's `log10(float)` were
  ambiguous with Metal's. So are the type names Metal reserves (`quad`,
  `llong`, `ullong`, `complex`, `imaginary`).
- SPIRV-Cross `spirv_msl.cpp`, `compile` and `type_to_glsl`: when a compute
  shader's shared variables would take more than Metal's 32768 bytes of
  threadgroup memory, its arrays of three-component vectors are declared
  packed (12 bytes an element, as GL counts them, instead of 16). Photon's
  `shared vec3 shared_memory[256][9]` is 27648 bytes in GL and was 36864 in
  MSL.
- SPIRV-Cross `spirv_msl.cpp`, `emit_glsl_op`: GLSL's `normalize()` becomes
  `wmgl_normalize()` (defined by `core/shader/border.cpp`), which returns
  zero for a zero vector where Metal's `fast::normalize` gives NaN.
- glslang `glslang/MachineIndependent/iomapper.cpp`,
  `TDefaultGlslIoResolver::reserverStorageSlot`: the members of an interface
  block that have locations of their own reserve them, as a variable with a
  location does, so a varying without a location in the same interface is
  given another (RenderPearl's blocks beside Iris's fog coordinate).
- SPIRV-Cross `spirv_msl.cpp`, `add_plain_member_variable_to_interface_block`:
  a block member with a location of its own keeps it instead of following
  the member before it, and the statements that copy a block's members from
  and to the stage structure name the block's variable as it is called when
  the function is written (a local of the same name in `main()` renames it
  after they are made).
- SPIRV-Cross `spirv_msl.cpp`, `add_interface_block`: a fragment output
  location that variables share by component, or that one variable writes
  from a component other than 0, is padded to the attachment's components as
  a plain output is (`pad_fragment_output_components`).
- glslang `glslang/MachineIndependent/Initialize.cpp`: `GL_ARB_derivative_control`
  functions (`dFdxFine`, `dFdyFine`, `fwidthFine`, `dFdxCoarse`, `dFdyCoarse`,
  `fwidthCoarse`) are declared in desktop fragment shaders before GLSL 4.00 as
  well (still requiring the extension below 4.50), matching `Versions.cpp`'s
  unconditional macro and desktop drivers that accept them in `#version 330`
  shaders.

The built dylib dynamically links only Apple system frameworks and libraries
(Metal, Foundation, QuartzCore, CoreFoundation, libc++, libSystem and
libobjc); it never links OpenGL.framework (`scripts/verify-source.sh` and CI
check this).

The Wine module (`src/wine`) builds against the headers of an unmodified
Wine 11.x (`scripts/build-wine-module.sh`); its PE side needs llvm-mingw.

Test tooling that is not vendored: the Khronos VK-GL-CTS (commit `1942832`,
built with `tests/cts/windows/build.sh` and `tests/cts/native/build.sh`),
MinGW-w64 for the Wine fixtures and demos, and apitrace for trace corpus
entries (`tests/games/README.md`).
