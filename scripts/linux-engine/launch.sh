#!/bin/bash
# From Obelisk (Zagrios/Obelisk, crates/game-runtime/src/wine/linux_engine/launch.sh, GPL-3.0), for MetalSharp:
# Neptune's render server draws with Mullion's native build (graphics/lib/libmullion-native.dylib) instead of DXMT, or
# with Apple's arm64 D3DMetal, and the bundles are MetalSharp's.
#
# Runs a Windows game through the Linux engine (voile-lkd): MetalSharp's Wine built for x86-64 Linux, which
# fexdarwin-run executes in native macOS processes. Starts the window server, Neptune's render server and the input
# service, then the game, and ends them when the game ends or this script is stopped. Every guest process follows
# this script (FEXDARWIN_SUPERVISOR_PID) and ends within half a second once it is gone.
#
# Usage: launch.sh RUNTIME HOME INSTALL CWD [OPTION]... -- EXECUTABLE [ARGUMENT]...
#   RUNTIME     the Linux engine runtime (engine/, graphics/, wine/, root/; LINUXHOST_ROOT names another root)
#   HOME        the guest's /home/user; the prefix is its prefix folder
#   INSTALL     the game's installation, seen as /opt/game
#   CWD         the guest working directory
#   EXECUTABLE  the guest path of the Windows program, which Wine starts with its arguments
# Options:
#   --render-percent N        the share of the screen's pixels per axis that the game sees (default 100, all of them;
#                             wsd keeps it from 1 to 100): macOS scales the picture up to the screen
#   --game-mode on|off        whether macOS turns Game Mode on while the game is full screen (default on)
#   --bind GUEST=HOST[:ro]    a folder the guest also sees, at GUEST, whose parent exists in the root
#   --env NAME=VALUE          a variable of the guest
#   --pass NAME               this script's variable NAME, when set, as a variable of the guest
# METALSHARP_APP_NAME names the game in the menu bar, the Dock and Cmd-Tab.
# LINUXHOST_D3DMETAL=<D3DMetal.framework>  the guest's Direct3D 11 and 12 on Apple's D3DMetal instead of Mullion, with
# LINUXHOST_PROGRAM (the game's .exe) as the program its per-game settings are looked up by.
set -u
# Nothing a launcher inserts into its own processes belongs in these; on a Mac with SIP off, dyld would also insert it
# into the system tools this script runs (mkdir, tr, tail), which are arm64e and abort without that slice.
unset DYLD_INSERT_LIBRARIES
runtime=$1 home=$2 install=$3 cwd=$4
shift 4
render_percent= game_mode=on binds= guest_env=()
while [ $# -gt 0 ] && [ "$1" != "--" ]; do
    [ $# -ge 2 ] || exit 2
    case $1 in
    --render-percent) render_percent=$2 ;;
    --game-mode) game_mode=$2 ;;
    --bind) binds="$binds;$2" ;;
    --env) guest_env+=(--env "$2") ;;
    --pass)
        [[ $2 =~ ^[A-Za-z_][A-Za-z0-9_]*$ ]] || exit 2
        [ -n "${!2+set}" ] && guest_env+=(--env "$2=${!2}")
        ;;
    *) exit 2 ;;
    esac
    shift 2
done
shift

# The guest root has no time zone file: every program ran in UTC, and glibc looked for /etc/localtime again at each
# localtime() (about 80 times a second in ELDEN RING, 1.9 us each instead of 0.04). The rule that ends the Mac's zone
# file gives the guest the Mac's zone, unless the caller passed one.
case " ${guest_env[*]-} " in
*" TZ="*) ;;
*)
    tz=$(tail -n 1 /etc/localtime 2>/dev/null | LC_ALL=C tr -cd '[:print:]')
    [ -n "$tz" ] && guest_env+=(--env "TZ=$tz")
    ;;
esac

# Wine, the render server and Mullion keep a file open for each mapped resource. An app the Finder starts gets 256,
# which Wine outgrows: take up to 65536, as far as the hard limit and macOS allow. macOS refuses more than
# kern.maxfilesperproc, which is below 65536 on Macs with less memory.
files=$(ulimit -H -n)
{ [ "$files" = unlimited ] || [ "$files" -gt 65536 ]; } && files=65536
most=$(sysctl -n kern.maxfilesperproc 2>/dev/null)
[[ $most =~ ^[0-9]+$ ]] && [ "$most" -lt "$files" ] && files=$most
ulimit -S -n "$files" 2>/dev/null || ulimit -S -n 10240 2>/dev/null

# wsd and the render server bind UNIX sockets in a private folder; a relative path keeps them inside sun_path.
sockets_root=${TMPDIR:-/tmp}
sockets=metalsharp-engine-$$
cd "$sockets_root" || exit 1
mkdir -m 700 "$sockets" || exit 1

