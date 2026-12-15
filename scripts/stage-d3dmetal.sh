#!/bin/zsh
# Apple's D3DMetal (Game Porting Toolkit 4.0 beta 4, the first with arm64 code) into install/share/metalsharp/runtime:
# the GRAPHICS_BACKEND=d3dmetal lane, which src/wine's ntdll loads from there (d3dmetal_loader.c).
# Apple's license allows distributing it unmodified and free of charge (docs/PROVENANCE.md): the files go in as Apple
# signed them, with its license and acknowledgements next to them and in share/licenses/d3dmetal.
#   stage-d3dmetal.sh [dir]   dir (or $D3DMETAL_ARM64, default downloads/d3dmetal-gptk4-beta4) has external/ and wine/,
#                             the redist/lib of "Evaluation environment for Windows games 4.0 beta 4.dmg" (in
#                             Game_Porting_Toolkit_4.0_beta_4.dmg, https://developer.apple.com/games/), with that
#                             image's License.rtf and Acknowledgements.rtf
# Without it nothing is staged, and the app has no D3DMetal lane.
set -e
source ${0:A:h}/env.sh
X=${1:-${D3DMETAL_ARM64:-$ROOT/downloads/d3dmetal-gptk4-beta4}}
NAME=d3dmetal-gptk4-beta4
O=$ROOT/install/share/metalsharp/runtime/$NAME
L=$ROOT/install/share/licenses/d3dmetal
if [[ ! -d $X/external/D3DMetal.framework ]]; then
  echo "stage-d3dmetal: no $X (Apple's Game Porting Toolkit 4.0 beta 4): the app goes without the D3DMetal lane" >&2
  rm -rf $O $L
  exit 0
fi
fail() { echo "stage-d3dmetal: $*" >&2; exit 1; }
for f in License.rtf Acknowledgements.rtf; do
  [[ -f $X/$f ]] || fail "no $X/$f: Apple's license requires its notices with the files"
done
for f in external/D3DMetal.framework/Versions/A/D3DMetal external/libd3dshared.dylib; do
  [[ " $(lipo -archs $X/$f 2>/dev/null) " == *" arm64 "* ]] || fail "$X/$f has no arm64 code (it is an earlier Game Porting Toolkit's)"
  codesign --verify --strict -R='anchor apple' $X/$f 2>/dev/null || fail "$X/$f is not as Apple signed it"
done
# CrossArchitecture, Apple's x86_64 emulator (METALSHARP_CROSSARCHITECTURE=1)
for f in external/CrossArchitecture.framework wine/aarch64-unix/libcrossarchitecture.so; do
  codesign --verify --strict -R='anchor apple' $X/$f 2>/dev/null || fail "$X/$f is missing or not as Apple signed it"
done
rm -rf $O $L; mkdir -p $O/wine $L
# the arm64 Wine's modules; the x86_64 ones (wine/x86_64-*) are the x86_64 app's
ditto --noqtn $X/external $O/external
for d in aarch64-unix aarch64-windows; do ditto --noqtn $X/wine/$d $O/wine/$d; done
for f in License.rtf Acknowledgements.rtf; do cp $X/$f $O/; cp $X/$f $L/; done
# owner-writable: Apple's image is read-only, and an app holding read-only folders can't be replaced or removed
chmod -R u+w $O $L
codesign --verify --strict -R='anchor apple' $O/external/D3DMetal.framework $O/external/libd3dshared.dylib
echo "d3dmetal: $(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' \
  $O/external/D3DMetal.framework/Versions/A/Resources/Info.plist), $(du -sh $O | cut -f1)"
