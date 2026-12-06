#!/bin/sh
# Builds the shader agent (ShaderOsAgent.java): a jar for -javaagent, which
# has Iris tell shader packs MC_OS_WINDOWS instead of MC_OS_MAC (README.md).
#
#   build-agent.sh /path/to/wmgl-shader-os.jar
#
# Needs a JDK 9 or later: JAVA_HOME, or the one /usr/libexec/java_home finds.
# The jar runs on Java 8 and later. Exits 3 when there is no JDK.
set -eu
test "$#" -eq 1 || { printf '%s\n' "usage: $0 /path/to/wmgl-shader-os.jar" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
jdk=${JAVA_HOME:-$(/usr/libexec/java_home 2>/dev/null || true)}
test -n "$jdk" -a -x "$jdk/bin/javac" -a -x "$jdk/bin/jar" || { printf '%s\n' "no JDK: install one, or set JAVA_HOME" >&2; exit 3; }
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
"$jdk/bin/javac" --release 8 -Xlint:-options -d "$work/classes" "$here/ShaderOsAgent.java"
printf 'Premain-Class: winemetalgl.minecraft.ShaderOsAgent\n' > "$work/manifest"
"$jdk/bin/jar" cfm "$work/agent.jar" "$work/manifest" -C "$work/classes" .
mkdir -p "$(dirname "$1")"
cp "$work/agent.jar" "$1"
