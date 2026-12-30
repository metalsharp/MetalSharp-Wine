#!/bin/zsh
# smoke-routes.sh <MetalSharp-Wine.app | MetalSharp-Wine-x86_64.app>
#
# What every game MetalSharp starts relies on, checked on the built app before it ships: for each graphics lane, a
# program whose folder has MetalSharp's .metalsharp/launch.env and ships DLSS (nvngx_dlss.dll) must
#   - get its launch.env (GRAPHICS_BACKEND, and MTL_HUD_ENABLED for the Metal HUD),
#   - be shown the NVIDIA GPU (an RTX 4080, vendor 10de), so games offer DLSS,
#   - load NVAPI (NvAPI_Initialize returns 0),
#   - and, on Mullion, run Mullion (its log, with NVIDIA's extension on),
# Direct3D 9 programs on the Mullion lane, 64-bit and 32-bit, must get Mullion's d3d9.dll, and Wine's with MULLION_D3D9=0;
# 64-bit and 32-bit programs must get MetalCL as their OpenCL, in a new prefix and as a game Steam starts, and
# OPENCL_BACKEND=wine must give a 64-bit one Wine's own. The lanes are checked
# both when Wine starts it and when another Windows program starts it (cmd.exe here, Steam for games). The x86_64
# app's lanes are Mullion, D3DMetal and VKD3D / DXVK, and so are the FEX app's where it carries D3DMetal (macOS 27
# and later, as MetalSharp offers it). There a program must also run in Apple's CrossArchitecture, the x86_64 emulator
# that comes with D3DMetal, when its launch.env has METALSHARP_CROSSARCHITECTURE=1, and draw on Mullion. Any failure stops the
# build: run by package.sh's callers (build-all.sh's smoke step) and package-x86_64.sh.
set -e
APP=${1:?usage: smoke-routes.sh <MetalSharp-Wine.app>}
APP=${APP:A}
S=${0:A:h}
ROOT=${S:h}
WINE=$APP/Contents/MacOS/wine
[[ -x $WINE ]] || { echo "smoke-routes: no $WINE" >&2; exit 1; }
BIN=$ROOT/tests/bin
if [[ ! -f $BIN/d3d11info-x86_64.exe || ! -f $BIN/nvapiprobe-x86_64.exe || ! -f $BIN/cpuident-x86_64.exe ||
      ! -f $BIN/clinfo-x86_64.exe || ! -f $BIN/clinfo-i686.exe || $BIN/clinfo-x86_64.exe -ot $ROOT/tests/src/clinfo.c ||
      $BIN/d3d11info-x86_64.exe -ot $ROOT/tests/src/d3d11info.c || $BIN/nvapiprobe-x86_64.exe -ot $ROOT/tests/src/nvapiprobe.c ]]; then
  zsh $S/build-tests.sh >/dev/null 2>&1 || { echo "smoke-routes: building tests/ failed (zsh scripts/build-tests.sh)" >&2; exit 1; }
