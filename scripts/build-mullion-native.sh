#!/bin/bash
# Build Mullion's native macOS build (libmullion-native.dylib: Direct3D 11, 12 and DXGI on Metal in a macOS process,
# with the embedder API of DXMT's native build: dxmt_event_*, shared textures, dxmt_open_existing_heap_from_fd), which
# Neptune's render server draws the Linux engine's Direct3D with. From src/mullion, or MULLION_NATIVE_SRC.
#   build/linux/mullion-native/libmullion-native.dylib
# Needs meson, ninja, Homebrew's llvm@23 and zstd, and Xcode's Metal toolchain.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SOURCES="${MULLION_NATIVE_SRC:-$ROOT/src/mullion}"
OBJECTS="$ROOT/build/linux/obj/mullion-native"
OUT="$ROOT/build/linux/mullion-native"
LLVM=/opt/homebrew/opt/llvm@23
fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$SOURCES/src/mullion-native/meson.build" ]] || fail "$SOURCES has no native build (src/mullion-native)"
[[ -f "$LLVM/lib/libLLVMCore.a" && -f /opt/homebrew/opt/zstd/lib/libzstd.a ]] || fail "LLVM 23 is missing: brew install llvm@23 zstd"
[[ -f "$SOURCES/include/native/directx/d3d11.h" ]] || git -C "$SOURCES" submodule update --init include/native/directx
# Mullion's Rust (src/mullion/rust): rustup installs cargo outside the build's PATH
[[ -x "$HOME/.cargo/bin/cargo" ]] && export PATH="$PATH:$HOME/.cargo/bin"
command -v cargo >/dev/null || fail "Mullion needs cargo (https://rustup.rs)"
export MACOSX_DEPLOYMENT_TARGET=15.0
echo "==> Mullion native $(git -C "$SOURCES" rev-parse --short=10 HEAD)"
[[ -f "$OBJECTS/build.ninja" ]] || meson setup "$OBJECTS" "$SOURCES" --buildtype=release -Dnative_llvm_path="$LLVM" \
    -Dwine_builtin_dll=false -Denable_d3d12=true
nice -n 10 ninja -C "$OBJECTS" -j4 src/mullion-native/libmullion-native.dylib
rm -rf "$OUT"
mkdir -p "$OUT/licenses"
cp "$OBJECTS/src/mullion-native/libmullion-native.dylib" "$OUT/"
install_name_tool -id @rpath/libmullion-native.dylib "$OUT/libmullion-native.dylib"
strip -S "$OUT/libmullion-native.dylib"
codesign --force --sign - "$OUT/libmullion-native.dylib"
# anything outside macOS would be missing on a player's Mac
if otool -L "$OUT/libmullion-native.dylib" | tail -n +2 | grep -vE '^[[:space:]]+(/System/Library/|/usr/lib/|@rpath/libmullion-native)'; then
    fail "libmullion-native.dylib links a library macOS doesn't have"
fi
for symbol in _D3D11CreateDevice _CreateDXGIFactory1 _D3D12CreateDevice _dxmt_event_create _dxmt_open_existing_heap_from_fd; do
    nm -gU "$OUT/libmullion-native.dylib" | grep -q " $symbol\$" || fail "libmullion-native.dylib doesn't export $symbol"
done
cp "$SOURCES/LICENSE" "$OUT/licenses/mullion.txt" 2>/dev/null || true
echo "Mullion $(git -C "$SOURCES" rev-parse --short=10 HEAD)" > "$OUT/VERSION"
echo "Mullion native: $OUT/libmullion-native.dylib ($(cat "$OUT/VERSION"))"
