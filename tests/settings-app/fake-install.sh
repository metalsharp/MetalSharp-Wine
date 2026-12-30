#!/bin/sh
# Stands in for install-crossover.sh BOTTLE [CROSSOVER] and install-wine-module.sh WINE [PREFIX]
# in update_tests.swift: like them, it puts the release's files into the prefix and sets
# opengl32=native, or, for a MetalSharp Wine (lib/winemetalgl), updates only that Wine.
set -eu
case "$0" in
*/install-crossover.sh) prefix=$1 ;;
*) prefix=${2:-}
    if test -d "$1/lib/winemetalgl"; then echo new > "$1/lib/winemetalgl/release"; exit 0; fi ;;
esac
test -n "$prefix" || exit 0
echo new > "$prefix/drive_c/windows/system32/winemetalgl.dll"
printf '[Software\\\\Wine\\\\DllOverrides] 1\n"opengl32"="native"\n' > "$prefix/user.reg"
