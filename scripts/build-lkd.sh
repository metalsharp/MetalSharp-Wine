#!/bin/zsh
# Build the Linux engine (src/lkd: voile-lkd, branch source/lkd) and stage it in build/lkd/stage, then run its
# freestanding x86-64 test programs on it. The engine runs x86-64 Linux programs in native arm64 macOS processes:
# LKD serves their Linux system calls and FEX (src/lkd/fex, branch source/fex-darwin) translates their code. It is not
# in the app yet, so build-all.sh doesn't run this script.
#   build/lkd/stage/engine  fexdarwin-run, run-with-timeout.sh, wsd, wsdctl, obelisk-input
#   build/lkd/stage/guest   steam-hostpid.so, xdg-open (x86-64 Linux, built with zig)
# Needs cmake, ninja and zig (brew install cmake ninja zig). input/build.sh downloads SDL3's source once.
set -e
source ${0:A:h}/env.sh
unset CFLAGS CXXFLAGS OBJCFLAGS LDFLAGS CPPFLAGS CC CXX OBJC  # the engine's scripts pick their own compilers
L=$ROOT/src/lkd
R=$ROOT/build/lkd/stage
[[ -f $L/build.sh ]] || { echo >&2 "!! src/lkd is not checked out: zsh scripts/fetch-sources.sh"; exit 1; }
[[ -f $L/fex/CMakeLists.txt ]] || git -C $L submodule update --init --recursive
command -v zig >/dev/null || { echo >&2 "!! zig is needed for the guest library and the tests: brew install zig"; exit 1; }
# the engine's own limit: building it with more jobs once exhausted the Mac's memory (src/lkd/docs/V1.md)
JOBS=4 CMAKE_BUILD_PARALLEL_LEVEL=4 nice -n 10 bash $L/build.sh

rm -rf $R; mkdir -p $R/engine $R/guest
cp $L/fexdarwin/build/host/fexdarwin-run $L/fexdarwin/scripts/run-with-timeout.sh $L/wsd/bin/wsd $L/wsd/bin/wsdctl \
  $L/input/bin/obelisk-input $R/engine/
cp $L/guest/bin/steam-hostpid.so $L/guest/bin/xdg-open $R/guest/
echo "voile-lkd $(git -C $L rev-parse --short HEAD), FEX $(git -C $L/fex rev-parse --short HEAD)" > $R/VERSION

# The test programs: static x86-64 executables at 0x400000, as a Linux kernel runs them, in a root of their own
T=$ROOT/build/lkd/tests
W=$L/tests/elf-x86_64
rm -rf $T; mkdir -p $T/bin
fail=0
for n in w01_hello w02_int w04_tls w05_mem w06_smc w08_sys w10_threads w15_async w17_forkloop w28_smcstorm w47_sharedpage; do
  extra=(); [[ -f $W/src/$n.flags ]] && extra=(${(z)"$(<$W/src/$n.flags)"})
  zig cc -target x86_64-linux-musl -static -nostdlib -ffreestanding -fno-stack-protector -fno-builtin -fno-pie -no-pie \
    -O1 -g0 -Wl,-z,max-page-size=16384 -Wl,-z,common-page-size=16384 -Wl,-z,norelro -Wl,--image-base=0x400000 \
    -Wl,--build-id=none $extra -o $T/bin/$n $W/src/$n.c
  if FEXDARWIN_LKD=1 FEXDARWIN_ROOT=$T $R/engine/run-with-timeout.sh 60 $R/engine/fexdarwin-run /bin/$n > $T/$n.log 2>&1; then
    echo "lkd test $n: $(tail -1 $T/$n.log)"
  else
    echo >&2 "!! lkd test $n failed (exit $?): $T/$n.log"; fail=1
  fi
done
(( fail == 0 )) || exit 1
echo "lkd: $R ($(cat $R/VERSION))"
