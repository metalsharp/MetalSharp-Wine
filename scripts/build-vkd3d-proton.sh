#!/bin/zsh
# The GRAPHICS_BACKEND=vkd3d lane and MetalSharp's MoltenVK, built in src/metalvulkan with its own scripts, then
# staged (stage-moltenvk.sh, stage-vkd3d-proton.sh):
#   1. sources/ (scripts/fetch-sources.sh), when they are not there yet; FRESH=1 fetches them again
#   2. MoltenVK (scripts/build-moltenvk.sh), with its SPIRV-Cross and SPIRV-Tools XCFrameworks when sources/MoltenVK
#      has none yet: fetch-sources.sh leaves External unbuilt. Xcode's derived data for MoltenVK is cleared with
#      them, as a stale one keeps failing with "no XCFramework found".
#   3. VKD3D-Proton, ARM64X (scripts/build-vkd3d-proton-arm64x.sh). The lane's DXGI and D3D11 to D3D3 are the DXVK
#      lane's DXVK (build-dxvk-macos.sh, stage-dxvk.sh), which ntdll loads for it: one DXVK in the process
#   4. the DXBC to DXIL converter MoltenVK loads for Metal Shader Converter (scripts/build-dxbcconverter.sh), from
#      DXC's checked-in generated sources: regenerating them runs Homebrew's clang-format, whose output differs from
#      the checked-in files, and DXC's build stops on that
set -e
source ${0:A:h}/env.sh
# src/metalvulkan's scripts set up their own compilers (xcodebuild takes CC as a tool path, and env.sh's has flags)
unset CC CXX OBJC CFLAGS CXXFLAGS OBJCFLAGS CPPFLAGS LDFLAGS PKG_CONFIG PKG_CONFIG_LIBDIR CONFIG_SITE SDKROOT
V=$ROOT/src/metalvulkan
cd $V
[[ -f scripts/build-moltenvk.sh ]] || { echo "build-vkd3d-proton: src/metalvulkan is empty (zsh scripts/fetch-sources.sh)" >&2; exit 1; }

# fetch-sources.sh fetches each of sources/ once, from the revision and patches src/metalvulkan names, and keeps a
# checkout it finds: after a new pin changes them, the old checkout would still be built. sources/<dir>.inputs records
# what each was fetched from; a checkout without one, or whose inputs changed, is fetched again (FRESH=1: all of them).
inputs() {  # <sources/ dir>: the revision and patches fetch-sources.sh makes it from
  local f=scripts/fetch-sources.sh
  case $1 in
    MoltenVK) grep '^MOLTENVK_REV=' $f; git hash-object patches/moltenvk/metalsharp-vkmt.diff patches/spirv-cross/metalsharp.diff ;;
    vkd3d-proton) grep '^VKD3D_REV=' $f
      git hash-object patches/vkd3d-proton-moltenvk.patch $(print -l patches/vkd3d-proton-ge.patch(N) patches/dxil-spirv/*.patch(N)) ;;
    DirectXShaderCompiler) grep '^DXC_TAG=' $f; git hash-object patches/dxc/metalsharp-dxilconv.diff ;;
    nvapi) grep -A2 'want nvapi' $f | grep -o 'checkout -q [0-9a-f]*' ;;
  esac
}
typeset -A fetch_name=(MoltenVK moltenvk vkd3d-proton vkd3d-proton DirectXShaderCompiler dxc nvapi nvapi)
stale=()
for d in MoltenVK vkd3d-proton DirectXShaderCompiler nvapi; do
  [[ $FRESH != 1 && -d sources/$d/.git && $(inputs $d) == "$(cat sources/$d.inputs 2>/dev/null)" ]] && continue
  echo "build-vkd3d-proton: fetching sources/$d again (new revision or patches)"
  rm -rf sources/${d:?} sources/$d.inputs
  stale+=$d
done
if (( $#stale )); then
  names=(); for d in $stale; do names+=$fetch_name[$d]; done
  bash scripts/fetch-sources.sh $names
  for d in $stale; do inputs $d > sources/$d.inputs; done
fi

DD=${TMPDIR:-/tmp}/metalsharp-moltenvk-dd
if [[ ! -d sources/MoltenVK/External/build/Latest/SPIRVCross.xcframework ||
      ! -d sources/MoltenVK/External/build/Latest/SPIRVTools.xcframework ]]; then
  rm -rf ${DD:?} $DD-ext
  bash scripts/build-moltenvk.sh --externals
else
  bash scripts/build-moltenvk.sh
fi

bash scripts/build-vkd3d-proton-arm64x.sh

DXC_BUILD_DIR=$V/artifacts/build/dxbcconverter-universal
mkdir -p $DXC_BUILD_DIR
grep -q '^HLSL_DISABLE_SOURCE_GENERATION:BOOL=ON' $DXC_BUILD_DIR/CMakeCache.txt 2>/dev/null ||
  { rm -rf $DXC_BUILD_DIR; mkdir -p $DXC_BUILD_DIR; echo 'HLSL_DISABLE_SOURCE_GENERATION:BOOL=ON' > $DXC_BUILD_DIR/CMakeCache.txt; }
DXC_BUILD_DIR=$DXC_BUILD_DIR bash scripts/build-dxbcconverter.sh

cd $ROOT
zsh scripts/stage-moltenvk.sh
zsh scripts/stage-vkd3d-proton.sh
