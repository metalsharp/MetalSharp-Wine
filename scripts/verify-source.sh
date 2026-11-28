#!/bin/sh
set -eu

project_root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$project_root"

git diff --check
python3 -m json.tool docs/api-coverage.json >/dev/null
python3 -I scripts/docs/generate.py --check --check-provenance
if grep -i -n 'VKMT' scripts/build.sh scripts/stage-host-libs.sh scripts/stage-release.sh scripts/build-wine-module.sh scripts/install-wine-module.sh CMakeLists.txt || grep -R -i -n 'VKMT' tests; then
    printf '%s\n' 'standalone source contains VKMT-specific naming' >&2
    exit 1
fi

# No source may use Apple's OpenGL (the patches only carry Wine's own context lines).
# WineMetalGL Settings' OpenMW fix names OpenGL.framework only to replace it
# in OpenMW.app's load commands (src/settings-app/Arm64Fixes.swift).
if git grep -n -I -e 'OpenGL.framework' -e 'OpenGL/OpenGL.h' -e 'OpenGL/gl.h' -e 'CGLContextObj' -- src include tools tests CMakeLists.txt \
    ':!src/settings-app/Arm64Fixes.swift'; then
    printf '%s\n' 'source uses Apple OpenGL' >&2
    exit 1
fi

if test -f build/release/libwinemetalgl.dylib; then
    test "$(lipo -archs build/release/libwinemetalgl.dylib)" = x86_64
    test "$(otool -l build/release/libwinemetalgl.dylib | awk '/LC_BUILD_VERSION/{found=1} found && /minos/{print $2; exit}')" = 15.0
    if otool -L build/release/libwinemetalgl.dylib | grep -q OpenGL.framework; then
        printf '%s\n' 'libwinemetalgl.dylib links OpenGL.framework' >&2
        exit 1
    fi
fi

printf '%s\n' 'WINEMETALGL_SOURCE_AUDIT_OK'