helpers=()
game=
finish() {
    # Ending already: wsd stopped with a window still open asks the launcher to end the game, which must not run
    # this again or turn a game's own exit status into 143.
    trap '' TERM INT HUP
    [ -n "$game" ] && kill -TERM "$game" 2>/dev/null
    for helper in ${helpers[@]+"${helpers[@]}"}; do kill -TERM "$helper" 2>/dev/null; done
    # They end within a few milliseconds of SIGTERM; a helper still there after a second is killed.
    for _ in $(seq 1 20); do
        alive=
        for helper in ${helpers[@]+"${helpers[@]}"}; do kill -0 "$helper" 2>/dev/null && alive=1; done
        [ -z "$alive" ] && break
        sleep 0.05
    done
    for helper in ${helpers[@]+"${helpers[@]}"}; do kill -KILL "$helper" 2>/dev/null; done
    rm -rf "${sockets_root:?}/$sockets"
}
trap 'finish; trap - EXIT; exit 143' TERM INT HUP
trap finish EXIT

# wsd runs from an application bundle named after the game: macOS takes the name in the menu bar, the Dock and
# Cmd-Tab from it (the game gives the icon). The bundle keeps one place per game, so Launch Services sees one app.
app_name=${METALSHARP_APP_NAME:-Game}
app_name=${app_name//\//-}
app_id=$(printf '%s' "$app_name" | LC_ALL=C tr -c 'A-Za-z0-9' '-')
app="$sockets_root/metalsharp-apps/$app_id/$app_name.app"
mkdir -p "$app/Contents/MacOS" || exit 1
rm -f "$app/Contents/MacOS/wsd"
cp -c "$runtime/engine/wsd" "$app/Contents/MacOS/wsd" 2>/dev/null || cp "$runtime/engine/wsd" "$app/Contents/MacOS/wsd" || exit 1
xml_name=$(printf '%s' "$app_name" | sed -e 's/&/\&amp;/g' -e 's/</\&lt;/g' -e 's/>/\&gt;/g')
# MetalSharp Wine's icon (LINUXHOST_ICON, an .icns), until the game sets its own: without one the Dock showed a blank
# application icon while the game started
icon_key=
if [ -n "${LINUXHOST_ICON:-}" ] && [ -f "$LINUXHOST_ICON" ]; then
    mkdir -p "$app/Contents/Resources"
    cmp -s "$LINUXHOST_ICON" "$app/Contents/Resources/AppIcon.icns" || cp -f "$LINUXHOST_ICON" "$app/Contents/Resources/AppIcon.icns"
    icon_key=$'\n  <key>CFBundleIconFile</key><string>AppIcon</string>'
fi
# macOS turns Game Mode on for a full-screen app of the games category, unless the app says it does not support it.
game_mode_key=
[ "$game_mode" = off ] && game_mode_key=$'\n  <key>LSSupportsGameMode</key><false/>'
cat > "$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>wsd</string>
  <key>CFBundleIdentifier</key><string>com.metalsharp.game.$app_id</string>
  <key>CFBundleName</key><string>$xml_name</string>
  <key>CFBundleDisplayName</key><string>$xml_name</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.games</string>$game_mode_key$icon_key
  <key>NSHighResolutionCapable</key><true/>
  <key>NSPrefersDisplaySafeAreaCompatibilityMode</key><true/>
</dict>
</plist>
PLIST
# macOS keeps what it read of a bundle at its first launch, and reads it again only once the bundle's folder has a
# newer date: with the Info.plist alone rewritten, a game kept the Game Mode of its first launch.
touch "$app"

# The render server runs from a helper bundle inside the game's: Metal keeps its compiled shaders per bundle
# identifier. Outside a bundle every render server shared one cache (Obelisk found ELDEN RING compiling its 7,500 Metal
# functions again, about 4 minutes, after each other game's start). The helper is in place before wsd starts: for a moment after an
# executable of the bundle starts, macOS refuses any new file in it (EPERM). Prints the path to run.
render_server() {
    local helper="$app/Contents/Helpers/$2.app"
    local server="$helper/Contents/MacOS/virgl_render_server"
    mkdir -p "$helper/Contents/MacOS" || return 1
    # A copy kept from one launch to the next keeps its Rosetta translation.
    if ! cmp -s "$1" "$server"; then
        rm -f "$server"
        cp -c "$1" "$server" 2>/dev/null || cp "$1" "$server" || return 1
    fi
    cat > "$helper/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleExecutable</key><string>virgl_render_server</string>
  <key>CFBundleIdentifier</key><string>com.metalsharp.game.$app_id.$2</string>
  <key>CFBundleName</key><string>$xml_name</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>LSBackgroundOnly</key><true/>
</dict>
</plist>
PLIST
    printf '%s\n' "$server"
}
d3dmetal="${LINUXHOST_D3DMETAL:-}"
render=$(render_server "$runtime/graphics/libexec/virgl_render_server" "$([ -n "$d3dmetal" ] && echo d3dmetal || echo mullion)") || exit 1

"$app/Contents/MacOS/wsd" --dir "$sockets" ${render_percent:+--render-percent "$render_percent"} &
helpers+=($!)
# Neptune draws the guest's Direct3D 11 and 12 with Mullion's native build. Its embedder API keeps DXMT's dxmt_
# names, which is how Neptune tells the backend (NPT_BACKEND=dxmt). On the D3DMetal lane it draws with
# libd3dmetal-native.dylib, which opens the framework D3DMETAL_FRAMEWORK_PATH names. Vulkan: --venus serves Mesa's Venus driver in the
# guest on MetalSharp's MoltenVK (LINUXHOST_MOLTENVK, else graphics/lib/libMoltenVK.dylib), which VKR_VULKAN_LIBRARY
# names by its path (a signed render server ignores DYLD_FALLBACK_LIBRARY_PATH);
# --multi-clients: every Vulkan process of the session is a client at once (win32u's display code in explorer.exe
# keeps an instance open), each context in a render worker of its own.
npt_backend=dxmt
direct3d="$runtime/graphics/lib/libmullion-native.dylib"
if [ -n "$d3dmetal" ]; then
    npt_backend=d3dmetal
    direct3d="$runtime/graphics/lib/libd3dmetal-native.dylib"
    export D3DMETAL_FRAMEWORK_PATH="$d3dmetal" DMN_EXECUTABLE_PATH="${LINUXHOST_PROGRAM:-}"
fi
RENDER_SERVER_EXEC_PATH="$render" NPT_BACKEND=$npt_backend \
    NPT_D3D11_LIBRARY_PATH="$direct3d" NPT_DXGI_LIBRARY_PATH="$direct3d" NPT_D3D12_LIBRARY_PATH="$direct3d" \
    VKR_VULKAN_LIBRARY="${LINUXHOST_MOLTENVK:-$runtime/graphics/lib/libMoltenVK.dylib}" \
    DYLD_FALLBACK_LIBRARY_PATH="$runtime/graphics/lib" \
    "$runtime/graphics/bin/virgl_test_server" --no-virgl --venus --multi-clients --no-fork --socket-path "$sockets/vtest.sock" &
helpers+=($!)
# The name wsd's Metal HUD shows for Neptune's Direct3D, which the guest's nptunix sends with the window
if [ -n "$d3dmetal" ]; then
    driver="D3DMetal $(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' \
        "$d3dmetal/Versions/A/Resources/Info.plist" 2>/dev/null)"
else
    driver="Mullion $(sed -n 's/^Mullion \([0-9a-f]\{8\}\).*/\1/p' "$runtime/VERSION" 2>/dev/null)"
fi
guest_env+=(--env "NPT_DRIVER_NAME=${driver% }")
# The input service gives the Mac's gamepads to Wine's Obelisk bus. A runtime without it starts the game without
# gamepads.
input=
if [ -x "$runtime/engine/obelisk-input" ]; then
    "$runtime/engine/obelisk-input" --dir "$sockets" &
    helpers+=($!)
    input=1
fi
for _ in $(seq 1 100); do
    [ -S "$sockets/wsd.sock" ] && [ -S "$sockets/vtest.sock" ] && { [ -z "$input" ] || [ -S "$sockets/input.sock" ]; } &&
        break
    sleep 0.05
done

export FEXDARWIN_LKD=1 FEXDARWIN_ROOT="${LINUXHOST_ROOT:-$runtime/root}" FEXDARWIN_ROOT_RO=1 FEXDARWIN_SUPERVISOR_PID=$$
# OpenGL: WineMetalGL's core runs natively in each game process. fexdarwin-run loads its bridge (opengl/), which the
# guest's winemetalgl.so calls through FEX thunks.
[ -f "$runtime/opengl/libwinemetalgl_bridge.dylib" ] && export FEXDARWIN_THUNKS="$runtime/opengl/libwinemetalgl_bridge.dylib"
# Every guest process is a host fork of the engine (LKD), and a fork child that initializes an Objective-C class
# (WineMetalGL's core starting Metal) is stopped by the runtime's fork check. The engine's parent never loads those
# frameworks, so no class can be half-initialized in a child.
export OBJC_DISABLE_INITIALIZE_FORK_SAFETY=YES
export FEXDARWIN_BIND="/opt/wine=$runtime/wine:ro;/home/user=$home;/opt/game=$install;/run/obelisk=$sockets_root/$sockets$binds"
# wineserver writes the registry only when it exits: wait for it inside the guest before the game ends. Started
# with -p0, it stops Wine's own processes as soon as the game's last process ends, instead of 3 seconds later.
# FEX options (LINUXHOST_FEX_CONFIG: K=V ..., such as HOSTFEATURES=disableavx), which every guest program keeps
fex_config=()
for kv in ${LINUXHOST_FEX_CONFIG:-}; do fex_config+=(--fex-config "$kv"); done
# FEX's self-modifying code tracking (LINUXHOST_FEX_SMC: mtrack, the default, or full)
[ -n "${LINUXHOST_FEX_SMC:-}" ] && fex_config+=("--smc=$LINUXHOST_FEX_SMC")
"$runtime/engine/fexdarwin-run" ${fex_config[@]+"${fex_config[@]}"} --cwd "$cwd" ${guest_env[@]+"${guest_env[@]}"} \
    /bin/sh -c '/opt/wine/bin/wineserver -p0; /opt/wine/bin/wine "$@"; status=$?; /opt/wine/bin/wineserver -w; exit $status' sh "$@" &
game=$!
wait "$game"
status=$?
game=
exit "$status"
