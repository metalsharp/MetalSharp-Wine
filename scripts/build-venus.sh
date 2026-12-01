#!/bin/bash
# Build Vulkan for the Linux engine: Venus, from src/neptune's virglrenderer and Mesa. The guest's Vulkan driver is
# Mesa's libvulkan_virtio.so (x86-64 Linux, built with zig cc against build-wine-linuxhost.sh's sysroot); it sends
# the guest's Vulkan calls to the render server, which runs them on MetalSharp's MoltenVK in a macOS process. The
# server built here is Neptune's (Direct3D through Mullion) with Venus added, so it replaces build-neptune.sh's.
#   build/linux/venus/graphics  bin/virgl_test_server, libexec/virgl_render_server, relinked through @rpath
#   build/linux/venus/vulkan    libvulkan_virtio.so and virtio_icd.x86_64.json (library_path: VENUS_ICD_DIR)
# Runs after build-wine-linuxhost.sh (its zig tools and sysroot) and build-neptune.sh (its libepoxy prefix).
#   NEPTUNE_SRC=<dir>    another checkout of Neptune (default src/neptune)
#   VENUS_ICD_DIR=<dir>  where the guest sees the driver (default /opt/wine/lib/vulkan: the package keeps it in the guest Wine)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SOURCES="${NEPTUNE_SRC:-$ROOT/src/neptune}"
LINUX="$ROOT/build/linux"
TOOLS="$LINUX/tools"
SYSROOT="$LINUX/sysroot"
OBJECTS="$LINUX/obj"
OUT="$LINUX/venus"
ICD_DIR="${VENUS_ICD_DIR:-/opt/wine/lib/vulkan}"
fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$SOURCES/virglrenderer/meson.build" && -f "$SOURCES/mesa/meson.build" ]] ||
    fail "no Neptune source in $SOURCES: zsh scripts/fetch-sources.sh, or set NEPTUNE_SRC"
[[ -x "$TOOLS/bin/x86_64-linux-gnu-gcc" && -f "$SYSROOT/usr/include/xf86drm.h" ]] ||
    fail "the Linux tools or sysroot are missing (or the sysroot has no libdrm): zsh scripts/build-wine-linuxhost.sh"
EPOXY="$SOURCES/build/prefix"
[[ -f "$EPOXY/lib/pkgconfig/epoxy.pc" ]] || fail "Neptune's libepoxy is missing: bash scripts/build-neptune.sh"
export MACOSX_DEPLOYMENT_TARGET=15.0
JOBS=4

# The render server, for macOS arm64
echo "==> Venus render server $(git -C "$SOURCES" rev-parse --short=12 HEAD)"
server="$OBJECTS/venus-server"
prefix="$OBJECTS/venus-server-prefix"
[[ -f "$server/build.ninja" ]] || meson setup "$server" "$SOURCES/virglrenderer" --buildtype=release \
    --prefix="$prefix" -Dpkg_config_path="$EPOXY/lib/pkgconfig" -Dneptune=true -Dvenus=true -Dvtest=true \
    -Drender-server-mode=process -Drender-server-worker=process -Dtests=false -Dcheck-gl-errors=false
nice -n 10 ninja -C "$server" -j"$JOBS"
rm -rf "$prefix"
meson install -C "$server" >/dev/null

# The guest driver: Mesa's Venus for x86-64 Linux. zig cc reads the file after a separate "-Wl,--version-script" as
# an input file, so the wrappers join the two.
echo "==> Venus guest driver (Mesa $(cat "$SOURCES/mesa/VERSION" 2>/dev/null))"
cross="$OBJECTS/venus-cross"
mkdir -p "$cross"
for tool in gcc:cc g++:cxx; do
    cat > "$cross/${tool#*:}-wrap.sh" <<EOF
