#!/bin/bash
# bash scripts/test-d3dmetal-cache.sh /path/to/D3DMetal.framework/Versions/A/D3DMetal [arm64|x86_64]
# Exercise the actual GPTK device entry point with a small stand-in for Wine's inner loader.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
framework=${1:?pass the absolute path of the GPTK 4.0b4 D3DMetal binary}
arch=${2:-arm64}
case "$arch" in arm64|x86_64) ;; *) exit 2 ;; esac
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir loader
cat > probe.mm <<'EOF'
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    @autoreleasepool {
        if (argc != 2) return 2;
        void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
        if (!lib) { puts(dlerror()); return 1; }
        // GPTK exports D3D11CreateDevice with the Windows x64 calling convention.
#ifdef __x86_64__
#define D3D_CALL __attribute__((ms_abi))
#else
#define D3D_CALL
#endif
        using Create = int (D3D_CALL *)(void *, unsigned, void *, unsigned, const unsigned *, unsigned,
                               unsigned, void **, unsigned *, void **);
        auto create = (Create)dlsym(lib, "D3D11CreateDevice");
        if (!create) return 2;
        void *device = nullptr;
        unsigned level = 0;
        int status = create(nullptr, 1, nullptr, 0, nullptr, 0, 7, &device, &level, nullptr);
        fprintf(stderr,"D3D11CreateDevice returned %#x, feature level %#x\n", status, level);
        return status || !device;
    }
}
EOF
cat > Makefile <<'EOF'
loader/wine: probe.mm
	/usr/bin/clang++ -arch $(CACHE_ARCH) -std=c++17 -framework Foundation $< $(LDFLAGS) -o $@
EOF
make -f Makefile -f "$here/../tools/d3dmetal-cache/cache.mk" CACHE_ARCH="$arch" \
  cache_test_flags=-DMETALSHARP_CACHE_TEST loader/wine
export METALSHARP_CACHE_TEST_ROOT="$tmp/cache"
unset METALSHARP_PIPELINE_CACHE_MAX_MB
run() {
  GRAPHICS_BACKEND=$1 METALSHARP_PIPELINE_CACHE=$2 loader/wine "$framework" 2>"$3.log" ||
    { cat "$3.log" >&2; exit 1; }
  grep 'made with archives' "$3.log" || true
}
run d3dmetal 0 off
run d3dmetal invalid invalid
run dxmt 1 other
if [[ -e cache ]] || grep -q 'metalsharp: pipeline cache:' off.log invalid.log other.log; then
  echo "cache started without an opt-in on the D3DMetal lane" >&2
  exit 1
fi
run d3dmetal 1 cold
grep -Eq '[1-9][0-9]* of them kept' cold.log
run d3dmetal 1 warm
grep -Eq 'classic [1-9][0-9]* made with archives' warm.log
grep -q 'classic only' warm.log
[[ -z $(find cache -name 'archive-*.bin' -print -quit) ]]
run d3dmetal full full
grep -Eq '"mode" *: *"full"' cache/pipelines/*/*/manifest.json
echo "D3DMetal pipeline cache ($arch): ok"
