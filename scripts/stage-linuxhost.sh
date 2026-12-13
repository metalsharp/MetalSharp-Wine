#!/bin/bash
# Lay out wine -linuxhost's runtime in install/lib/linuxhost, which package.sh and sign-app.sh carry into the app as
# Contents/lib/linuxhost, from what the engine's build steps made (build-all.sh's linuxhost steps), then check it
# runs: an x86-64 program and Wine itself on the engine. After Zagrios/voile's build-linux.sh (build_stage).
#   engine/      fexdarwin-run, wsd, wsdctl, obelisk-input, run-with-timeout.sh (voile-lkd)
#   graphics/    Neptune's render server with Venus (bin/, libexec/), lib/ its libraries, libmullion-native.dylib and
#                libd3dmetal-native.dylib (for the D3DMetal the app has in share/metalsharp/runtime);
#                Venus finds the app's MoltenVK (Contents/lib/libMoltenVK.dylib) through VKR_VULKAN_LIBRARY
#   opengl/      libwinemetalgl_bridge.dylib, and libwinemetalgl.dylib: a link to the arm64 side's core
#                (lib/wine/aarch64-unix), which the bridge loads from its own folder
#   windows/     what the front end puts in a prefix: Neptune's d3d11, dxgi, d3d12; opengl/ WineMetalGL's opengl32
#                (x86-64, i386); dxvk/ and vkd3d-proton/, MetalVulkan's x86-64 and i386 builds
#   wine/        the Linux Wine, the guest's /opt/wine: a whole tree of its own (bin, lib/wine/{x86_64-unix,
#                x86_64-windows,i386-windows}, lib/vulkan, share/wine). Its share/wine/{mono,gecko,fonts} are empty:
#                the guest sees the arm64 side's (Contents/share/wine) there. share/steambridge/steambridge.exe is
#                the Steam bridge (tools/steambridge), which the arm64 side's Wine runs too
#   root.tar.xz  the Debian root, the guest's /, which the front end unpacks once into ~/.metalsharp (root.sha256),
#                with macOS's own tar: xz, not zstd, which a Mac has no program for
#   guest/       steam-hostpid.so, for the Steam host
#   bin/         linuxhost (wine -linuxhost's front end) and launch.sh (a session)
#   licenses/    the license of each part, and NOTICE.md, which says whose work each part is (scripts/linux-engine)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
L="$ROOT/build/linux"
O="${LINUXHOST_STAGE:-$ROOT/install/lib/linuxhost}"
LKD="${LKD_SRC:-$ROOT/src/lkd}"
MINGW="${MINGW:-$(ls -d "$ROOT"/toolchain/llvm-mingw-*-ucrt-macos-universal 2>/dev/null | grep -v orig | tail -1)}"
fail() { echo "!! $*" >&2; exit 1; }
for f in "$ROOT/build/lkd/stage/engine/fexdarwin-run" "$L/stage/wine/bin/wine" "$L/neptune/graphics/bin/virgl_test_server" \
    "$L/venus/graphics/libexec/virgl_render_server" "$L/venus/vulkan/libvulkan_virtio.so" \
    "$L/mullion-native/libmullion-native.dylib" "$L/d3dmetal-native/libd3dmetal-native.dylib" "$L/winemetalgl/host/libwinemetalgl_bridge.dylib" \
    "$L/windows/dxvk/x86_64-windows/dxgi.dll" "$L/debian-root/root/usr/bin"; do
    [[ -e "$f" ]] || fail "$f is missing: run build-all.sh's linuxhost steps (build-all.sh --list)"
done
echo "==> wine -linuxhost runtime: $O"
[[ -d "$O" ]] && chmod -R u+w "$O"
rm -rf "$O"
mkdir -p "$O"

resign() { local b; for b in "$@"; do codesign --remove-signature "$b" 2>/dev/null || true; strip -S "$b"; codesign --force --sign - "$b"; done; }

ditto "$ROOT/build/lkd/stage/engine" "$O/engine"
ditto "$ROOT/build/lkd/stage/guest" "$O/guest"
resign "$O"/engine/fexdarwin-run "$O"/engine/wsd "$O"/engine/wsdctl "$O"/engine/obelisk-input

