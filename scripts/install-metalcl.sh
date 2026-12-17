#!/bin/bash
# MetalCL (OpenCL 3.1 on Metal, scripts/stage-metalcl.sh) as a Wine's OpenCL: package.sh and package-x86_64.sh run
# this on the Wine they package, so every prefix has it with no setup.
#   install-metalcl.sh LIB PACKAGE LICENSES
# LIB is the Wine's lib folder, PACKAGE is deps/metalcl/arm64 or deps/metalcl/x86_64, and MetalCL's licenses go to
# LICENSES/metalcl. As with WineMetalGL's opengl32 (build-winemetalgl.sh):
#   LIB/wine/<pe>-windows/metalcl.dll       MetalCL's module, with its Unix side in LIB/wine/<host>-unix
#   LIB/wine/<pe>-windows/opencl.dll        its forwarder to metalcl.dll, as the builtin opencl
#   LIB/wine-opencl/<pe>-windows/opencl.dll Wine's own (its opencl.so stays), which ntdll loads for OPENCL_BACKEND=wine
# wine.inf registers metalcl.dll as an OpenCL driver, for programs that bring the Khronos loader.
set -euo pipefail
LIB=${1:?usage: install-metalcl.sh LIB PACKAGE LICENSES}
PACKAGE=${2:?usage: install-metalcl.sh LIB PACKAGE LICENSES}
LICENSES=${3:?usage: install-metalcl.sh LIB PACKAGE LICENSES}
fail() { echo "install-metalcl: $*" >&2; exit 1; }
if [ -d "$LIB/wine/x86_64-windows" ]; then pe=x86_64-windows unix=x86_64-unix module=$PACKAGE/wine-x86_64
else pe=aarch64-windows unix=aarch64-unix module=$PACKAGE/wine-arm64; fi
[ -f "$module/$pe/opencl.dll" ] || fail "no MetalCL in $PACKAGE: zsh scripts/stage-metalcl.sh"

forwards() { LC_ALL=C grep -aq 'metalcl\.cl' "$1"; }  # MetalCL's opencl.dll names metalcl.dll in its exports
for d in $pe i386-windows; do
  own=$LIB/wine-opencl/$d/opencl.dll
  mkdir -p "$LIB/wine-opencl/$d"
  [ -f "$LIB/wine/$d/opencl.dll" ] || fail "no Wine opencl.dll in $LIB/wine/$d"
  forwards "$LIB/wine/$d/opencl.dll" || mv -f "$LIB/wine/$d/opencl.dll" "$own"
  { [ -f "$own" ] && ! forwards "$own"; } || fail "$LIB/wine-opencl/$d has no Wine opencl.dll"
  cp "$module/$d/metalcl.dll" "$module/$d/opencl.dll" "$LIB/wine/$d/"
  # ntdll takes only modules with the Wine builtin signature from lib/wine
  python3 -I - "$LIB/wine/$d/opencl.dll" <<'PY'
import struct, sys
with open(sys.argv[1], "r+b") as f:
    header = f.read(64)
    assert header[:2] == b"MZ" and struct.unpack_from("<I", header, 60)[0] >= 96
    f.seek(64)
    f.write(b"Wine builtin DLL".ljust(32, b"\0"))
PY
done
for f in metalcl.so libMetalCL.dylib libMetalCLCompiler.dylib; do cp -p "$module/$unix/$f" "$LIB/wine/$unix/"; done
rm -rf "$LICENSES/metalcl"
mkdir -p "$LICENSES"
cp -R "$PACKAGE/LICENSES" "$LICENSES/metalcl"
cp "$PACKAGE/LICENSE" "$PACKAGE/VERSION" "$LICENSES/metalcl/"
echo "metalcl: the OpenCL of $LIB/wine ($(cat "$PACKAGE/VERSION"))"
