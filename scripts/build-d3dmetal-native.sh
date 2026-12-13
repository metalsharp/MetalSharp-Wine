#!/bin/bash
# Build d3dmetal-native (src/d3dmetal-native: UTM's utmapp/d3dmetal-native, branch source/d3dmetal-native) for arm64:
# Direct3D 11, 12 and DXGI of Apple's D3DMetal in a macOS process without Wine, which Neptune's render server draws the
# Linux engine's Direct3D with on the D3DMetal lane (GRAPHICS_BACKEND=d3dmetal). It opens the D3DMetal.framework the app
# carries (stage-d3dmetal.sh), as Apple signed it, by the path the engine names (D3DMETAL_FRAMEWORK_PATH).
#   build/linux/d3dmetal-native/libd3dmetal-native.dylib
# Needs meson and ninja; meson downloads directx-native, at the commit subprojects/directx-native.wrap names, once.
#   D3DMETAL_NATIVE_SRC=<dir>  another checkout of the source (default src/d3dmetal-native)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SOURCES="${D3DMETAL_NATIVE_SRC:-$ROOT/src/d3dmetal-native}"
OBJECTS="$ROOT/build/linux/obj/d3dmetal-native"
OUT="$ROOT/build/linux/d3dmetal-native"
fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$SOURCES/src/dmn_init.cpp" ]] || fail "no d3dmetal-native source in $SOURCES: zsh scripts/fetch-sources.sh"
export MACOSX_DEPLOYMENT_TARGET=15.0
echo "==> d3dmetal-native $(git -C "$SOURCES" rev-parse --short=10 HEAD)"
# no framework path of this Mac's in the library: the engine names it
[[ -f "$OBJECTS/build.ninja" ]] || meson setup "$OBJECTS" "$SOURCES" --buildtype=release -Dtests=disabled \
    -Ddev_framework_path=/none
nice -n 10 ninja -C "$OBJECTS" -j4 libd3dmetal-native.dylib
rm -rf "$OUT"
mkdir -p "$OUT/licenses"
cp "$OBJECTS/libd3dmetal-native.dylib" "$OUT/"
install_name_tool -id @rpath/libd3dmetal-native.dylib "$OUT/libd3dmetal-native.dylib"
strip -S "$OUT/libd3dmetal-native.dylib"
codesign --force --sign - "$OUT/libd3dmetal-native.dylib"
[[ "$(lipo -archs "$OUT/libd3dmetal-native.dylib")" == arm64 ]] || fail "libd3dmetal-native.dylib isn't arm64"
if otool -L "$OUT/libd3dmetal-native.dylib" | tail -n +2 | grep -vE '^[[:space:]]+(/System/Library/|/usr/lib/|@rpath/libd3dmetal-native)'; then
    fail "libd3dmetal-native.dylib links a library macOS doesn't have"
fi
for symbol in _D3D11CreateDevice _CreateDXGIFactory1 _D3D12CreateDevice _dmn_event_create _dmn_open_existing_heap_from_fd; do
    nm -gU "$OUT/libd3dmetal-native.dylib" | grep -q " $symbol\$" || fail "libd3dmetal-native.dylib doesn't export $symbol"
done
cp "$SOURCES/LICENSE" "$OUT/licenses/d3dmetal-native.txt"
cp "$SOURCES/subprojects/directx-native/LICENSE" "$OUT/licenses/directx-native.txt"
echo "d3dmetal-native $(git -C "$SOURCES" rev-parse --short=10 HEAD)" > "$OUT/VERSION"
echo "d3dmetal-native: $OUT/libd3dmetal-native.dylib ($(cat "$OUT/VERSION"))"
