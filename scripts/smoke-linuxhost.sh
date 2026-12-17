#!/bin/zsh
# smoke-linuxhost.sh <MetalSharp-Wine.app>
#
# wine -linuxhost's routes, checked on the built app before it ships: in a prefix of its own (a folder not named
# "prefix", so the front end's own home scheme is used), through the app's launcher (Contents/MacOS/wine -linuxhost),
#   - the Linux Wine starts (--version),
#   - Direct3D 11 and 12 through Neptune (Mullion's native build), and on D3DMetal when the app has it and this Mac
#     macOS 27,
#   - OpenGL 4.6 through WineMetalGL's bridge (the arm64 side's core),
#   - Vulkan with a window through Venus (MetalSharp's MoltenVK),
#   - Direct3D 11 through DXVK and Direct3D 12 through VKD3D-Proton (GRAPHICS_BACKEND=dxvk, vkd3d),
#   - and a 32-bit program (new WoW64).
# Each graphics program checks a pixel it rendered and presents frames to a window for about 3 s (tests/linuxhost),
# whose driver the Metal HUD has to name.
# The first run unpacks the Debian root (~/.metalsharp/linuxhost) and creates the prefix: a few minutes. Any failure
# stops the build (build-all.sh's smoke step).
set -e
APP=${1:?usage: smoke-linuxhost.sh <MetalSharp-Wine.app>}
APP=${APP:A}
S=${0:A:h}
ROOT=${S:h}
source $S/env.sh
WINE=$APP/Contents/MacOS/wine
[[ -x $APP/Contents/lib/linuxhost/bin/linuxhost ]] || { echo "smoke-linuxhost: ${APP:t} has no lib/linuxhost" >&2; exit 1; }
BIN=$ROOT/tests/bin/linuxhost
mkdir -p $BIN
for src in $ROOT/tests/linuxhost/*.{c,cpp}(N); do
  exe=$BIN/${src:t:r}.exe
  [[ -f $exe && $exe -nt $src ]] && continue
  libs=($(sed -n '1s|^/\* libs: \(.*\) \*/$|\1|p' $src))
  cc=x86_64-w64-mingw32-clang; [[ $src == *.cpp ]] && cc=x86_64-w64-mingw32-clang++
  (unset CFLAGS CXXFLAGS CPPFLAGS LDFLAGS; $MINGW/bin/$cc -O2 -static -I $PREFIX/include $src -o $exe ${libs/#/-l}) ||
    { echo "smoke-linuxhost: building ${src:t} failed" >&2; exit 1; }
done
[[ -f $ROOT/tests/bin/hello-i686.exe ]] || zsh $S/build-tests.sh >/dev/null 2>&1 ||
  { echo "smoke-linuxhost: building tests/ failed (zsh scripts/build-tests.sh)" >&2; exit 1; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/smoke-linuxhost.XXXXXX")
export WINEPREFIX=$WORK/lh-prefix LINUXHOST_LOG=$WORK/logs WINEDEBUG=-all
cleanup() { $WINE -linuxhost wineserver -k >/dev/null 2>&1 || true; rm -rf "$WORK"; }
trap cleanup EXIT
echo "smoke-linuxhost: ${APP:t}"
version=$(timeout 300 $WINE -linuxhost --version 2>/dev/null) || true
[[ $version == wine-* ]] || { echo "smoke-linuxhost: the Linux Wine doesn't start (wine -linuxhost --version: $version)" >&2; exit 1; }

failures=()
passed=()
route() {  # <name> <backend> <program> <pattern of success in its session log> [<driver wsd names in the Metal HUD>]
  local name=$1 backend=$2 program=$3 pattern=$4 driver=${5-} log
  GRAPHICS_BACKEND=$backend METALSHARP_APP_NAME="smoke-$name" timeout 600 $WINE -linuxhost $program >/dev/null 2>&1 || true
  local logs=($LINUXHOST_LOG/*.log(Nom))   # newest first
  logs=(${logs:#*-boot.log})
  log=${logs[1]-}
  if [[ -n $log ]] && grep -aq -- "$pattern" $log &&
     { [[ -z $driver ]] || grep -aqE "wsd: .* is drawn by $driver" $log }; then passed+=($name)
  else
    mkdir -p $ROOT/logs/smoke-linuxhost
    [[ -n $log ]] && cp $log $ROOT/logs/smoke-linuxhost/$name.log
    failures+=("$name (logs/smoke-linuxhost/$name.log)")
  fi
}
route d3d11-neptune neptune $BIN/d3dtest.exe 'd3dtest: PASS' 'Mullion [0-9a-f]{8}'
route d3d12-neptune neptune $BIN/d3d12test.exe 'd3d12test: PASS' 'Mullion [0-9a-f]{8}'
if [[ -d $APP/Contents/share/metalsharp/runtime/d3dmetal-gptk4-beta4 ]] && (( $(sw_vers -productVersion | cut -d. -f1) >= 27 )); then
  route d3d11-d3dmetal d3dmetal $BIN/d3dtest.exe 'd3dtest: PASS' 'D3DMetal [0-9]'
  route d3d12-d3dmetal d3dmetal $BIN/d3d12test.exe 'd3d12test: PASS' 'D3DMetal [0-9]'
fi
route gl46 neptune $BIN/gltest.exe 'gltest: PASS' 'WineMetalGL [0-9]'
route vulkan-venus neptune $BIN/vkwin.exe 'vkwin: PASS' 'Vulkan MoltenVK'
route d3d11-dxvk dxvk $BIN/d3dtest.exe 'd3dtest: PASS' 'DXVK [0-9]'
route d3d12-vkd3d vkd3d $BIN/d3d12test.exe 'd3d12test: PASS' 'VKD3D-Proton [0-9]'
route wow64 neptune $ROOT/tests/bin/hello-i686.exe 'sizeof(void\*)=4'
if (( $#failures )); then
  echo "smoke-linuxhost: failed: ${(j:, :)failures}" >&2
  exit 1
fi
echo "smoke-linuxhost: ok ($version: ${(j:, :)passed})"