fi
d3dmetal=($APP/Contents/share/metalsharp/runtime/d3dmetal-gptk4-beta*(N/))
if (( $#d3dmetal )) && [[ ${APP:t} == *x86_64* || $(sw_vers -productVersion) == (2[7-9]|[3-9]<->)* ]]; then
  lanes=(dxmt d3dmetal vkd3d)
else
  lanes=(dxmt vkd3d)
fi

WORK=$(mktemp -d "${TMPDIR:-/tmp}/smoke-routes.XXXXXX")
export WINEPREFIX=$WORK/prefix WINEDEBUG=-all
cleanup() { "$APP/Contents/MacOS/wineserver" -k 2>/dev/null || true; rm -rf "$WORK"; }
trap cleanup EXIT
[[ -x $APP/Contents/MacOS/wineserver ]] || cleanup() { rm -rf "$WORK"; }
echo "smoke-routes: ${APP:t} (${lanes[*]})"
timeout 600 $WINE wineboot -i >/dev/null 2>&1 || { echo "smoke-routes: wineboot failed" >&2; exit 1; }

failures=()
check() {  # <what> <file> <pattern>
  grep -a -q -E "$3" "$2" || failures+=("$1: expected /$3/ in ${2:t}")
}
for lane in $lanes; do
  dir=$WORK/$lane
  mkdir -p $dir/.metalsharp $dir/logs
  cp $BIN/d3d11info-x86_64.exe $BIN/nvapiprobe-x86_64.exe $dir/
  : > $dir/nvngx_dlss.dll  # a DLSS game: the scan goes by the file's name
  print -r -- "GRAPHICS_BACKEND=$lane
MS_GRAPHICS_BACKEND=$lane
METALSHARP_PIPELINE=$lane
MTL_HUD_ENABLED=1
MULLION_LOG_PATH=$dir/logs/" > $dir/.metalsharp/launch.env
  for how in direct child; do
    for probe in d3d11info nvapiprobe; do
      out=$dir/$probe-$how.txt
      rm -f $dir/.metalsharp/dlss
      if [[ $how = direct ]]; then
        (cd $dir && timeout 180 $WINE ./$probe-x86_64.exe > $out 2>&1) || true
      else
        winpath="Z:${dir//\//\\}\\$probe-x86_64.exe"
        (cd $dir && timeout 180 $WINE cmd /c "$winpath" > $out 2>&1) || true
      fi
    done
    tag="$lane, started $how"
    check "$tag" $dir/d3d11info-$how.txt 'frames presented: ok'
    check "$tag" $dir/d3d11info-$how.txt 'adapter: NVIDIA GeForce RTX 4080 \(vendor 10de'
    check "$tag" $dir/d3d11info-$how.txt '^MTL_HUD_ENABLED: 1'
    check "$tag" $dir/d3d11info-$how.txt "^GRAPHICS_BACKEND: $lane"
    check "$tag" $dir/nvapiprobe-$how.txt 'NvAPI_Initialize .* -> 0'
  done
  if [[ $lane = dxmt ]]; then
    log=$(print -l $dir/logs/*dxgi.log(N) | head -1)
    if [[ -n $log ]]; then check "dxmt" $log 'Vendor extension enabled: NVEXT'
    else failures+=("dxmt: Mullion wrote no log (MULLION_LOG_PATH)"); fi
  fi
done

dir=$WORK/d3d9
mkdir -p $dir
for arch in x86_64 i686; do
  for on in 1 0; do
    mkdir -p $dir/$arch-$on
    (cd $dir && GRAPHICS_BACKEND=dxmt MULLION_D3D9=$on MULLION_LOG_PATH=$dir/$arch-$on/ timeout 180 \
      $WINE $BIN/d3d9info-$arch.exe > $dir/$arch-$on.txt 2>&1) || true
    check "Direct3D 9, $arch, MULLION_D3D9=$on" $dir/$arch-$on.txt 'frames presented: ok .*pixel 339933'
    log=($dir/$arch-$on/*.log(N))
    (( ($#log > 0) == on )) || failures+=("Direct3D 9, $arch, MULLION_D3D9=$on: $#log Mullion logs")
  done
done
lanes+=(d3d9)

if [[ $NO_METALCL != 1 ]]; then
  dir=$WORK/opencl
  mkdir -p $dir
  for arch in x86_64 i686; do
    (cd $dir && timeout 180 $WINE $BIN/clinfo-$arch.exe > $dir/$arch.txt 2>&1) || true
    (cd $dir && SteamGameId=480 SteamAppId=480 timeout 180 $WINE $BIN/clinfo-$arch.exe > $dir/$arch-steam.txt 2>&1) || true
    for out in $arch $arch-steam; do
      check "OpenCL, $out" $dir/$out.txt '^platform: MetalCL'
      check "OpenCL, $out" $dir/$out.txt '^kernel: ok'
    done
  done
  (cd $dir && OPENCL_BACKEND=wine timeout 180 $WINE $BIN/clinfo-x86_64.exe > $dir/wine.txt 2>&1) || true
  check "OpenCL, OPENCL_BACKEND=wine" $dir/wine.txt '^platform: Apple'
  lanes+=(opencl)
fi

crossarch=($d3dmetal/external/CrossArchitecture.framework(N/))
if [[ ${APP:t} != *x86_64* && $lanes = *d3dmetal* ]] && (( $#crossarch )); then
  dir=$WORK/crossarchitecture
  mkdir -p $dir/.metalsharp
  cp $BIN/d3d11info-x86_64.exe $BIN/cpuident-x86_64.exe $dir/
  print -r -- "GRAPHICS_BACKEND=dxmt
METALSHARP_CROSSARCHITECTURE=1" > $dir/.metalsharp/launch.env
  for probe in cpuident d3d11info; do
    (cd $dir && timeout 180 $WINE ./$probe-x86_64.exe > $dir/$probe.txt 2>&1) || true
  done
  check "CrossArchitecture" $dir/cpuident.txt 'VirtualApple'  # its CPU's name; FEX's is "Apple Silicon"
  check "CrossArchitecture" $dir/d3d11info.txt 'frames presented: ok'
  lanes+=(crossarchitecture)
fi

if (( $#failures )); then
  print -l "smoke-routes: FAILED for ${APP:t}:" "  "${^failures}
  for f in $WORK/*/*.txt; do echo "--- ${f#$WORK/}"; head -8 $f; done
  exit 1
fi
echo "smoke-routes: ok (${lanes[*]}: launch.env, Metal HUD, NVIDIA GPU, NVAPI; started directly and by another program)"
