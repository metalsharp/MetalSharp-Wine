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
unset METALSHARP_PIPELINE_CACHE_MAX_MB METALSHARP_SHADER_CACHE_MB MTL_SHADER_CACHE_SIZE FS_CACHE_SIZE
run() {
  GRAPHICS_BACKEND=$1 METALSHARP_PIPELINE_CACHE=$2 loader/wine "$framework" 2>"$3.log" ||
    { cat "$3.log" >&2; exit 1; }
  grep 'made with archives' "$3.log" || true
}
run d3dmetal 0 off
run d3dmetal invalid invalid
run dxmt 1 other
METALSHARP_SHADER_CACHE_MB=2048 run dxmt 0 other-budget
METALSHARP_SHADER_CACHE_MB=2048x run d3dmetal 0 bad-budget
METALSHARP_SHADER_CACHE_MB=2049 run d3dmetal 0 high-budget
if grep -q 'metalsharp: shader cache:' off.log other-budget.log bad-budget.log high-budget.log; then
  echo "changed the budget outside the supported configuration" >&2
  exit 1
fi
check_budget() {
  for store in functions libraries; do
    grep -q "shader cache: $store 1024 -> $1 MiB, open returned 0" "$2.log" ||
      { cat "$2.log" >&2; exit 1; }
  done
}
IFS=. read -r major minor patch <<< "$(sw_vers -productVersion)"
if (( major == 27 && minor >= 2 )); then
  METALSHARP_SHADER_CACHE_MB=2048 run d3dmetal 0 native
  check_budget 2048 native
fi
if [[ -e cache ]] || grep -q 'metalsharp: pipeline cache:' off.log invalid.log other.log; then
  echo "cache started without an opt-in on the D3DMetal lane" >&2
  exit 1
fi
run d3dmetal 1 cold
grep -Eq '[1-9][0-9]* of them kept' cold.log
METALSHARP_SHADER_CACHE_MB=1536 run d3dmetal 1 warm
if [[ -f native.log ]]; then check_budget 1536 warm; fi
grep -Eq 'classic [1-9][0-9]* made with archives' warm.log
grep -q 'classic only' warm.log
[[ -z $(find cache -name 'archive-*.bin' -print -quit) ]]
run d3dmetal full full
grep -Eq '"mode" *: *"full"' cache/pipelines/*/*/manifest.json

# Wine ends a process that used Direct3D with _exit, which runs no exit handler: what was made must be kept by then.
# A stand-in D3DMetal makes Metal 4 compute pipelines, fewer than start a write by themselves, and ends that way.
cat > fake.mm <<'EOF'
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <unistd.h>
extern "C" int run(void)
{
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    MTL4CompilerDescriptor *descriptor = [MTL4CompilerDescriptor new];
    id<MTL4Compiler> compiler = [device newCompilerWithDescriptor:descriptor error:nil];
    NSString *source = @"kernel void k(device uint *b [[buffer(0)]], uint i [[thread_position_in_grid]]) { b[i] = i * N; }";
    for (int i = 0; i < 8; ++i)
    {
        MTLCompileOptions *options = [MTLCompileOptions new];
        options.preprocessorMacros = @{@"N" : @(i + 3)};
        id<MTLLibrary> library = [device newLibraryWithSource:source options:options error:nil];
        MTL4LibraryFunctionDescriptor *function = [MTL4LibraryFunctionDescriptor new];
        function.library = library;
        function.name = @"k";
        MTL4ComputePipelineDescriptor *pipeline = [MTL4ComputePipelineDescriptor new];
        pipeline.computeFunctionDescriptor = function;
        if (![compiler newComputePipelineStateWithDescriptor:pipeline compilerTaskOptions:nil error:nil]) return 1;
    }
    sleep(4);
    return 0;
}
EOF
cat > end.mm <<'EOF'
#include <dlfcn.h>
#include <unistd.h>
int main(int, char **argv)
{
    void *lib = dlopen(argv[1], RTLD_NOW);
    auto run = lib ? (int (*)(void))dlsym(lib, "run") : nullptr;
    _exit(run ? run() : 2);
}
EOF
mkdir fake
/usr/bin/clang++ -arch "$arch" -std=c++17 -mmacosx-version-min=26.0 -dynamiclib -framework Metal -framework Foundation \
  fake.mm -o fake/D3DMetal
sed 's/probe\.mm/end.mm/' Makefile > Makefile.end
rm loader/wine
make -f Makefile.end -f "$here/../tools/d3dmetal-cache/cache.mk" CACHE_ARCH="$arch" \
  cache_test_flags=-DMETALSHARP_CACHE_TEST loader/wine
export METALSHARP_CACHE_TEST_ROOT="$tmp/ended"
framework="$tmp/fake/D3DMetal"
run d3dmetal full ended
[[ -n $(find ended -name 'archive-*.bin' -print -quit) ]] ||
  { cat ended.log >&2; echo "Metal 4 pipelines were lost when the process ended with _exit" >&2; exit 1; }

# Without the library next to it (a loader run from elsewhere) the loader still starts
mkdir alone && cp loader/wine alone/wine
GRAPHICS_BACKEND= alone/wine "$framework" 2>alone.log || { cat alone.log >&2; exit 1; }
echo "D3DMetal pipeline cache ($arch): ok"