# Neptune's render server, its Venus build over it
ditto "$L/neptune/graphics" "$O/graphics"
ditto "$L/venus/graphics" "$O/graphics"
cp "$L/mullion-native/libmullion-native.dylib" "$L/d3dmetal-native/libd3dmetal-native.dylib" "$O/graphics/lib/"

mkdir -p "$O/opengl"
cp "$L/winemetalgl/host/libwinemetalgl_bridge.dylib" "$O/opengl/"
ln -s ../../wine/aarch64-unix/libwinemetalgl.dylib "$O/opengl/libwinemetalgl.dylib"

mkdir -p "$O/windows/opengl"
ditto "$L/neptune/windows" "$O/windows"
cp "$L/winemetalgl/x86_64-windows/opengl32.dll" "$O/windows/opengl/opengl32.dll"
cp "$L/winemetalgl/i386-windows/opengl32.dll" "$O/windows/opengl/opengl32-i386.dll"
ditto "$L/windows/dxvk" "$O/windows/dxvk"
ditto "$L/windows/vkd3d-proton" "$O/windows/vkd3d-proton"

# The Linux Wine, with Venus and WineMetalGL's guest side, its PE modules without debug information
ditto "$L/stage/wine" "$O/wine"
chmod -R u+w "$O/wine"
mkdir -p "$O/wine/lib/vulkan"
cp "$L/venus/vulkan/libvulkan_virtio.so" "$L/venus/vulkan/virtio_icd.x86_64.json" "$O/wine/lib/vulkan/"
cp "$L/winemetalgl/x86_64-unix/winemetalgl.so" "$O/wine/lib/wine/x86_64-unix/"
cp "$L/winemetalgl/x86_64-windows/winemetalgl.dll" "$O/wine/lib/wine/x86_64-windows/"
cp "$L/winemetalgl/i386-windows/winemetalgl.dll" "$O/wine/lib/wine/i386-windows/"
find "$O/wine/lib/wine/x86_64-windows" "$O/wine/lib/wine/i386-windows" -type f \( -name '*.dll' -o -name '*.exe' \
    -o -name '*.sys' -o -name '*.drv' -o -name '*.ocx' -o -name '*.cpl' -o -name '*.acm' -o -name '*.ax' \) \
    -exec "$MINGW/bin/llvm-strip" --strip-debug {} +
for shared in mono gecko fonts; do rm -rf "$O/wine/share/wine/$shared"; mkdir -p "$O/wine/share/wine/$shared"; done
rm -rf "$O/wine/share/man" "$O/wine/share/applications"
# the Steam bridge (tools/steambridge): one x86-64 program for both ends, the guest's /opt/wine/share/steambridge
[[ -x "$MINGW/bin/x86_64-w64-mingw32-clang" ]] || fail "llvm-mingw is missing: zsh scripts/fetch-toolchain.sh"
mkdir -p "$O/wine/share/steambridge"
"$MINGW/bin/x86_64-w64-mingw32-clang" -O2 -Wall -o "$O/wine/share/steambridge/steambridge.exe" \
    "$ROOT/tools/steambridge/steambridge.c" -lws2_32 -ladvapi32
"$MINGW/bin/llvm-strip" --strip-debug "$O/wine/share/steambridge/steambridge.exe"

# The Debian root, with voile-lkd's xdg-open, as one archive: the app seals one file instead of tens of thousands
work="$L/obj/root-stage"
rm -rf "$work"
cp -cR "$L/debian-root/root" "$work"
mkdir -p "$work/usr/bin"
cp "$LKD/guest/bin/xdg-open" "$work/usr/bin/"
echo "==> root.tar.xz"
rm -f "$O/root.tar.zst"   # what earlier builds staged
/usr/bin/tar -C "$work" --options 'xz:compression-level=9,xz:threads=0' -cJf "$O/root.tar.xz" .
shasum -a 256 "$O/root.tar.xz" | cut -d' ' -f1 > "$O/root.sha256"
rm -rf "$work"

