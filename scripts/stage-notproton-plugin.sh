#!/bin/sh
# Packs WineMetalGL's NotProton plugin (src/notproton) from the two Wine releases,
# which it does not build: the directories scripts/stage-release.sh and
# scripts/stage-release-arm64.sh stage, or the release archives unpacked.
#
#   scripts/stage-notproton-plugin.sh X86_64_RELEASE ARM64_RELEASE OUTPUT.tar.gz
#
# The archive unpacks into ~/Library/Application Support/notproton (docs/building.md):
#
# plugins/winemetalgl.conf   the rows on a game's Compatibility page
# variants/winemetalgl.conf  what NotProton adds to the Wine it runs the game with
# winemetalgl/LICENSE, LICENSES/
# winemetalgl/{arm64,x86_64}/
#   system32/, syswow64/     opengl32.dll, copied into the prefix while the game's switch is on
#   variant/                 winemetalgl.dll, winemetalgl.so, the core (and x87sidecar), for lib/wine
set -eu

if test "$#" -ne 3; then
    printf '%s\n' "usage: $0 X86_64_RELEASE ARM64_RELEASE OUTPUT.tar.gz" >&2
    exit 2
fi

project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
output=$3
if test -e "$output"; then
    printf 'output already exists; refusing to replace it: %s\n' "$output" >&2
    exit 1
fi
stage=$(mktemp -d "${TMPDIR:-/tmp}/winemetalgl-notproton.XXXXXX")
trap 'rm -rf "$stage"' EXIT

# add_release RELEASE NAME ARCH: a release's module/ as winemetalgl/NAME, ARCH its 64-bit
# directories' prefix.
add_release() {
    test -f "$1/module/$3-unix/winemetalgl.so" ||
        { printf 'not an %s release of WineMetalGL (no module/%s-unix/winemetalgl.so): %s\n' "$2" "$3" "$1" >&2; exit 1; }
    to="$stage/winemetalgl/$2"
    mkdir -p "$to/system32" "$to/syswow64" "$to/variant/$3-unix" "$to/variant/$3-windows" "$to/variant/i386-windows"
    cp "$1/module/$3-windows/opengl32.dll" "$to/system32/"
    cp "$1/module/i386-windows/opengl32.dll" "$to/syswow64/"
    cp "$1/module/$3-unix"/* "$to/variant/$3-unix/"
    cp "$1/module/$3-windows/winemetalgl.dll" "$to/variant/$3-windows/"
    cp "$1/module/i386-windows/winemetalgl.dll" "$to/variant/i386-windows/"
    test -f "$to/variant/$3-unix/libwinemetalgl.dylib" || { printf 'no core in %s\n' "$1" >&2; exit 1; }
    # NotProton signs again, ad hoc, what is not validly signed.
    for library in "$to/variant/$3-unix"/*; do
        codesign --verify "$library" 2>/dev/null || { printf 'not validly signed: %s\n' "$library" >&2; exit 1; }
    done
}
add_release "$1" x86_64 x86_64
add_release "$2" arm64 aarch64
# The x86_64 release's licenses, which include x87sidecar's.
cp "$1/LICENSE" "$stage/winemetalgl/LICENSE"
cp -R "$1/LICENSES" "$stage/winemetalgl/LICENSES"
mkdir "$stage/plugins" "$stage/variants"
cp "$project_root/src/notproton/plugin.conf" "$stage/plugins/winemetalgl.conf"
cp "$project_root/src/notproton/variants.conf" "$stage/variants/winemetalgl.conf"

# Each path the two files name is in the package.
sed -n 's|^[a-z0-9]* *= *Library/Application Support/notproton/||p' "$stage"/plugins/*.conf "$stage"/variants/*.conf > "$stage/paths"
test -s "$stage/paths" || { printf '%s\n' 'src/notproton names no paths' >&2; exit 1; }
while IFS= read -r path; do
    test -e "$stage/$path" || { printf 'src/notproton names a path the package lacks: %s\n' "$path" >&2; exit 1; }
done < "$stage/paths"
rm "$stage/paths"

# The .conf files last: an interrupted unpacking of a first install leaves no plugin
# without its modules.
COPYFILE_DISABLE=1 tar --no-xattrs --uid 0 --gid 0 --uname root --gname wheel -czf "$output" -C "$stage" \
    winemetalgl variants/winemetalgl.conf plugins/winemetalgl.conf
printf 'Packed the NotProton plugin: %s\n' "$output"
