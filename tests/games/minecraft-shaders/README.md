# Minecraft shader packs

`shaderpacks.py` runs Minecraft: Java Edition with one Iris shader pack at a
time on WineMetalGL's arm64 core, with nobody at the keyboard, and keeps what
each run shows: frames, frame times, Minecraft's log, the core's log and the
shaders Iris compiled. The results for the packs in `packs.txt` are in the
[Minecraft fix's README](../../../Game%20Specific%20Patched%20Files/Minecraft%20(Java%20Edition)/README.md#shader-packs).

It needs what the fix needs: the official launcher's Minecraft 26.3 with a
Fabric profile, Sodium and Iris in its `mods` folder and a world in its
`saves`, all started once from the launcher, and the glue installed
(`install.sh`, or WineMetalGL Settings). Nothing is written to the Minecraft
folder: the runs use a game folder of their own in the work folder, and the
game runs offline, which a single-player world allows.

```sh
work=/path/to/a/work/folder            # a few hundred megabytes
./shaderpacks.py --work "$work" setup --world "New World"
./shaderpacks.py --work "$work" fetch  # the packs of packs.txt, from Modrinth
./shaderpacks.py --work "$work" run complementary-reimagined.zip --tag a
./shaderpacks.py --work "$work" report a
./shaderpacks.py --work "$work" sheet "$work/sheet.png" complementary-reimagined-a
```

- **`setup`** copies the launcher's mods and options and one world. Every run
  starts from that copy, so each pack is seen at the same place and time of
  day.
- **`fetch`** downloads the latest release of each pack. The packs keep their
  own licenses; none is part of this repository.
- **`run`** starts the game in a 1280x720 window, straight into the world
  (`--quickPlaySingleplayer`) with the pack set in Iris's configuration,
  waits `--seconds` (75) and quits it. `--glue` picks another build of the
  glue and core, `--env` sets `WINEMETALGL_*` settings, and `none` runs
  without a pack.
- **`report`** prints one line per run of a tag: whether Minecraft used
  WineMetalGL, whether Iris kept the pack on (it turns shaders off when a
  program fails to compile or link), the median frame time of the run's
  second half, and the errors and warnings in the core's log.
- **`sheet`** puts the runs' frames side by side, three across.

A run's folder (`runs/<pack>-<tag>`) holds:

| File | What |
|---|---|
| `frame-N.png` | The last three saved frames (`WMGLHOST_DUMP`), at half size. The last may show the game saving as it quits |
| `frames.txt` | Each swap's time (`WMGLHOST_FRAMES`) |
| `latest.log` | Minecraft's log: the driver, the pack, Iris's compile errors |
| `winemetalgl.log` | The core's log, when it had anything to warn about |
| `patched/` | The shaders as Iris passed them to the driver |

A pack that looks wrong without an error in either log is easiest to
narrow down from a copy of it (an unpacked folder in `packs/`) whose final
pass draws the value in doubt over the frame.
