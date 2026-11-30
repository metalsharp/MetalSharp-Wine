#!/bin/bash
# Build OpenGL for wine -linuxhost: WineMetalGL's Linux engine module (src/winemetalgl, its src/wine/bridge). The guest
# Wine's winemetalgl.so (x86-64 Linux) calls the core through fexdarwin's thunks; libwinemetalgl_bridge.dylib, the
# plugin fexdarwin-run loads (FEXDARWIN_THUNKS), runs the core the arm64 side already ships
# (lib/wine/aarch64-unix/libwinemetalgl.dylib, build-winemetalgl.sh) in the game's process. The bridge loads the core
# from its own folder, so the package puts it beside the core. The PE side (winemetalgl.dll, and opengl32.dll, which
# forwards to it) is x86-64 and i386.
#   build/linux/winemetalgl/x86_64-unix/winemetalgl.so
#   build/linux/winemetalgl/{x86_64,i386}-windows/{winemetalgl,opengl32}.dll
#   build/linux/winemetalgl/host/libwinemetalgl_bridge.dylib
# Runs after build-lkd.sh's checkout and build-wine-linuxhost.sh (winemetalgl.so links its ntdll.so).
#   WINEMETALGL_SRC=<dir>  another checkout of WineMetalGL (default src/winemetalgl)
#   LKD_SRC=<dir>          another checkout of voile-lkd (default src/lkd)
#   WINE_SRC=<dir>         another checkout of the Wine source, for its headers (default src/wine)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SOURCES="${WINEMETALGL_SRC:-$ROOT/src/winemetalgl}"
LKD="${LKD_SRC:-$ROOT/src/lkd}"
WINE="${WINE_SRC:-$ROOT/src/wine}"
LINUX="$ROOT/build/linux"
OUT="$LINUX/winemetalgl"
MINGW="${MINGW:-$(ls -d "$ROOT"/toolchain/llvm-mingw-*-ucrt-macos-universal 2>/dev/null | grep -v orig | tail -1)}"
fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$SOURCES/scripts/build-linux-engine-module.sh" ]] ||
    fail "$SOURCES has no Linux engine module (WineMetalGL's src/wine/bridge, metalsharp/WineMetalGL#108)"
[[ -f "$LKD/fexdarwin/include/fexdarwin_thunks.h" && -f "$LKD/wsd/wsd_protocol.h" ]] ||
    fail "no voile-lkd source in $LKD: zsh scripts/fetch-sources.sh, or set LKD_SRC"
NTDLL="$LINUX/stage/wine/lib/wine/x86_64-unix"
[[ -f "$NTDLL/ntdll.so" ]] || fail "the Linux Wine is missing: bash scripts/build-wine-linuxhost.sh"
command -v zig >/dev/null || fail "zig is needed: brew install zig"
export PATH="$MINGW/bin:$PATH" ZIG="${ZIG:-$LINUX/zig/zig}"
[[ -x "$ZIG" ]] || ZIG=zig
export ZIG_GLOBAL_CACHE_DIR="$LINUX/zig-cache" ZIG_LOCAL_CACHE_DIR="$LINUX/zig-cache-local"

echo "==> WineMetalGL for -linuxhost $(git -C "$SOURCES" rev-parse --short=12 HEAD)"
work="$LINUX/obj/winemetalgl"
rm -rf "$work" "$OUT"
sh "$SOURCES/scripts/build-wine-module.sh" "$WINE" "$work/pe" >/dev/null
NTDLL_DIR="$NTDLL" sh "$SOURCES/scripts/build-linux-engine-module.sh" "$WINE" "$LKD/fexdarwin/include" \
    "$LKD/wsd" "$work/engine"
mkdir -p "$OUT/x86_64-unix" "$OUT/x86_64-windows" "$OUT/i386-windows" "$OUT/host"
cp "$work/engine/x86_64-unix/winemetalgl.so" "$OUT/x86_64-unix/"
"$LINUX/tools/bin/x86_64-linux-gnu-strip" --strip-debug "$OUT/x86_64-unix/winemetalgl.so" 2>/dev/null || true
for arch in x86_64 i386; do
    cp "$work/pe/$arch-windows/winemetalgl.dll" "$work/pe/$arch-windows/opengl32.dll" "$OUT/$arch-windows/"
    "$MINGW/bin/llvm-strip" --strip-debug "$OUT/$arch-windows/"*.dll
done
cp "$work/engine/host/libwinemetalgl_bridge.dylib" "$OUT/host/"
strip -S "$OUT/host/libwinemetalgl_bridge.dylib"
codesign --force --sign - "$OUT/host/libwinemetalgl_bridge.dylib"
echo "WineMetalGL $(git -C "$SOURCES" rev-parse --short=12 HEAD)" > "$OUT/VERSION"
echo "WineMetalGL for -linuxhost: $OUT ($(cat "$OUT/VERSION"))"
