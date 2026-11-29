#!/bin/bash
# Lay out the Linux engine's runtime in build/linux/stage from what build-lkd.sh, build-wine-linux.sh,
# build-neptune.sh and build-mullion-native.sh made, then check it runs: an x86-64 program and Wine itself on the
# engine. After Zagrios/voile's build-linux.sh (build_stage).
#   engine/    fexdarwin-run, wsd, wsdctl, obelisk-input, run-with-timeout.sh (voile-lkd)
#   graphics/  Neptune's render server (bin/, libexec/), lib/ its libraries and libmullion-native.dylib
#   windows/   Neptune's d3d11.dll, dxgi.dll and d3d12.dll, which a launch puts in the prefix
#   wine/      the Linux engine's Wine, the guest's /opt/wine
#   root/      the Debian root, the guest's /, with voile-lkd's xdg-open
#   guest/     steam-hostpid.so, for the Steam host
#   bin/       metalsharp-linux-engine (a launcher's Wine) and launch.sh (a session)
#   licenses/  the notices of what the runtime carries
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
L="$ROOT/build/linux"
S="$L/stage"
fail() { echo "!! $*" >&2; exit 1; }
for f in "$ROOT/build/lkd/stage/engine/fexdarwin-run" "$L/stage/wine/bin/wine" "$L/neptune/graphics/bin/virgl_test_server" \
    "$L/mullion-native/libmullion-native.dylib" "$L/debian-root/root/usr/bin"; do
    [[ -e "$f" ]] || fail "$f is missing: run build-lkd.sh, build-wine-linux.sh, build-neptune.sh and build-mullion-native.sh"
done
echo "==> Linux engine stage"
rm -rf "$S/engine" "$S/graphics" "$S/windows" "$S/root" "$S/guest" "$S/bin" "$S/licenses"
ditto "$ROOT/build/lkd/stage/engine" "$S/engine"
ditto "$ROOT/build/lkd/stage/guest" "$S/guest"
for binary in "$S"/engine/fexdarwin-run "$S"/engine/wsd "$S"/engine/wsdctl "$S"/engine/obelisk-input; do
    codesign --remove-signature "$binary" 2>/dev/null || true
    strip -S "$binary"
    codesign --force --sign - "$binary"
done
ditto "$L/neptune/graphics" "$S/graphics"
cp "$L/mullion-native/libmullion-native.dylib" "$S/graphics/lib/"
ditto "$L/neptune/windows" "$S/windows"
cp -cR "$L/debian-root/root" "$S/root"
mkdir -p "$S/root/usr/bin"
cp "$ROOT/src/lkd/guest/bin/xdg-open" "$S/root/usr/bin/" 2>/dev/null || cp "${LKD_SRC:-$ROOT/src/lkd}/guest/bin/xdg-open" "$S/root/usr/bin/"
mkdir -p "$S/bin"
cp "$ROOT/scripts/linux-engine/launch.sh" "$ROOT/scripts/linux-engine/metalsharp-linux-engine" "$S/bin/"
chmod 755 "$S"/bin/*
mkdir -p "$S/licenses"
cp "$L"/neptune/licenses/* "$L"/mullion-native/licenses/* "$S/licenses/" 2>/dev/null || true
lkd="${LKD_SRC:-$ROOT/src/lkd}"
cp "$lkd/LICENSE" "$S/licenses/voile-lkd.txt"; cp "$lkd/NOTICE" "$S/licenses/voile-lkd-NOTICE.txt"
cp "$lkd/fex/LICENSE" "$S/licenses/fex.txt"
[[ -f "$lkd/input/bin/SDL3-LICENSE.txt" ]] && cp "$lkd/input/bin/SDL3-LICENSE.txt" "$S/licenses/sdl3.txt"
{
    cat "$ROOT/build/lkd/stage/VERSION"
    cat "$S/wine/VERSION" "$L/neptune/VERSION" "$L/mullion-native/VERSION"
} > "$S/VERSION"

# the engine runs an x86-64 program, and Wine starts on it
echo "==> check"
t="$L/check"
rm -rf "$t"; mkdir -p "$t/home"
FEXDARWIN_LKD=1 FEXDARWIN_ROOT="$S/root" FEXDARWIN_ROOT_RO=1 \
    "$S/engine/run-with-timeout.sh" 60 "$S/engine/fexdarwin-run" /bin/sh -c 'echo guest: $(uname -sm)' | grep -q "guest: Linux x86_64" ||
    fail "the engine doesn't run the root's /bin/sh"
FEXDARWIN_LKD=1 FEXDARWIN_ROOT="$S/root" FEXDARWIN_ROOT_RO=1 FEXDARWIN_BIND="/opt/wine=$S/wine:ro;/home/user=$t/home" \
    "$S/engine/run-with-timeout.sh" 120 "$S/engine/fexdarwin-run" --env HOME=/home/user /opt/wine/bin/wine --version |
    tee "$t/wine-version.txt" | grep -q "^wine-" || fail "Wine doesn't start on the engine ($t/wine-version.txt)"
echo "Linux engine: $S"
cat "$S/VERSION"
