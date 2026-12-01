#!/bin/bash
# DXVK and VKD3D-Proton for wine -linuxhost: MetalVulkan's (src/metalvulkan), built as x86-64 and i386 PE, which the
# Linux engine's Wine loads (it cannot load the ARM64X builds the arm64 side ships). They draw through Venus
# (build-venus.sh) on the same MoltenVK. DXVK is DXVK 3.1 on MoltenVK (DXVK 2.x's geometry streams aren't in
# MoltenVK); VKD3D-Proton's d3d12.dll and d3d12core.dll use DXVK's dxgi.dll for their swap chains.
#   build/linux/windows/dxvk/{x86_64,i386}-windows      ddraw, d3d8, d3d9, d3d10core, d3d11, dxgi
#   build/linux/windows/vkd3d-proton/x86_64-windows    d3d12, d3d12core
# A launch copies the lane's DLLs into the prefix (the front end's GRAPHICS_BACKEND), so they carry no Wine builtin
# signature: Wine loads a DLL marked builtin only from its own folders.
#   METALVULKAN_SRC=<dir>  another checkout of MetalVulkan (default src/metalvulkan)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WS="${METALVULKAN_SRC:-$ROOT/src/metalvulkan}"
LINUX="$ROOT/build/linux"
OUT="$LINUX/windows"
MINGW="${MINGW:-$(ls -d "$ROOT"/toolchain/llvm-mingw-*-ucrt-macos-universal 2>/dev/null | grep -v orig | tail -1)}"
fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$WS/scripts/build-dxvk.sh" && -f "$WS/scripts/build-vkd3d-proton.sh" ]] ||
    fail "no MetalVulkan source in $WS: zsh scripts/fetch-sources.sh, or set METALVULKAN_SRC"
unset CFLAGS CXXFLAGS OBJCFLAGS LDFLAGS CPPFLAGS CC CXX OBJC

echo "==> DXVK and VKD3D-Proton, x86-64 and i386 (MetalVulkan $(git -C "$WS" rev-parse --short=10 HEAD))"
obj="$LINUX/obj"
LLVM_MINGW="$MINGW" nice -n 10 bash "$WS/scripts/build-dxvk.sh" x86_64 "$obj/dxvk-x86_64"
LLVM_MINGW="$MINGW" nice -n 10 bash "$WS/scripts/build-dxvk.sh" i386 "$obj/dxvk-i386"
LLVM_MINGW="$MINGW" nice -n 10 bash "$WS/scripts/build-vkd3d-proton.sh"

# Wine's builtin signature, "Wine builtin DLL" after the DOS header (offset 64): cleared when a build carries it
unbuiltin() {
    local f
    for f in "$@"; do
        [[ "$(dd if="$f" bs=1 skip=64 count=16 2>/dev/null)" == "Wine builtin DLL" ]] || continue
        dd if=/dev/zero of="$f" bs=1 seek=64 count=32 conv=notrunc 2>/dev/null
    done
}
rm -rf "$OUT/dxvk" "$OUT/vkd3d-proton"
for arch in x86_64 i386; do
    d="$OUT/dxvk/$arch-windows"
    mkdir -p "$d"
    cp "$obj/dxvk-$arch/$arch-windows"/*.dll "$d/"
    unbuiltin "$d"/*.dll
    "$MINGW/bin/llvm-strip" --strip-debug "$d"/*.dll
done
d="$OUT/vkd3d-proton/x86_64-windows"
mkdir -p "$d"
cp "$WS/artifacts/build/vkd3d-proton/x86_64-windows"/d3d12{,core}.dll "$d/"
unbuiltin "$d"/*.dll
"$MINGW/bin/llvm-strip" --strip-debug "$d"/*.dll
[[ -f "$WS/dxvk/LICENSE" ]] && cp "$WS/dxvk/LICENSE" "$OUT/dxvk/LICENSE"
[[ -f "$WS/sources/vkd3d-proton/LICENSE" ]] && cp "$WS/sources/vkd3d-proton/LICENSE" "$OUT/vkd3d-proton/LICENSE"
echo "MetalVulkan $(git -C "$WS" rev-parse --short=10 HEAD)" > "$OUT/VERSION.metalvulkan"
ls "$OUT"/dxvk/*/ "$OUT"/vkd3d-proton/*/