mkdir -p "$O/bin"
cp "$ROOT/scripts/linux-engine/launch.sh" "$ROOT/scripts/linux-engine/linuxhost" "$O/bin/"
chmod 755 "$O"/bin/*
mkdir -p "$O/licenses"
cp "$L"/neptune/licenses/* "$L"/mullion-native/licenses/* "$L"/d3dmetal-native/licenses/* "$O/licenses/" 2>/dev/null || true
cp "$LKD/LICENSE" "$O/licenses/voile-lkd.txt"; cp "$LKD/NOTICE" "$O/licenses/voile-lkd-NOTICE.txt"
# Neptune's own license (its Mesa, virglrenderer and libepoxy come with build-neptune.sh's), the Linux Wine's, and the
# notice that says whose work each part is: most of the engine is Zagrios's, from Obelisk's projects
NEPTUNE="${NEPTUNE_SRC:-$ROOT/src/neptune}"
WINE_SRC="${WINE_LINUX_SRC:-$ROOT/src/wine}"
[[ -f "$NEPTUNE/LICENSE" ]] || fail "$NEPTUNE/LICENSE is missing: the runtime must carry Neptune's license"
cp "$NEPTUNE/LICENSE" "$O/licenses/neptune.txt"   # Zagrios's changes (GPL-3.0); Neptune itself is MIT:
cp "$ROOT/scripts/linux-engine/licenses/neptune-MIT.txt" "$O/licenses/neptune-MIT.txt"
[[ -f "$WINE_SRC/LICENSE" && -f "$WINE_SRC/COPYING.LIB" ]] || fail "$WINE_SRC has no LICENSE and COPYING.LIB"
cp "$WINE_SRC/LICENSE" "$O/licenses/wine.txt"; cp "$WINE_SRC/COPYING.LIB" "$O/licenses/wine-LGPL.txt"
cp "$ROOT/scripts/linux-engine/NOTICE.md" "$O/licenses/NOTICE.md"
cp "$LKD/fex/LICENSE" "$O/licenses/fex.txt"
[[ -f "$LKD/input/bin/SDL3-LICENSE.txt" ]] && cp "$LKD/input/bin/SDL3-LICENSE.txt" "$O/licenses/sdl3.txt"
[[ -f "$L/windows/dxvk/LICENSE" ]] && cp "$L/windows/dxvk/LICENSE" "$O/licenses/dxvk.txt"
[[ -f "$L/windows/vkd3d-proton/LICENSE" ]] && cp "$L/windows/vkd3d-proton/LICENSE" "$O/licenses/vkd3d-proton.txt"
{
    cat "$ROOT/build/lkd/stage/VERSION"
    cat "$O/wine/VERSION" "$L/neptune/VERSION" "$L/venus/VERSION" "$L/mullion-native/VERSION" "$L/d3dmetal-native/VERSION" "$L/winemetalgl/VERSION"
    cat "$L/windows/VERSION.metalvulkan"
} > "$O/VERSION"

# the engine runs an x86-64 program, and Wine starts on it (from the build's root, before it was packed)
echo "==> check"
t="$L/check"
rm -rf "$t"; mkdir -p "$t/home"
FEXDARWIN_LKD=1 FEXDARWIN_ROOT="$L/debian-root/root" FEXDARWIN_ROOT_RO=1 \
    "$O/engine/run-with-timeout.sh" 60 "$O/engine/fexdarwin-run" /bin/sh -c 'echo guest: $(uname -sm)' | grep -q "guest: Linux x86_64" ||
    fail "the engine doesn't run the root's /bin/sh"
FEXDARWIN_LKD=1 FEXDARWIN_ROOT="$L/debian-root/root" FEXDARWIN_ROOT_RO=1 FEXDARWIN_BIND="/opt/wine=$O/wine:ro;/home/user=$t/home" \
    "$O/engine/run-with-timeout.sh" 120 "$O/engine/fexdarwin-run" --env HOME=/home/user /opt/wine/bin/wine --version |
    tee "$t/wine-version.txt" | grep -q "^wine-" || fail "Wine doesn't start on the engine ($t/wine-version.txt)"
du -sh "$O" "$O"/* | sed 's#^#  #'
echo "wine -linuxhost: $O"
cat "$O/VERSION"
