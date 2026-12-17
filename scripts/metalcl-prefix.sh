#!/bin/zsh
# Make MetalCL a prefix's OpenCL (or give it its Wine's own again with --off).
#   metalcl-prefix.sh WINE_ROOT PREFIX [--off]
# WINE_ROOT is dist/metalsharp-wine-<version>-arm64 or a MetalSharp Wine app's Contents, arm64 or x86_64 (it has
# lib/metalcl, from scripts/stage-metalcl.sh and package.sh or package-x86_64.sh). MetalCL's opencl.dll, which
# forwards every function to metalcl.dll, goes into System32 and SysWOW64 with the override opencl=native, and
# metalcl.dll is registered under HKLM\SOFTWARE\Khronos\OpenCL\Vendors for programs that bring the Khronos loader as
# their own OpenCL.dll. metalcl.dll is a builtin of the Wine, so a prefix follows the Wine it runs on. Programs then see
# OpenCL 3.1 on Metal instead of Wine's OpenCL, which passes Apple's OpenCL 1.2 through.
set -e
W=${1:?usage: metalcl-prefix.sh WINE_ROOT PREFIX [--off]}
P=${2:?usage: metalcl-prefix.sh WINE_ROOT PREFIX [--off]}
WINE=$W/bin/wine
[[ -x $WINE ]] || WINE=$W/MacOS/wine
PE=aarch64-windows
[[ -d $W/lib/wine/x86_64-windows ]] && PE=x86_64-windows
VENDORS='HKLM\SOFTWARE\Khronos\OpenCL\Vendors'
export WINEPREFIX=$P
export WINEDEBUG=${WINEDEBUG:--all}
S=$P/drive_c/windows
[[ -d $S ]] || { $WINE wineboot -i >/dev/null 2>&1; }
if [[ $3 == --off ]]; then
  $WINE reg delete 'HKCU\Software\Wine\DllOverrides' /v opencl /f >/dev/null 2>&1 || true
  for v in 64 32; do $WINE reg delete $VENDORS /v metalcl.dll /f /reg:$v >/dev/null 2>&1 || true; done
  cp $W/lib/wine/$PE/opencl.dll $S/system32/opencl.dll
  [[ -d $S/syswow64 ]] && cp $W/lib/wine/i386-windows/opencl.dll $S/syswow64/opencl.dll
  echo "Wine's OpenCL for $P"
  exit 0
fi
M=$W/lib/metalcl
[[ -f $M/$PE/opencl.dll && -f $W/lib/wine/$PE/metalcl.dll ]] || { echo >&2 "!! no MetalCL in $W: zsh scripts/stage-metalcl.sh, then package"; exit 1; }
cp $M/$PE/opencl.dll $S/system32/opencl.dll
cp $W/lib/wine/$PE/metalcl.dll $S/system32/metalcl.dll
if [[ -d $S/syswow64 ]]; then
  cp $M/i386-windows/opencl.dll $S/syswow64/opencl.dll
  cp $W/lib/wine/i386-windows/metalcl.dll $S/syswow64/metalcl.dll
fi
$WINE reg add 'HKCU\Software\Wine\DllOverrides' /v opencl /t REG_SZ /d native /f >/dev/null 2>&1
for v in 64 32; do $WINE reg add $VENDORS /v metalcl.dll /t REG_DWORD /d 0 /reg:$v /f >/dev/null 2>&1; done
echo "MetalCL on for $P"
