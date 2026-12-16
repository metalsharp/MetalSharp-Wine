#!/bin/zsh
# MetalCL (OpenCL 3.1 on Metal, metalsharp/MetalCL) for both Wines: downloads its release's Wine packages, checks them
# against the SHA-256s below, and unpacks them into deps/metalcl/{arm64,x86_64}, where package.sh and
# package-x86_64.sh (METALCL=deps/metalcl/x86_64) take it from. scripts/metalcl-prefix.sh makes it a prefix's OpenCL.
#   stage-metalcl.sh
set -e
source ${0:A:h}/env.sh
VERSION=1.0.2
typeset -A SHA256=(
  arm64  e2fdcd2d95f1c6b9f632ab73fec0370ced40301ec16b0c9e947961af32990011
  x86_64 dbc02e98da08f6cbc6bfe668a5b16936c223550a0e24a99875355266693d208f
)
O=$ROOT/deps/metalcl
for arch in arm64 x86_64; do
  f=metalcl-$VERSION-wine-$arch.tar.gz
  mkdir -p $ROOT/downloads/metalcl
  t=$ROOT/downloads/metalcl/$f
  if [[ ! -f $t ]]; then
    curl -fsSL -o $t.part https://github.com/metalsharp/MetalCL/releases/download/v$VERSION/$f
    mv $t.part $t
  fi
  [[ $(shasum -a 256 $t | cut -d' ' -f1) == $SHA256[$arch] ]] || { echo "stage-metalcl: $f does not have the SHA-256 in this script" >&2; rm -f $t; exit 1; }
  rm -rf $O/$arch; mkdir -p $O/$arch
  tar -xzf $t -C $O/$arch --strip-components 1
  echo "metalcl: $O/$arch ($(cat $O/$arch/VERSION))"
done
