#!/bin/sh
# Tests WineMetalGL Settings' updates (update_tests.swift) on made-up bottles and prefixes.
#
#   tests/settings-app/run.sh
#
# Everything is in a temporary directory: the home the app sees
# (WINEMETALGL_SETTINGS_HOME), its defaults (CFFIXED_USER_HOME), the Wines
# (fake-wine.sh) and the install scripts (fake-install.sh, beside the test,
# where the app looks for its Resources/Installer). No bottle of this Mac is
# written to, and no window opens.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../../src/settings-app
WORK=$(mktemp -d "${TMPDIR:-/tmp}/winemetalgl-settings-tests.XXXXXX")
trap 'rm -rf "$WORK"' EXIT
WORK=$(cd "$WORK" && pwd -P)

mkdir -p "$WORK/src" "$WORK/bin/Installer" "$WORK/home"
cp "$SRC"/*.swift "$HERE/update_tests.swift" "$WORK/src/"
# The tests have their own entry point.
sed 's/^@main$//' "$SRC/WineMetalGLSettings.swift" > "$WORK/src/WineMetalGLSettings.swift"
xcrun swiftc -Onone -parse-as-library -target "$(uname -m)-apple-macos14.0" "$WORK"/src/*.swift -o "$WORK/bin/update-tests"
cp "$HERE/fake-install.sh" "$WORK/bin/Installer/install-crossover.sh"
cp "$HERE/fake-install.sh" "$WORK/bin/Installer/install-wine-module.sh"

HOME="$WORK/home" CFFIXED_USER_HOME="$WORK/home" WINEMETALGL_SETTINGS_HOME="$WORK/home" \
    FAKE_WINE="$HERE/fake-wine.sh" "$WORK/bin/update-tests"
