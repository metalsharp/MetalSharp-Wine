#!/bin/zsh
# MetalCL (OpenCL 3.1 on Metal, metalsharp/MetalCL) for both Wines: downloads its release's Wine packages, checks them
# against the SHA-256s below, and unpacks them into deps/metalcl/{arm64,x86_64}, where package.sh and
# package-x86_64.sh (METALCL=deps/metalcl/x86_64) take it from. scripts/metalcl-prefix.sh makes it a prefix's OpenCL.
#   stage-metalcl.sh
set -e
source ${0:A:h}/env.sh
VERSION=1.1.0
typeset -A SHA256=(
  arm64  29fcf4be8b06431cda60f5896288e1051ca4ece3254c652c8b7e996ee5e800d4
  x86_64 6036676d59be396eebbeae53ce168308f9fdb2c8ee2f5be44dd0bb7951595d29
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
