#!/bin/sh
# Stands in for a Wine in update_tests.swift: `reg add ... /v opengl32 /d VALUE /f`,
# in WINEPREFIX or in the bottle after --bottle.
set -eu
prefix=${WINEPREFIX:-}
value=
while test $# -gt 0; do
    case "$1" in
    --bottle) prefix=$2; shift ;;
    /d) value=$2; shift ;;
    esac
    shift
done
printf '[Software\\\\Wine\\\\DllOverrides] 1\n"opengl32"="%s"\n' "$value" > "$prefix/user.reg"
