#!/bin/bash
# The licenses that no other packaging step stages, into an app's share/licenses: package.sh and package-x86_64.sh
# run this last. docs/LICENSES.md, the inventory of everything the apps carry, goes in as README.md.
#   stage-licenses.sh arm64|x86_64 LICENSES
# The texts are resources/licenses (the app payloads, which come as binaries, without theirs), and those of the
# sources that are linked into a part: SRC (src/) and DEPS (deps/src).
set -euo pipefail
ARCH=${1:?usage: stage-licenses.sh arm64|x86_64 LICENSES}
LIC=${2:?usage: stage-licenses.sh arm64|x86_64 LICENSES}
HERE=$(cd "$(dirname "$0")/.." && pwd)
SRC=${SRC:-$HERE/src}
DEPS=${DEPS:-$HERE/deps/src}
missing=0
put() {  # put NAME FILE [AS]: one license text, as LICENSES/NAME/AS
  if [ -f "$2" ]; then mkdir -p "$LIC/$1"; cp "$2" "$LIC/$1/${3:-$(basename "$2")}"
  else echo "stage-licenses: no license text for $1: $2" >&2; missing=$((missing + 1)); fi
}

mkdir -p "$LIC"
cp -R "$HERE/resources/licenses/." "$LIC/"
# its links are relative to docs/, so they become the repository's
REPO=https://github.com/metalsharp/MetalSharp-Wine/blob/main
sed -E -e '/^<img /d' -e "s#\]\(\.\./#]($REPO/#g" -e "s#\]\(([A-Z][A-Z0-9_-]*\.md)#]($REPO/docs/\1#g" "$HERE/docs/LICENSES.md" > "$LIC/README.md"

# metalvrd: ALVR's crates are in resources/licenses/metalvr (RUST-CRATES.txt), and OpenHMD's Rift driver is linked too
put metalvr "$SRC/metalvr/external/OpenHMD-rift/LICENSE" LICENSE.OpenHMD
# LLVM is linked into Mullion and MetalCL's compiler
put llvm "$(ls "$DEPS"/llvm23/llvm-project-*/llvm/LICENSE.TXT 2>/dev/null | tail -1)"

if [ "$ARCH" = arm64 ]; then
  # what FEX links into libarm64ecfex.dll and libwow64fex.dll
  for d in fmt rpmalloc tiny-json xxhash cephes unordered_dense; do put fex "$SRC/FEX/External/$d/LICENSE" "LICENSE.$d"; done
  put fex "$SRC/FEX/External/range-v3/LICENSE.txt" LICENSE.range-v3
  put fex "$SRC/FEX/External/vixl/LICENCE" LICENSE.vixl
  put fex "$SRC/FEX/External/jemalloc_glibc/COPYING" LICENSE.jemalloc
  put fex "$SRC/FEX/Source/Common/cpp-optparse/LICENSE" LICENSE.cpp-optparse
  put fex "$SRC/FEX/External/SoftFloat-3e/src/extF80_add.c" .softfloat     # its license is the head of each file
  if [ -f "$LIC/fex/.softfloat" ]; then
    awk '/^This C source file/ { on = 1 } index($0, "*/") { on = 0 } on' "$LIC/fex/.softfloat" > "$LIC/fex/LICENSE.softfloat"
    rm "$LIC/fex/.softfloat"
  fi
  # what WineMetalGL links
  for t in "$SRC"/winemetalgl/LICENSES/*.txt; do put winemetalgl/LICENSES "$t"; done
  put lsteamclient "$SRC/wine/dlls/lsteamclient/LICENSE"
fi

# a folder without a text says nothing: a component dropped out, or its source moved
find "$LIC" -name '._*' -delete
find "$LIC" -mindepth 1 -type d -empty -print -delete | sed 's/^/stage-licenses: empty, removed: /' >&2
echo "licenses: $(find "$LIC" -mindepth 1 -maxdepth 1 -type d | wc -l | tr -d ' ') components in $LIC"
[ "$missing" = 0 ] || echo "stage-licenses: $missing license texts missing: a release has to carry them" >&2
