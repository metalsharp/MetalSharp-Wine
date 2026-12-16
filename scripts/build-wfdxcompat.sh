#!/bin/zsh
# Build WFDXCompat (src/wfdxcompat) as ARM64EC and install it as install/lib/wfdxcompat, where
# WFDXCOMPAT_RUNTIME_DIR points by default. ntdll (dlls/ntdll/wfdxcompat_loader.c) loads
#   wfdx-launchers-v1.dll, the Rockstar launcher companion, into Launcher.exe and
#     SocialClubHelper.exe when they run on Mullion
#   d3d11.dll, the D3D11 frontend, in front of D3DMetal's d3d11, which it loads through the
#     wfdxbackend-d3d11.dll placeholder
set -e
source ${0:A:h}/env.sh
unset CFLAGS CXXFLAGS OBJCFLAGS LDFLAGS CPPFLAGS CC CXX OBJC  # macOS flags would reach the PE cross compiler
W=$ROOT/src/wfdxcompat
R=$ROOT/install/lib/wfdxcompat
TOOLCHAIN=$MINGW WINEBUILD=$ROOT/src/wine/tools/winebuild/winebuild sh $W/build-arm64ec.sh
rm -rf $R; mkdir -p $R/aarch64-windows
for f in wfdx-launchers-v1.dll d3d11.dll wfdxbackend-d3d11.dll; do
  cp $W/lib/wfdxcompat/aarch64-windows/$f $R/aarch64-windows/
done
cp $W/LICENSE $R/LICENSE
echo "WFDXCompat $(git -C $W rev-parse --short HEAD)" > $R/VERSION
echo "wfdxcompat: $R ($(cat $R/VERSION))"
