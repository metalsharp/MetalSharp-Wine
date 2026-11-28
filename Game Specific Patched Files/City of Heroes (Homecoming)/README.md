# City of Heroes: bloom, depth of field, desaturation and shader quality

On WineMetalGL, City of Heroes (Homecoming's `cityofheroes.exe`, and clients
built from the same code, such as Crackton's `crackton.exe`) shows these
graphics options as N/A: Depth of Field, Bloom Effects, Bloom Amount,
Desaturation Effects and Shader Quality (issue #94).

The client grants bloom, tonemapping, depth of field and desaturation only to
GL vendors it knows: "NVIDIA Corporation" with NVIDIA's register combiner
extensions, or "ATI Technologies Inc." (`rdrInitExtensionsDirect` and the
feature checks that follow it). Any other vendor gets them only with its
`useARBassembly` setting, the path its developers left for other cards.
WineMetalGL's vendor is "WineMetalGL", so without the setting the features
are off and the options that depend on them read N/A. With it the client
reports:

```
Render features: WATER* BLOOM* TONEMAP* MULTITEX* MULTITEX_DUAL* HQBUMP* MULTITEX_HQBUMP* FPRENDER WATER_DEPTH* DOF* BUMPMAPS* BUMPMAPS_WORLD* DESATURATE* AMBIENT* CUBEMAP* SHADOWMAP* WATER_REFLECTIONS*
```

and the options can be set. WineMetalGL does not report another vendor
instead: the ATI path also turns on the client's Radeon-specific workarounds.

## The fix: `-useARBassembly 1` on the client's command line

WineMetalGL Settings applies it by itself where it finds Homecoming
(`bin\win64\live\cityofheroes.exe` under a game folder; Game Fixes → Wine
Fixes, on by default). It adds `-useARBassembly 1` to the Homecoming
launcher's **Extra launch parameters** of its live profile, which the launcher
passes on every Play: `profiles.live.launchargs` in
`settings\launcher\settings.json`, keeping parameters already there and a copy
of the file. The launcher writes that file as it quits, so the fix waits
while a Homecoming launcher runs.

By hand, in the Homecoming launcher: the profile's options, **Extra launch
parameters**, `-useARBassembly 1`.

Other clients take it the same way, on the command line of the game's
executable, for example:

```
crackton.exe -useARBassembly 1
```

The settings are read once, at start: restart the client after adding it.
