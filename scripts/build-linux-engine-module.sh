#!/bin/sh
# Builds WineMetalGL for MetalSharp's Linux engine (src/wine/bridge): winemetalgl.so for the x86-64 Linux Wine the
# engine runs, which reaches the core through fexdarwin's thunks, and libwinemetalgl_bridge.dylib, the arm64 macOS
# plugin fexdarwin-run loads (FEXDARWIN_THUNKS) to run the core, libwinemetalgl.dylib (arm64), in the game's process.
# The PE side (winemetalgl.dll, opengl32.dll) is build-wine-module.sh's.
#
#   scripts/build-linux-engine-module.sh WINE_SOURCE FEXDARWIN_INCLUDE WSD_INCLUDE [OUTDIR]
#
# WINE_SOURCE is the Linux engine's Wine source tree (its include directory), FEXDARWIN_INCLUDE the folder of
# fexdarwin_thunks.h (voile-lkd's fexdarwin/include) and WSD_INCLUDE the folder of wsd_protocol.h (voile-lkd's wsd).
# NTDLL_DIR (environment) is the folder of the Linux Wine's ntdll.so, which winemetalgl.so links against as Wine's own
# unix libraries do (default: WINE_SOURCE/../build/dlls/ntdll). Needs zig (for x86_64-linux-gnu) and Apple's clang.
set -eu

ROOT=$(cd "$(dirname "$0")/.." && pwd)
WINE=${1:?usage: build-linux-engine-module.sh WINE_SOURCE FEXDARWIN_INCLUDE WSD_INCLUDE [OUTDIR]}
FEXDARWIN=${2:?missing FEXDARWIN_INCLUDE}
WSD=${3:?missing WSD_INCLUDE}
OUT=${4:-$ROOT/build/linux-engine-module}
NTDLL_DIR=${NTDLL_DIR:-$WINE/../build/dlls/ntdll}
test -f "$NTDLL_DIR/ntdll.so" || { echo "no ntdll.so in $NTDLL_DIR (set NTDLL_DIR)" >&2; exit 1; }
GEN=$OUT/gen
OBJ=$OUT/obj
ZIG=${ZIG:-zig}
mkdir -p "$GEN" "$OBJ" "$OUT/x86_64-unix" "$OUT/host"

python3 "$ROOT/tools/gen/wine_gen.py" --registry "$ROOT/third_party/khronos/gl.xml" \
    --extensions "$ROOT/tools/gen/extensions.txt" --out "$GEN" >/dev/null
python3 "$ROOT/tools/gen/thunk_gen.py" --registry "$ROOT/third_party/khronos/gl.xml" \
    --extensions "$ROOT/tools/gen/extensions.txt" --out "$GEN"

# ------------------------------------------------- guest: winemetalgl.so
CFLAGS="-target x86_64-linux-gnu.2.36 -O2 -fPIC -Wall -Wno-unused-function -DWINE_UNIX_LIB -D__WINESRC__ -D_WIN64 -DWMGL_BRIDGE -D_GNU_SOURCE"
INCS="-I$ROOT/src/wine/include -I$ROOT/src/wine/unix -I$ROOT/src/wine/bridge -I$GEN -I$WSD -I$WINE/include"
objs=
for src in "$ROOT"/src/wine/unix/*.c "$GEN/wine_gl_unix.gen.c" "$ROOT"/src/wine/bridge/guest.c \
    "$ROOT"/src/wine/bridge/window_wsd.c "$GEN/wine_gl_thunk_guest.gen.c"; do
    obj="$OBJ/$(basename "${src%.c}").o"
    # shellcheck disable=SC2086
    "$ZIG" cc $CFLAGS $INCS -c "$src" -o "$obj"
    objs="$objs $obj"
done
# From ntdll.so's folder, named as Wine's unix libraries name it: their NEEDED entry is "ntdll.so".
# shellcheck disable=SC2086
(cd "$NTDLL_DIR" && "$ZIG" cc -target x86_64-linux-gnu.2.36 -shared -o "$OUT/x86_64-unix/winemetalgl.so" $objs ntdll.so -lm)

# ------------------------------------- host: libwinemetalgl_bridge.dylib
/usr/bin/clang -arch arm64 -mmacosx-version-min=15.0 -O2 -fPIC -Wall -Wno-unused-function -dynamiclib \
    -install_name @rpath/libwinemetalgl_bridge.dylib \
    -I"$ROOT/src/wine/include" -I"$ROOT/include" -I"$ROOT/src/wine/bridge" -I"$FEXDARWIN" -I"$GEN" \
    "$ROOT/src/wine/bridge/host.c" "$GEN/wine_gl_thunk_host.gen.c" -o "$OUT/host/libwinemetalgl_bridge.dylib"
echo "Built: $OUT/x86_64-unix/winemetalgl.so, $OUT/host/libwinemetalgl_bridge.dylib"
