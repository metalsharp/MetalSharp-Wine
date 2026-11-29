#!/bin/bash
# Build Neptune (src/neptune: Zagrios/neptune, branch source/neptune), the Linux engine's Direct3D: its guest driver
# (d3d11.dll, dxgi.dll, d3d12.dll, x86-64 PE, built with llvm-mingw from Neptune's Mesa) and its render server for
# macOS arm64 (virgl_test_server, virgl_render_server, libvirglrenderer, libepoxy), which draws the guest's Direct3D
# with Mullion's native build (scripts/build-mullion-native.sh). After Zagrios/voile's build-linux.sh.
#   build/linux/neptune/windows   the DLLs a launch puts in the guest prefix (WINEDLLOVERRIDES=d3d11,dxgi,d3d12=n)
#   build/linux/neptune/graphics  bin/virgl_test_server, libexec/virgl_render_server, lib/, relinked through @rpath
# Needs meson, ninja and Python with Mako, PyYAML and packaging; build-server.sh downloads libepoxy 1.5.10 once.
#   NEPTUNE_SRC=<dir>  another checkout of the source (default src/neptune)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SOURCES="${NEPTUNE_SRC:-$ROOT/src/neptune}"
OUT="$ROOT/build/linux/neptune"
MINGW="${MINGW:-$(ls -d "$ROOT"/toolchain/llvm-mingw-*-ucrt-macos-universal 2>/dev/null | grep -v orig | tail -1)}"
export JOBS=4
fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$SOURCES/scripts/build-server.sh" ]] || fail "no Neptune source in $SOURCES: zsh scripts/fetch-sources.sh, or set NEPTUNE_SRC"
[[ -x "$MINGW/bin/x86_64-w64-mingw32-clang" ]] || fail "llvm-mingw is missing: zsh scripts/fetch-toolchain.sh"
# the host programs run on the macOS MetalSharp supports
export MACOSX_DEPLOYMENT_TARGET=15.0

echo "==> Neptune $(git -C "$SOURCES" rev-parse --short=12 HEAD)"
LLVM_MINGW="$MINGW" nice -n 10 "$SOURCES/scripts/build-client.sh"
nice -n 10 "$SOURCES/scripts/build-server.sh"

# the render server as its build installs it links its libraries by absolute path into its prefix: copy it and
# relink through @rpath, without debug information
prefix="$SOURCES/build/prefix"
rm -rf "$OUT"
mkdir -p "$OUT/windows" "$OUT/graphics/bin" "$OUT/graphics/libexec" "$OUT/graphics/lib" "$OUT/licenses"
cp "$SOURCES"/build/client/src/virtio/neptune/{d3d11,dxgi,d3d12}.dll "$OUT/windows/"
"$MINGW/bin/llvm-strip" --strip-debug "$OUT"/windows/*.dll
G="$OUT/graphics"
cp "$prefix/bin/virgl_test_server" "$G/bin/"
cp "$prefix/libexec/virgl_render_server" "$G/libexec/"
cp "$prefix/lib/libvirglrenderer.1.dylib" "$prefix/lib/libepoxy.0.dylib" "$G/lib/"
install_name_tool -id @rpath/libepoxy.0.dylib "$G/lib/libepoxy.0.dylib"
install_name_tool -id @rpath/libvirglrenderer.1.dylib -change "$prefix/lib/libepoxy.0.dylib" @rpath/libepoxy.0.dylib \
    -add_rpath @loader_path "$G/lib/libvirglrenderer.1.dylib"
install_name_tool -change "$prefix/lib/libvirglrenderer.1.dylib" @rpath/libvirglrenderer.1.dylib \
    -add_rpath @executable_path/../lib "$G/bin/virgl_test_server"
for binary in "$G"/libexec/virgl_render_server; do
    install_name_tool -change "$prefix/lib/libvirglrenderer.1.dylib" @rpath/libvirglrenderer.1.dylib \
        -change "$prefix/lib/libepoxy.0.dylib" @rpath/libepoxy.0.dylib "$binary" 2>/dev/null || true
    install_name_tool -add_rpath @executable_path/../lib "$binary" 2>/dev/null || true
done
for binary in "$G"/bin/* "$G"/libexec/* "$G"/lib/*; do
    codesign --remove-signature "$binary" 2>/dev/null || true
    strip -S "$binary"
    codesign --force --sign - "$binary"
done
! otool -L "$G"/bin/* "$G"/libexec/* "$G"/lib/* | grep -q "$prefix" || fail "a Neptune library still points into its build tree"
cp "$SOURCES/mesa/docs/license.rst" "$OUT/licenses/mesa.rst"
cp "$SOURCES/virglrenderer/COPYING" "$OUT/licenses/virglrenderer.txt"
cp "$SOURCES"/build/dl/libepoxy-1.5.10/COPYING "$OUT/licenses/libepoxy.txt"
echo "Neptune $(git -C "$SOURCES" rev-parse --short=12 HEAD)" > "$OUT/VERSION"
echo "Neptune: $OUT ($(cat "$OUT/VERSION"))"
