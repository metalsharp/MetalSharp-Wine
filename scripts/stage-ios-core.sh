#!/bin/sh
# Stages the core for iOS: libwinemetalgl.dylib for arm64 devices and for the
# arm64 simulator, with the driver ABI header (docs/release.md). For a Wine
# that runs inside an iOS app; the app embeds the library and signs it.
#
# Needs an Xcode whose iOS SDK is at least the deployment target in
# CMakeLists.txt.
#
#   scripts/stage-ios-core.sh /absolute/path/to/output
set -eu

if test "$#" -ne 1; then
    printf '%s\n' "usage: $0 /absolute/path/to/output" >&2
    exit 2
fi
project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
output=$1

if test "$output" = /; then
    printf '%s\n' 'refusing to stage over /' >&2
    exit 1
fi
if test -e "$output"; then
    printf 'output already exists; refusing to replace it: %s\n' "$output" >&2
    exit 1
fi

target=$(sed -n 's/^ *set(CMAKE_OSX_DEPLOYMENT_TARGET "\([0-9.]*\)" CACHE STRING "Minimum iOS deployment target").*/\1/p' \
    "$project_root/CMakeLists.txt")
test -n "$target" || { printf '%s\n' 'no iOS deployment target in CMakeLists.txt' >&2; exit 1; }

# sdk (iphoneos, iphonesimulator) and the platform its LC_BUILD_VERSION names.
build_core() {
    sdk=$1
    platform=$2
    build="$project_root/build/$sdk-release"
    core="$build/libwinemetalgl.dylib"

    cmake -S "$project_root" -B "$build" -G Ninja -DCMAKE_SYSTEM_NAME=iOS -DCMAKE_OSX_SYSROOT="$sdk" \
        -DCMAKE_BUILD_TYPE=Release -DWMGL_IOS_TESTS=OFF >/dev/null
    cmake --build "$build" --target winemetalgl_core >/dev/null

    test "$(lipo -archs "$core")" = arm64 || { printf 'not an arm64 core: %s\n' "$core" >&2; exit 1; }
    found=$(xcrun vtool -show-build "$core" | awk '$1 == "platform" {print $2; exit}')
    test "$found" = "$platform" || { printf 'built for %s, not %s: %s\n' "$found" "$platform" "$core" >&2; exit 1; }
    minos=$(xcrun vtool -show-build "$core" | awk '$1 == "minos" {print $2; exit}')
    test "$minos" = "$target" || { printf 'unexpected deployment target %s: %s\n' "$minos" "$core" >&2; exit 1; }
    if otool -L "$core" | grep -q -e OpenGL.framework -e OpenGLES.framework; then
        printf 'the core links Apple OpenGL: %s\n' "$core" >&2
        exit 1
    fi
    if nm -gU "$core" | awk '{print $3}' | grep -v '^_wmgl_' | grep -q .; then
        printf 'the core exports symbols outside the driver ABI: %s\n' "$core" >&2
        exit 1
    fi

    mkdir -p "$output/lib/$sdk"
    cp "$core" "$output/lib/$sdk/libwinemetalgl.dylib"
    # Ad hoc: a Developer ID signature means nothing on iOS, and the app that
    # embeds the library signs it again with its own identity.
    codesign --force --sign - "$output/lib/$sdk/libwinemetalgl.dylib"
    codesign --verify "$output/lib/$sdk/libwinemetalgl.dylib"
}

build_core iphoneos IOS
build_core iphonesimulator IOSSIMULATOR

mkdir -p "$output/include/winemetalgl" "$output/docs"
cp "$project_root/include/winemetalgl/driver.h" "$output/include/winemetalgl/driver.h"
cp "$project_root/README.md" "$output/README.md"
# LGPL-3.0-or-later: LICENSE, the GPL-3.0 it builds on and the third-party licenses.
cp "$project_root/LICENSE" "$output/LICENSE"
cp -R "$project_root/LICENSES" "$output/LICENSES"
cp "$project_root/docs/unsupported.md" "$project_root/docs/building.md" "$project_root/docs/release.md" "$output/docs/"
cat > "$output/IOS.txt" <<TXT
WineMetalGL core for iOS $target or later, arm64.

lib/iphoneos/libwinemetalgl.dylib          for devices
lib/iphonesimulator/libwinemetalgl.dylib   for the simulator on Apple silicon

Each implements the driver ABI in include/winemetalgl/driver.h. There is no
Wine module here: the app that carries a Wine loads the library itself. Embed
the library for the platform you build for and sign it with the app; it is
signed ad hoc here. Under the LGPL the app must let its user replace the
library (LICENSE).

On a GPU without BC texture compression (before the A17 Pro) S3TC, RGTC and
BPTC textures are converted on upload (docs/building.md,
WINEMETALGL_BC_TEXTURES). The simulator's Metal allows textures of 8192 at
most.

The simulator build has run DOOM (2016) under Wine. The device build has not
run on an iPhone or iPad yet, and the Khronos conformance suite has not been
run on either.
TXT

commit=$(git -C "$project_root" rev-parse HEAD)
if ! git -C "$project_root" diff --quiet HEAD; then commit="$commit (uncommitted changes)"; fi
printf 'WineMetalGL iOS core staged from %s\nCommit: %s\n' "$project_root" "$commit" > "$output/STAGED-FROM.txt"
(
    cd "$output"
    find . -type f ! -name SHA256SUMS -print | sort | while IFS= read -r file; do
        shasum -a 256 "$file"
    done > SHA256SUMS
    shasum -a 256 -c SHA256SUMS >/dev/null
)
printf '%s\n' 'WINEMETALGL_IOS_CORE_STAGED' "stage=$output"
