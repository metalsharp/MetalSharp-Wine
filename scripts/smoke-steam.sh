#!/bin/zsh
# smoke-steam.sh <MetalSharp-Wine.app | MetalSharp-Wine-x86_64.app> [Steam folder]
#
# Steam has to open its window on the built app before it ships: 15.0's first build passed every other check, and
# steamwebhelper.exe (Chromium, so V8's JIT under FEX) looped before drawing anything. Starts Steam's program files,
# without the login, games or settings in them, in a new prefix, and waits for its UI to create a window; RUNS times
# (default 3, the first with the prefix just made), each within SMOKE_STEAM_TIMEOUT seconds (default 90).
#
# The Steam folder (STEAM_DIR, or the second argument) is an installed and updated Windows Steam: the one with
# steam.exe and bin/cef. It is only read. Steam isn't ours to ship, so there is none in this repository.
set -e
APP=${1:?usage: smoke-steam.sh <MetalSharp-Wine.app> [Steam folder]}
APP=${APP:A}
STEAM=${2:-$STEAM_DIR}
WINE=$APP/Contents/MacOS/wine
SERVER=$APP/Contents/MacOS/wineserver
[[ -x $WINE ]] || { echo "smoke-steam: no $WINE" >&2; exit 1; }
[[ -n $STEAM ]] || { echo "smoke-steam: no Steam folder (set STEAM_DIR)" >&2; exit 1; }
[[ -f $STEAM/steam.exe && -d $STEAM/bin/cef ]] || { echo "smoke-steam: $STEAM has no steam.exe and bin/cef" >&2; exit 1; }

WORK=$(mktemp -d "${TMPDIR:-/tmp}/smoke-steam.XXXXXX")
export WINEPREFIX=$WORK/prefix WINEDEBUG=-all WINEMSYNC=1 GRAPHICS_BACKEND=dxmt WINESERVER=$SERVER
stop() { "$SERVER" -k 2>/dev/null || true; "$SERVER" -w 2>/dev/null || true; }
trap 'stop; rm -rf "$WORK"' EXIT
echo "smoke-steam: ${APP:t}"
timeout 600 $WINE wineboot -i >/dev/null 2>&1 || { echo "smoke-steam: wineboot failed" >&2; exit 1; }

dir="$WINEPREFIX/drive_c/Program Files (x86)/Steam"
mkdir -p "$dir"
rsync -a --exclude=/config --exclude=/userdata --exclude=/steamapps --exclude=/appcache --exclude=/logs --exclude=/dumps \
  --exclude='/ssfn*' --exclude='/*.log' "$STEAM/" "$dir/"
mkdir -p "$dir/logs"
log="$dir/logs/webhelper.txt"

for run in {1..${RUNS:-3}}; do
  : > "$log"
  $WINE "$dir/steam.exe" -noverifyfiles -nobootstrapupdate -skipinitialbootstrap -norepairfiles >/dev/null 2>&1 &
  opened=
  for s in {1..${SMOKE_STEAM_TIMEOUT:-90}}; do
    sleep 1
    grep -a -q CreatingPopup "$log" 2>/dev/null && { opened=$s; break; }
  done
  stop
  [[ -n $opened ]] || { echo "smoke-steam: run $run: Steam opened no window in ${SMOKE_STEAM_TIMEOUT:-90} s; the end of its webhelper.txt:" >&2
                        tail -5 "$log" >&2; exit 1; }
  echo "smoke-steam: run $run: window after $opened s"
done
echo "smoke-steam: ok"