#!/bin/bash
args=()
while [ \$# -gt 0 ]; do
  if [ "\$1" = "-Wl,--version-script" ] && [ \$# -gt 1 ]; then args+=("-Wl,--version-script=\$2"); shift 2; continue; fi
  args+=("\$1"); shift
done
exec "$TOOLS/bin/x86_64-linux-gnu-${tool%%:*}" "\${args[@]}"
EOF
    chmod +x "$cross/${tool#*:}-wrap.sh"
done
cat > "$cross/cross-linux.txt" <<EOF
[binaries]
c = '$cross/cc-wrap.sh'
cpp = '$cross/cxx-wrap.sh'
ar = '$TOOLS/bin/x86_64-linux-gnu-ar'
strip = '$TOOLS/bin/x86_64-linux-gnu-strip'
pkg-config = '$(command -v pkg-config)'

[host_machine]
system = 'linux'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'

[properties]
needs_exe_wrapper = true
sys_root = '$SYSROOT'
pkg_config_libdir = '$SYSROOT/usr/lib/x86_64-linux-gnu/pkgconfig'
EOF
guest="$OBJECTS/venus-guest"
export ZIG_GLOBAL_CACHE_DIR="$LINUX/zig-cache" ZIG_LOCAL_CACHE_DIR="$LINUX/zig-cache-local"
# no shader cache: Mesa's needs a compression library the root's build doesn't link
[[ -f "$guest/build.ninja" ]] || meson setup "$guest" "$SOURCES/mesa" --cross-file="$cross/cross-linux.txt" \
    -Dbuildtype=release -Db_lto=false -Dexpat=disabled -Dgallium-drivers= -Dglx=disabled -Dopengl=false -Dplatforms= \
    -Dvulkan-drivers=virtio -Dwrap_mode=nodownload -Dxmlconfig=disabled -Dzlib=disabled -Dzstd=disabled \
    -Dllvm=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dshader-cache=disabled
nice -n 10 ninja -C "$guest" -j"$JOBS" src/virtio/vulkan/libvulkan_virtio.so src/virtio/vulkan/virtio_icd.x86_64.json

rm -rf "$OUT"
G="$OUT/graphics"
mkdir -p "$G/bin" "$G/libexec" "$OUT/vulkan"
cp "$prefix/bin/virgl_test_server" "$G/bin/"
cp "$prefix/libexec/virgl_render_server" "$G/libexec/"
# the server's libraries are Neptune's (libvirglrenderer with Venus from this build, libepoxy from Neptune's)
mkdir -p "$G/lib"
cp "$prefix/lib/libvirglrenderer.1.dylib" "$G/lib/"
for binary in "$G"/bin/* "$G"/libexec/* "$G"/lib/*; do
    for dep in $(otool -L "$binary" | tail -n +2 | awk '{print $1}' | grep -E "^($prefix|$EPOXY)/lib/"); do
        install_name_tool -change "$dep" "@rpath/${dep##*/}" "$binary"
    done
    for rp in $(otool -l "$binary" | awk '/LC_RPATH/{getline; getline; print $2}'); do
        [[ $rp == /* ]] && install_name_tool -delete_rpath "$rp" "$binary"
    done
done
add_rpath() { otool -l "$2" | grep -q "path $1 " || install_name_tool -add_rpath "$1" "$2"; }
install_name_tool -id @rpath/libvirglrenderer.1.dylib "$G/lib/libvirglrenderer.1.dylib"
add_rpath @loader_path "$G/lib/libvirglrenderer.1.dylib"
add_rpath @executable_path/../lib "$G/bin/virgl_test_server"
add_rpath @executable_path/../lib "$G/libexec/virgl_render_server"
for binary in "$G"/bin/* "$G"/libexec/* "$G"/lib/*; do
    codesign --remove-signature "$binary" 2>/dev/null || true
    strip -S "$binary"
    codesign --force --sign - "$binary"
done
! otool -L "$G"/bin/* "$G"/libexec/* "$G"/lib/* | grep -qE "$prefix|$EPOXY" || fail "a Venus binary still points into a build tree"

cp "$guest/src/virtio/vulkan/libvulkan_virtio.so" "$OUT/vulkan/"
"$TOOLS/bin/x86_64-linux-gnu-strip" --strip-debug "$OUT/vulkan/libvulkan_virtio.so"
api="$(python3 -I -c 'import json,sys; print(json.load(open(sys.argv[1]))["ICD"]["api_version"])' \
    "$guest/src/virtio/vulkan/virtio_icd.x86_64.json")"
cat > "$OUT/vulkan/virtio_icd.x86_64.json" <<EOF
{
    "ICD": {
        "api_version": "$api",
        "library_arch": "64",
        "library_path": "$ICD_DIR/libvulkan_virtio.so"
    },
    "file_format_version": "1.0.1"
}
EOF
echo "Venus $(git -C "$SOURCES" rev-parse --short=12 HEAD), Vulkan $api" > "$OUT/VERSION"
echo "Venus: $OUT ($(cat "$OUT/VERSION"))"
