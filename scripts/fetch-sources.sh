#!/bin/zsh
# Check out the source trees the build scripts use, into src/. In a clone of this repository they
# are submodules pinned to the commits a release was built from:
#   src/wine         Wine 12.0-rc1 + MetalSharp (branch source/wine of this repository)
#   src/FEX          FEX-2610 + MetalSharp (branch source/fex), with its own submodules
#   src/winemetalgl  WineMetalGL, arm64 Wine module (branch source/winemetalgl)
#   src/mullion      Mullion (DXMT fork, aaf2tbz/mullion); its work goes upstream as pull requests
#   src/wfdxcompat   WFDXCompat + the ARM64EC launcher companion (branch source/wfdxcompat)
#   src/lkd          the Linux engine, voile-lkd (branch source/lkd, from Zagrios/voile-lkd), with its FEX
#                    (src/lkd/fex, branch source/fex-darwin, from Zagrios/FEX); build-lkd.sh builds it
#   src/neptune      Neptune (branch source/neptune, from Zagrios/neptune): wine -linuxhost's Direct3D and, with its
#                    virglrenderer and Mesa, Venus (build-neptune.sh, build-venus.sh)
#   src/d3dmetal-native  d3dmetal-native (branch source/d3dmetal-native, from utmapp/d3dmetal-native): Apple's D3DMetal
#                    for Neptune's render server (build-d3dmetal-native.sh)
#   src/metalvulkan  MetalVulkan (metalsharp/MetalVulkan, branch main): MetalSharp's MoltenVK, and the
#                    GRAPHICS_BACKEND=vkd3d and dxvk lanes. Its dxvk/ is DXVK (with d7vk's ddraw), built as ARM64X and
#                    i386 by build-dxvk-macos.sh, with its submodules (dxbc-spirv, Vulkan and SPIR-V headers); its own
#                    scripts/fetch-sources.sh fetches the VKD3D-Proton and MoltenVK sources it patches, for
#                    build-vkd3d-proton.sh, stage-vkd3d-proton.sh and stage-moltenvk.sh
#   src/metalvr      MetalVR (metalsharp/MetalVR, branch main): the OpenXR runtime and streaming server for VR
#                    games, built and installed by build-metalvr.sh with MetalVR's own scripts, which fetch the
#                    OpenXR headers, ALVR and OpenComposite it builds against into src/metalvr/external
#   src/wine-x86_64  with `fetch-sources.sh x86_64` only: the x86_64 Wine (Wine 12.0-rc1 + WineForge + MetalSharp,
#                    branch source/wine-x86_64) that MetalSharp-Wine-x86_64.app is built from (docs/X86_64.md)
# Outside a git checkout, the branches are cloned instead. patches/ has the same changes as git
# patches against the upstream tags.
set -e
source ${0:A:h}/env.sh
if [[ -f $ROOT/.gitmodules ]] && git -C $ROOT rev-parse --git-dir >/dev/null 2>&1; then
  git -C $ROOT submodule update --init src/wine src/FEX src/winemetalgl src/mullion src/wfdxcompat src/lkd src/neptune src/d3dmetal-native src/metalvulkan src/metalvr
  [[ ${1:-} = x86_64 ]] && git -C $ROOT submodule update --init src/wine-x86_64
else
  REPO=${METALSHARP_WINE_REPO:-https://github.com/metalsharp/MetalSharp-Wine.git}
  clone() {  # clone <dir> <url> <branch>
    [[ -e $ROOT/src/$1/.git ]] && { echo "src/$1: already present"; return; }
    git clone --branch $3 --single-branch $2 $ROOT/src/$1
  }
  mkdir -p $ROOT/src
  clone wine $REPO source/wine
  clone FEX $REPO source/fex
  clone winemetalgl $REPO source/winemetalgl
  clone wfdxcompat $REPO source/wfdxcompat
  clone lkd $REPO source/lkd
  clone neptune $REPO source/neptune
  clone d3dmetal-native $REPO source/d3dmetal-native
  clone mullion https://github.com/aaf2tbz/mullion.git metalsharp-2.1-main
  clone metalvulkan https://github.com/metalsharp/MetalVulkan.git main
  clone metalvr https://github.com/metalsharp/MetalVR.git main
  [[ ${1:-} = x86_64 ]] && clone wine-x86_64 $REPO source/wine-x86_64
fi
git -C $ROOT/src/metalvulkan submodule update --init --recursive
git -C $ROOT/src/mullion submodule update --init --recursive   # nvapi and the DirectX headers: its meson.build stops without them
git -C $ROOT/src/FEX submodule update --init --recursive
git -C $ROOT/src/lkd submodule update --init --recursive
echo "sources ready in $ROOT/src"
