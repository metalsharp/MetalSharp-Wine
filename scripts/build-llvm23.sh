#!/bin/zsh
# Static LLVM 23.1.7 libraries for Mullion's shader converter (airconv): the components of
# `llvm-config --libs bitwriter passes irreader bitreader`, without zlib, zstd, libxml2, libedit or Z3, RTTI and
# exceptions off, and llvm-config itself, which airconv's meson.build asks for the libraries.
#   build-llvm23.sh [arm64|x86_64]    installs into deps/llvm23 (arm64) or deps/llvm23-x86_64
# The source is fetched from LLVM's release and checked against its SHA-256.
set -e
source ${0:A:h}/env.sh
VER=23.1.7
SHA256=dad1251bcc0b96000c6dc68097b571b7de9794cb77c30c0adbd35d297de6923c
ARCH=${1:-arm64}
case $ARCH in
  arm64) SUFFIX= TARGET=AArch64 ;;
  x86_64) SUFFIX=-x86_64 TARGET=X86 ;;
  *) echo "error: arch is arm64 or x86_64, not '$ARCH'" >&2; exit 1 ;;
esac
SRC=$ROOT/deps/src/llvm23/llvm-project-$VER.src
B=$ROOT/deps/build/llvm23$SUFFIX
OUT=$ROOT/deps/llvm23$SUFFIX

# LLVM 23's CMake also needs libc (its common utilities), which a source tree from an earlier script lacks
if [[ ! -d $SRC/llvm || ! -d $SRC/libc ]]; then
  T=$ROOT/downloads/llvm-project-$VER.src.tar.xz
  mkdir -p $ROOT/downloads $ROOT/deps/src/llvm23
  [[ -f $T ]] || { curl -fL --progress-bar -o $T.part \
    https://github.com/llvm/llvm-project/releases/download/llvmorg-$VER/llvm-project-$VER.src.tar.xz; mv $T.part $T; }
  echo "$SHA256  $T" | shasum -a 256 -c - >/dev/null || { echo "error: $T is not LLVM $VER's source" >&2; exit 1; }
  tar -xf $T -C $ROOT/deps/src/llvm23 llvm-project-$VER.src/llvm llvm-project-$VER.src/cmake \
    llvm-project-$VER.src/third-party llvm-project-$VER.src/libc
fi

LIBS=(LLVMPasses LLVMIRPrinter LLVMHipStdPar LLVMCoroutines LLVMipo LLVMInstrumentation LLVMVectorize LLVMSandboxIR
      LLVMLinker LLVMFrontendOpenMP LLVMFrontendDirective LLVMFrontendAtomic LLVMFrontendOffloading LLVMObjectYAML
      LLVMGlobalISel LLVMSelectionDAG LLVMCodeGen LLVMTarget LLVMScalarOpts LLVMInstCombine LLVMObjCARCOpts
      LLVMCodeGenTypes LLVMCGData LLVMCFGuard LLVMAggressiveInstCombine LLVMTransformUtils LLVMBitWriter LLVMAnalysis
      LLVMProfileData LLVMSymbolize LLVMDebugInfoBTF LLVMDebugInfoPDB LLVMDebugInfoMSF LLVMDebugInfoCodeView
      LLVMDebugInfoGSYM LLVMDebugInfoDWARF LLVMObject LLVMTextAPI LLVMMCParser LLVMIRReader LLVMAsmParser LLVMMC
      LLVMDebugInfoDWARFLowLevel LLVMBitReader LLVMFrontendHLSL LLVMCore LLVMRemarks LLVMBitstreamReader
      LLVMBinaryFormat LLVMTargetParser LLVMSupport LLVMDemangle)

mkdir -p $B
cmake -G Ninja -S $SRC/llvm -B $B \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_C_COMPILER=/usr/bin/clang -DCMAKE_CXX_COMPILER=/usr/bin/clang++ \
  -DCMAKE_OSX_ARCHITECTURES=$ARCH -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 \
  -DCMAKE_INSTALL_PREFIX=$OUT \
  -DLLVM_TARGETS_TO_BUILD=$TARGET \
  -DLLVM_ENABLE_PROJECTS= \
  -DLLVM_ENABLE_ZLIB=OFF -DLLVM_ENABLE_ZSTD=OFF -DLLVM_ENABLE_LIBXML2=OFF -DLLVM_ENABLE_LIBEDIT=OFF \
  -DLLVM_ENABLE_LIBPFM=OFF -DLLVM_ENABLE_Z3_SOLVER=OFF -DLLVM_ENABLE_CURL=OFF -DLLVM_ENABLE_HTTPLIB=OFF \
  -DLLVM_ENABLE_BINDINGS=OFF -DLLVM_ENABLE_ASSERTIONS=OFF \
  -DLLVM_INCLUDE_TESTS=OFF -DLLVM_INCLUDE_BENCHMARKS=OFF -DLLVM_INCLUDE_EXAMPLES=OFF -DLLVM_INCLUDE_DOCS=OFF \
  -DLLVM_ENABLE_RTTI=OFF -DLLVM_ENABLE_EH=OFF -DBUILD_SHARED_LIBS=OFF -DLLVM_BUILD_LLVM_DYLIB=OFF
ninja -C $B -j$JOBS $LIBS llvm-config

rm -rf $OUT; mkdir -p $OUT/lib $OUT/include $OUT/bin
for l in $LIBS; do cp $B/lib/lib$l.a $OUT/lib/; done
cp $B/bin/llvm-config $OUT/bin/
cp -R $SRC/llvm/include/llvm $SRC/llvm/include/llvm-c $OUT/include/
cp -R $B/include/llvm/. $OUT/include/llvm/
echo "llvm23 ($ARCH): $OUT ($(ls $OUT/lib | wc -l | tr -d ' ') libraries)"
