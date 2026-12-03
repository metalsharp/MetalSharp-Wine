#!/bin/sh
# Build wlwsd, the guest's Wayland compositor (see wlwsd.c): an x86-64 Linux program linked against the runtime root's
# libwayland-server.so.0 (1.23). Needs zig (ZIG=<path>, or zig on PATH) and WAYLAND_DEV, a folder with Debian trixie's
# libwayland-dev 1.23.1 and wayland-protocols extracted into it (usr/include, usr/lib/x86_64-linux-gnu, usr/share), and
# the xdg-shell code that wayland-scanner made from it (GEN: xdg-shell-server-protocol.h and xdg-shell-protocol.c).
set -eu
S=$(cd "$(dirname "$0")" && pwd)
ZIG="${ZIG:-$(command -v zig || true)}"
[ -x "$ZIG" ] || { echo "wayland/build.sh: zig not found (set ZIG=<path to zig>)" >&2; exit 1; }
: "${WAYLAND_DEV:?set WAYLAND_DEV to the extracted libwayland-dev}"
: "${GEN:?set GEN to the folder with the generated xdg-shell code}"
mkdir -p "$S/bin"
"$ZIG" cc -target x86_64-linux-gnu.2.36 -O2 -g0 -std=gnu11 -Wall -Wextra -Werror -Wno-unused-parameter \
  -I "$GEN" -I "$WAYLAND_DEV/usr/include" -I "$S/../wsd" \
  -o "$S/bin/wlwsd" "$S/wlwsd.c" "$GEN/xdg-shell-protocol.c" \
  -L "$WAYLAND_DEV/usr/lib/x86_64-linux-gnu" -lwayland-server -Wl,--allow-shlib-undefined
shasum -a 256 "$S/wlwsd.c" "$S/bin/wlwsd"
