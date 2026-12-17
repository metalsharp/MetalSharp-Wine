#!/bin/bash
# Builds MetalSharp-Wine-x86_64.app: the regular build's x86_64 runtime (Wine 12.0-rc1 under Rosetta) as one signed
# app, as MetalSharp-Wine.app is for the FEX build. Its layout is the x86_64 install's:
#
#   Contents/MacOS, bin -> MacOS       runtime/wine/bin's Mach-O programs (wine, wineserver, tools)
#   Contents/lib, share, include       runtime/wine/{lib,share,include}; lib/dxmt is Mullion's lane
#   Contents/share/metalsharp/
#     wine-bin/                        runtime/wine/bin's scripts (metalsharp-wine, ...), which a facade installs
#     etc/                             runtime/wine/etc: dxmt.conf, mullion.conf, vkd3d.conf, dxvk.conf, vulkan/icd.d
#     runtime/<name>                   ~/.metalsharp/runtime/<name>: host, d3dmetal-gptk4-beta4, d3dmetal-gptk3, wfdxcompat,
#                                      wfdxcompat-agility, mono-x86, mono-arm64, dxvk-1.10.3, goldberg, shims, fnalibs,
#                                      fna-kickstart, faudio, steam-bridge, launchers, metalsharp-backend
#     vkd3d/{vkd3d-proton,dxvk}        ~/.metalsharp/vkd3d/...: the VKD3D lane, D3D12 to D3D8 on MoltenVK, whose
#                                      WINEDLLPATH is vkd3d-proton/x86_64-windows then dxvk/x86_64-windows
#     scripts/tools, shader-cache      ~/.metalsharp/scripts/tools, ~/.metalsharp/shader-cache
#     steam/                           the Steam installer and CEF wrapper (metalsharp-steam)
#     assets/                          the asset bundle's other trees (gptk, sdl3, xna, unity-mono, prebuilt-launchers)
#     graphics/{d3dmetal,external}     the graphics bundle's D3DMetal lane files
#     bundle-manifest.tsv              the bundles release's manifest
#   Contents/lib, lib/gstreamer-1.0,   GStreamer and FFmpeg (MEDIA: deps/prefix-x86_64 of MetalSharp Wine's
#     libexec/gstreamer-1.0            build-deps-x86_64.sh), which winegstreamer.so and winedmo.so link and the
#                                      bundles never carried
#
# from the bundles release (metalsharp/MetalSharp, tag bundles) with these upgrades:
#   lib/dxmt                Mullion (x86_64 and i386 PE, x86_64 unix side), in place of DXMT 0.80
#   vkd3d/vkd3d-proton      the VKD3D lane's D3D12 half: MetalVulkan's release d3d12/d3d12core, with its DXVK's
#                           dxgi/d3d11/d3d10core (the lane's DXGI), and the NGX core and NVAPI (DLSS on MetalFX)
#   vkd3d/dxvk              its D3D11 to D3D8 half: MetalVulkan's DXVK packages (x86_64 and i386), with the same NGX core
#                           and NVAPI
#   MoltenVK                MetalVulkan's universal MoltenVK, Metal Shader Converter and dxbcconverter
#   d3dmetal-gptk4-beta4    D3DMetal from Game Porting Toolkit 4.0 beta 4, Apple-signed and kept so: the D3DMetal lane
#                           (with DLSS on MetalFX) on macOS 27 and later
#   d3dmetal-gptk3          D3DMetal from Game Porting Toolkit 3.0 (its evaluation environment's redist), Apple-signed and
#                           kept so: the D3DMetal lane below macOS 27, which the backend picks by the host's version
#
# Every Mach-O is signed with SIGN_IDENTITY (hardened runtime), inside out, except Apple-signed code (D3DMetal,
# libd3dshared, Metal Shader Converter), which keeps Apple's signature.
#
#   BUNDLES=<dir with the bundles release's .tar.zst> MULLION=<lib/dxmt> DXVK=<dxvk-macos-vX-x86_64 release dir>
#   DXVK_I386=<dxvk-macos-vX-i386 release dir> VKD3D=<vkd3d-proton-vX-x86_64 release dir> MOLTENVK=<moltenvk-vX-universal dir> NGX=<x86_64 nvngx/nvapi64 dir>
#   WFDXCOMPAT_X86_64=<source/wfdxcompat lib/wfdxcompat/x86_64-windows>: the D3D11 frontend for D3DMetal and the
#   Rockstar Games Launcher's companion on Mullion
#   WINE_INSTALL=<install of src/wine-x86_64 from build-wine-x86_64.sh>: the Wine, which replaces the bundle's (its
#   programs, lib/wine, share/wine and include/wine); the bundle keeps only what its Wine didn't build, such as the
#   libraries the unix side loads (lib/wine/x86_64-unix/*.dylib) and MetalSharp's mscompatdb.so
#   [or, for a Wine of the bundle's version only: WINE_BUILD=<the x86_64 Wine's build tree> WINE_MODULES="ntdll win32u
#   ..." (modules rebuilt there, which replace the bundle's; server for the wineserver)]
#   [WFDX_SRC=<src/wfdxcompat>: WFDXCompat's license, by default the submodule]
#   [METALCL=<deps/metalcl/x86_64>: MetalCL, OpenCL 3.1 on Metal (scripts/stage-metalcl.sh)]
#   WINEMETALGL=<install-x86_64/winemetalgl> VCRUN_X64=<Microsoft's x64 VC++ runtime DLLs> DEPS_SRC=<deps/src-x86_64:deps/src> LICENSES_EXTRA=<dir of license folders> (share/licenses)
#   PREFIX_FILES=<install/ of build-all.sh's fonts, shader-compilers and addons steps> (default: install/): what wine.inf
#   copies into every prefix (Liberation as arial/times/cour .ttf, Microsoft's x64 and x86 shader compilers), the
#   SDL_GameControllerDB winebus loads, and their licenses
#   [ZINK=<install-x86_64/zink, from build-zink.sh x86_64>: OpenGL on Zink with SharpGL_Switch=1]
#   [KOSMICKRISP=<install-x86_64/kosmickrisp, from build-kosmickrisp.sh x86_64>: Vulkan on KosmicKrisp with SharpVK_Switch=1]
#   [METALVR=<MetalSharp Wine's install/ after build-metalvr.sh: bin/metalvrd and lib/metalvr>: VR, as in MetalSharp-Wine.app]
#   D3DMETAL=<GPTK 4.0 beta 4: dir with external/ and wine/, as stage-d3dmetal.sh takes it> D3DMETAL_GPTK3=<GPTK 3.0: the same, from redist/lib> MEDIA=<x86_64 GStreamer/FFmpeg prefix> SIGN_IDENTITY="Developer ID Application: ..." \
#   VERSION=<the MetalSharp Wine release, e.g. 5.1> [TIMESTAMP=1: secure timestamps, which notarization needs] \
#   [WINE_MONO_X86=<wine-mono-11.3.99-x86.tar.xz>: else downloaded] \
#     scripts/package-x86_64.sh <output dir>
set -euo pipefail

OUT_DIR=${1:?usage: package-x86_64.sh <output dir>}
HERE=$(cd "$(dirname "$0")" && pwd)
# the x86_64 Wine's source (its licenses, and the commit the app names): the src/wine-x86_64 submodule
WINE_SRC=${WINE_SRC:-$HERE/../src/wine-x86_64}
: "${BUNDLES:?} ${WFDXCOMPAT_X86_64:?} ${MULLION:?} ${DXVK:?} ${DXVK_I386:?} ${VKD3D:?} ${MOLTENVK:?} ${NGX:?} ${D3DMETAL:?} ${D3DMETAL_GPTK3:?} ${MEDIA:?}"
IDENTITY=${SIGN_IDENTITY:--}
VERSION=${VERSION:?set VERSION to the MetalSharp Wine release it ships in, e.g. 5.1}
BUNDLE_ID=${BUNDLE_ID:-com.metalsharp.wine.x86_64}
ICON=MetalSharp-Wine
WORK="$OUT_DIR/.work"
APP="$OUT_DIR/MetalSharp-Wine-x86_64.app"
C="$APP/Contents"
M="$C/share/metalsharp"

need() { [ -e "$1" ] || { echo "missing: $1" >&2; exit 1; }; }
BUNDLE_NAMES=(metalsharp-runtime metalsharp-graphics-dll metalsharp-assets metalsharp-scripts-tools metalsharp-steam
              fnalibs goldberg)
for f in "${BUNDLE_NAMES[@]}"; do need "$BUNDLES/$f.tar.zst"; done
need "$MULLION/x86_64-unix/winemetal.so"
need "$DXVK/x86_64-windows/dxgi.dll"
need "$DXVK_I386/i386-windows/d3d9.dll"
need "$VKD3D/x86_64-windows/d3d12core.dll"
PREFIX_FILES=${PREFIX_FILES:-$HERE/../install}
for f in arial arialbd ariali arialbi times timesbd timesi timesbi cour courbd couri courbi; do
  need "$PREFIX_FILES/share/wine/fonts/$f.ttf"
done
for f in x64/d3dcompiler_47.dll x64/dxcompiler.dll x64/dxil.dll x86/dxcompiler.dll x86/dxil.dll; do
  need "$PREFIX_FILES/share/wine/shadercompilers/$f"
done
need "$HERE/../resources/appcompat.env"
need "$MOLTENVK/libMoltenVK.dylib"
need "$NGX/nvngx.dll"
need "$D3DMETAL/external/D3DMetal.framework"
need "$D3DMETAL/wine/x86_64-windows/nvngx-on-metalfx.dll"
need "$D3DMETAL_GPTK3/external/D3DMetal.framework"
need "$D3DMETAL_GPTK3/wine/x86_64-windows/nvngx-on-metalfx.dll"
need "$MEDIA/lib/libgstreamer-1.0.0.dylib"
need "$MEDIA/lib/libavcodec.61.dylib"

# --- the bundles, unpacked ------------------------------------------------------------------------------------------
rm -rf "$WORK" "$APP"
mkdir -p "$WORK"
for f in "${BUNDLE_NAMES[@]}"; do
  mkdir -p "$WORK/$f"
  zstd -dc "$BUNDLES/$f.tar.zst" | tar -xf - -C "$WORK/$f"
done
RT="$WORK/metalsharp-runtime/runtime"
GX="$WORK/metalsharp-graphics-dll/Graphics/dll"
AS="$WORK/metalsharp-assets/assets"
xattr -crs "$WORK" 2>/dev/null || true

# --- the Wine root --------------------------------------------------------------------------------------------------
mkdir -p "$C/MacOS" "$M/wine-bin"
for f in "$RT/wine/bin/"*; do
  if file -b "$f" | grep -q Mach-O; then cp -p "$f" "$C/MacOS/"; else cp -p "$f" "$M/wine-bin/"; fi
done
ln -s MacOS "$C/bin"
# Wine finds its tools and libraries from its own path: bin/../lib, bin/../share
cp -Rp "$RT/wine/lib" "$RT/wine/share" "$RT/wine/include" "$C/"
rm -rf "$C/lib64"  # empty in the bundle

# The x86_64 Wine (src/wine-x86_64) in place of the bundle's: first the bundle's own Wine goes, its programs, its
# builtin PE modules (which carry Wine's "Wine builtin DLL" mark), its unix modules and import libraries, and
# share/wine's generated files; what Wine didn't build stays (the dylibs the unix side loads, mscompatdb.so, DXVK's
# files). Then the install's Wine goes over it.
is_wine_builtin() { [ "$(dd if="$1" bs=1 skip=64 count=16 2>/dev/null)" = "Wine builtin DLL" ]; }
if [ -n "${WINE_INSTALL:-}" ]; then
  need "$WINE_INSTALL/bin/wine"
  for f in "$WINE_INSTALL/bin/"*; do
    if file -b "$f" | grep -q Mach-O; then cp -p "$f" "$C/MacOS/"; fi
  done
  for a in x86_64-windows i386-windows; do
    for f in "$C/lib/wine/$a/"*; do
      case $f in *.a) rm -f "$f"; continue ;; esac
      [ -f "$f" ] && is_wine_builtin "$f" && rm -f "$f"
    done
  done
  for f in "$C/lib/wine/x86_64-unix/"*; do
    case $(basename "$f") in mscompatdb.so|lib*.dylib|x87sidecar) ;; *.so|*.so.*) rm -f "$f" ;; esac
  done
  rm -rf "$C/share/wine/fonts" "$C/share/wine/nls" "$C/include/wine"
  cp -Rp "$WINE_INSTALL/lib/wine/." "$C/lib/wine/"
  cp -Rp "$WINE_INSTALL/share/wine/." "$C/share/wine/"
  if [ -f "$WINE_INSTALL/lib/wine/x86_64-unix/libmetalsharp-cache.dylib" ]; then
    mkdir -p "$C/share/licenses"
    cp -Rp "$WINE_INSTALL/share/licenses/d3dmetal-cache" "$C/share/licenses/"
  fi
  mkdir -p "$C/include" && cp -Rp "$WINE_INSTALL/include/wine" "$C/include/"
elif [ -n "${WINE_BUILD:-}" ]; then
  for m in ${WINE_MODULES:-}; do
    if [ "$m" = server ]; then cp -p "$WINE_BUILD/server/wineserver" "$C/MacOS/wineserver"; continue; fi
    if [ "$m" = loader ]; then cp -p "$WINE_BUILD/loader/wine" "$C/MacOS/wine"; continue; fi
    name=${m%.drv}; found=0
    for a in x86_64-windows i386-windows; do
      for f in "$WINE_BUILD/dlls/$m/$a/$m" "$WINE_BUILD/dlls/$m/$a/$m.dll"; do
        [ -f "$f" ] && { cp -p "$f" "$C/lib/wine/$a/"; found=1; break; }
      done
    done
    [ -f "$WINE_BUILD/dlls/$m/$name.so" ] && { cp -p "$WINE_BUILD/dlls/$m/$name.so" "$C/lib/wine/x86_64-unix/"; found=1; }
    [ $found = 1 ] || { echo "no build of $m in $WINE_BUILD" >&2; exit 1; }
  done
fi

# GStreamer (winegstreamer.so) and FFmpeg (winedmo.so): their libraries in lib, GStreamer's plugins in
# lib/gstreamer-1.0 and its plugin scanner in libexec/gstreamer-1.0, where GStreamer looks relative to libgstreamer
for f in "$MEDIA"/lib/*.dylib; do cp -P "$f" "$C/lib/"; done
mkdir -p "$C/lib/gstreamer-1.0" "$C/libexec/gstreamer-1.0"
cp -P "$MEDIA"/lib/gstreamer-1.0/*.dylib "$C/lib/gstreamer-1.0/"
cp -p "$MEDIA"/libexec/gstreamer-1.0/gst-plugin-scanner "$C/libexec/gstreamer-1.0/"
# winegstreamer.so names libintl.dylib bare
[ -e "$C/lib/libintl.dylib" ] || ln -s libintl.8.dylib "$C/lib/libintl.dylib"

# etc: the runtime's, with the conf files MetalSharp keeps per lane. dxmt.conf stays for older MetalSharp builds.
cp -Rp "$RT/wine/etc" "$M/etc"
# The bundle's etc/etc is a stale copy nothing reads: Vulkan ICD files for Homebrew's MoltenVK and another machine's
# home folder. MetalSharp uses etc/vulkan/icd.d (relative to the runtime) and etc/mscompatdb_rules.toml.
rm -rf "$M/etc/etc"
cp -p "$AS/wine/etc/dxmt.conf" "$M/etc/dxmt.conf"
cp -p "$HERE/x86_64/mullion.conf" "$HERE/x86_64/vkd3d.conf" "$HERE/x86_64/dxvk.conf" "$M/etc/"

# --- graphics lanes -------------------------------------------------------------------------------------------------
mark_builtin() {  # marks PE files as Wine builtins, which Wine loads from its DLL path in place of System32's
  python3 -I - "$@" <<'PY'
import struct, sys
for path in sys.argv[1:]:
    with open(path, "r+b") as f:
        header = f.read(64)
        assert header[:2] == b"MZ" and struct.unpack_from("<I", header, 60)[0] >= 96, path
        f.seek(64)
        f.write(b"Wine builtin DLL".ljust(32, b"\0"))
PY
}

# Mullion as the DXMT lane, and as Wine's own winemetal (the PE and unix halves must match)
rm -rf "$C/lib/dxmt"
cp -Rp "$MULLION" "$C/lib/dxmt"
printf '{"schema":"metalsharp-dxmt-runtime-v1","version":"%s","source":"bundled:MetalSharp-Wine-x86_64.app"}' \
  "$(sed -n 's/^Mullion \([0-9a-f]*\).*/mullion-\1/p' "$MULLION/VERSION")" > "$C/lib/dxmt/metalsharp-dxmt-runtime.json"
cp -p "$MULLION/x86_64-windows/winemetal.dll" "$C/lib/wine/x86_64-windows/winemetal.dll"
# NGX loads a core only if System32's nvngx.dll is signed by a certificate the game's DXGI trusts (Mullion's and
# DXVK's both trust Mullion NGX, MetalVulkan's CI key), then Wine loads the lane's own core by name. The
# NGX core and NVAPI (NGX: MetalVulkan's x86_64 release, Wine builtins, signed by its CI) are Wine builtins,
# which wineboot puts in every prefix's System32 (wine.inf); without them System32 has only a placeholder
cp -p "$NGX/nvngx.dll" "$NGX/nvapi64.dll" "$C/lib/wine/x86_64-windows/"
cp -p "$MULLION/i386-windows/winemetal.dll" "$C/lib/wine/i386-windows/winemetal.dll"
cp -p "$MULLION/x86_64-unix/winemetal.so" "$C/lib/wine/x86_64-unix/winemetal.so"

# The VKD3D lane, D3D12 to D3D8 on MoltenVK, from MetalVulkan's release as it is.
# Its D3D12 half: VKD3D-Proton's d3d12/d3d12core, DXVK's DXGI (and d3d11/d3d10core, which the backend stages
# from here too), DLSS's NGX core and NVAPI
L="$M/vkd3d/vkd3d-proton"
mkdir -p "$L/x86_64-windows"
cp -p "$VKD3D/x86_64-windows/d3d12.dll" "$VKD3D/x86_64-windows/d3d12core.dll" "$L/x86_64-windows/"
cp -p "$DXVK/x86_64-windows/dxgi.dll" "$DXVK/x86_64-windows/d3d11.dll" "$DXVK/x86_64-windows/d3d10core.dll" \
  "$L/x86_64-windows/"
cp -p "$NGX/nvngx.dll" "$NGX/nvapi64.dll" "$L/x86_64-windows/"
mark_builtin "$L/x86_64-windows/nvngx.dll" "$L/x86_64-windows/nvapi64.dll"
for f in "$VKD3D"/LICENSE* "$VKD3D"/SHA256SUMS "$VKD3D"/licenses; do [ -e "$f" ] && cp -Rp "$f" "$L/"; done

# Its D3D11 to D3D8 half: DXVK (x86_64 and i386) with the same NGX core and NVAPI, and the bundle's D3D9
# MoltenVK settings
L="$M/vkd3d/dxvk"
mkdir -p "$L/x86_64-windows" "$L/i386-windows"
cp -p "$DXVK"/x86_64-windows/*.dll "$L/x86_64-windows/"
cp -p "$DXVK_I386"/i386-windows/*.dll "$L/i386-windows/"
cp -p "$NGX/nvngx.dll" "$NGX/nvapi64.dll" "$L/x86_64-windows/"
mark_builtin "$L/x86_64-windows/nvngx.dll" "$L/x86_64-windows/nvapi64.dll"
cp -p "$GX/dxvk/dxvk.conf" "$L/dxvk.conf"
for f in "$DXVK"/LICENSE "$DXVK"/LICENSE.dxbc-spirv "$DXVK"/SHA256SUMS; do [ -e "$f" ] && cp -p "$f" "$L/"; done
# Wine loads the lane by itself for GRAPHICS_BACKEND=vkd3d (ntdll's VKD3D lane resolver, as on MetalSharp Wine), from
# its builtin path, which takes only DLLs with Wine's builtin marker
mark_builtin "$M"/vkd3d/vkd3d-proton/x86_64-windows/*.dll "$L"/x86_64-windows/*.dll "$L"/i386-windows/*.dll
basename "$DXVK" | sed -E 's/^dxvk(-macos)?-(.*)-x86_64$/DXVK \2 (MetalVulkan)/' > "$L/VERSION"
# The lane's ddraw.dll (D3D7, 6, 5 and 3, d7vk's) passes DirectDraw itself on to Wine's own ddraw, which it loads as
# ddraw_.dll: a copy that wineboot installs into the prefix like any builtin, and that ntdll does not give the
# lane's ddraw.dll (is_d7vk_proxy_file())
for a in x86_64-windows i386-windows; do
  need "$C/lib/wine/$a/ddraw.dll"
  cp -p "$C/lib/wine/$a/ddraw.dll" "$C/lib/wine/$a/ddraw_.dll"
done

# MoltenVK: one universal build, its Metal Shader Converter and DXBC converter next to it; the VKMT lane's
# directory points at the same files
U="$C/lib/wine/x86_64-unix"
rm -f "$U/libMoltenVK.dylib" "$U/libMoltenVK.1.dylib"
cp -p "$MOLTENVK/libMoltenVK.dylib" "$U/libMoltenVK.1.dylib"
ln -s libMoltenVK.1.dylib "$U/libMoltenVK.dylib"
# winevulkan opens libMoltenVK.dylib or libvulkan.dylib (SONAME_LIBVULKAN, as its tree was configured), and the bundle
# has libvulkan.dylib as an older x86_64-only MoltenVK without geometry shaders: every Vulkan lane takes this MoltenVK
rm -f "$U/libvulkan.dylib"
ln -s libMoltenVK.1.dylib "$U/libvulkan.dylib"
for f in libmetalirconverter.dylib libdxbcconverter.dylib; do
  [ -f "$MOLTENVK/$f" ] && ditto "$MOLTENVK/$f" "$U/$f"
done
V="$C/lib/moltenvk-vkmt"
rm -f "$V/libMoltenVK.dylib" "$V/libMoltenVK.1.dylib"
ln -s ../wine/x86_64-unix/libMoltenVK.1.dylib "$V/libMoltenVK.dylib"
ln -s ../wine/x86_64-unix/libMoltenVK.1.dylib "$V/libMoltenVK.1.dylib"
for f in libmetalirconverter.dylib libdxbcconverter.dylib; do
  [ -f "$U/$f" ] && ln -s "../wine/x86_64-unix/$f" "$V/$f"
done

# SDL2 for winebus (controllers), as setup links it: the universal SDL2 from the shims. winebus.so dlopens it by name
# from lib/wine/x86_64-unix (its only rpath is @loader_path/), as it does FreeType and GnuTLS there: without the link
# there, SDL loads only when the launcher's DYLD_FALLBACK_LIBRARY_PATH has lib/, and pads have no XInput
ln -sf ../share/metalsharp/runtime/shims/libSDL2-2.0.0.dylib "$C/lib/libSDL2-2.0.0.dylib"
ln -sf ../../libSDL2-2.0.0.dylib "$C/lib/wine/x86_64-unix/libSDL2-2.0.0.dylib"

# --- ~/.metalsharp/runtime/<name> -----------------------------------------------------------------------------------
R="$M/runtime"
mkdir -p "$R"
cp -Rp "$RT/host" "$RT/launchers" "$R/"
cp -p "$RT/metalsharp-backend" "$R/"
# Apple's external/ whole, and the x86_64 Wine's modules; the arm64 ones (wine/aarch64-*) are the arm64 app's
mkdir -p "$R/d3dmetal-gptk4-beta4/wine"
ditto --noqtn "$D3DMETAL/external" "$R/d3dmetal-gptk4-beta4/external"
for d in x86_64-unix x86_64-windows; do ditto --noqtn "$D3DMETAL/wine/$d" "$R/d3dmetal-gptk4-beta4/wine/$d"; done
for f in License.rtf Acknowledgements.rtf; do cp -p "$D3DMETAL/$f" "$R/d3dmetal-gptk4-beta4/"; done
ditto "$D3DMETAL_GPTK3" "$R/d3dmetal-gptk3"
# Apple's license and acknowledgements for D3DMetal (Game Porting Toolkit), shipped unmodified and Apple-signed, also
# where every other component's license is
mkdir -p "$C/share/licenses/d3dmetal"
for f in License.rtf Acknowledgements.rtf; do [ -f "$D3DMETAL/$f" ] && cp -p "$D3DMETAL/$f" "$C/share/licenses/d3dmetal/"; done
mkdir -p "$C/share/licenses/d3dmetal/gptk3"
for f in License.rtf Acknowledgements.rtf; do [ -f "$D3DMETAL_GPTK3/$f" ] && cp -p "$D3DMETAL_GPTK3/$f" "$C/share/licenses/d3dmetal/gptk3/"; done
cp -Rp "$GX/wfdxcompat" "$GX/wfdxcompat-agility" "$R/"
# WFDXCompat's D3D11 frontend for D3DMetal and the launcher companion (source/wfdxcompat, build.sh:
# lib/wfdxcompat/x86_64-windows), over the graphics bundle's WFDXCompat, which predates both. ntdll runs the
# Rockstar Games Launcher on Mullion with this companion (INTERPOSE | NATIVE_D3D10), as the arm64 build does.
for f in d3d11.dll wfdxbackend-d3d11.dll wfdx-launchers-v1.dll; do
  need "$WFDXCOMPAT_X86_64/$f"
  cp -p "$WFDXCOMPAT_X86_64/$f" "$R/wfdxcompat/x86_64-windows/$f"
done
for d in mono-x86 mono-arm64 dxvk-1.10.3 goldberg shims fnalibs fna-kickstart faudio; do cp -Rp "$AS/$d" "$R/$d"; done
need "$R/shims/libSDL2-2.0.0.dylib"   # winebus's, linked above
# fnalibs' SDL2-linked FNA3D, FAudio, theorafile and FMOD (the fnalibs bundle) over the asset bundle's
cp -Rp "$WORK/fnalibs/fnalibs/." "$R/fnalibs/"
mkdir -p "$R/steam-bridge"
cp -p "$R/shims/libsteam_api.dylib" "$R/steam-bridge/libsteam_api.dylib"
cp -Rp "$AS/shader-cache" "$M/shader-cache"
mkdir -p "$M/scripts" "$M/assets"
cp -Rp "$WORK/metalsharp-scripts-tools/scripts/tools" "$M/scripts/tools"
# a developer's test targets (game paths on the machine that made the bundle), which nothing in MetalSharp reads
rm -f "$M/scripts/tools/configs/proof-targets.json"
cp -Rp "$WORK/metalsharp-steam/steam" "$M/steam"
for d in gptk sdl3 xna unity-mono prebuilt-launchers; do [ -d "$AS/$d" ] && cp -Rp "$AS/$d" "$M/assets/$d"; done
# the asset bundle's GPTK copy links its unix modules to ../../external, one level too far up
for f in "$M/assets/gptk/x86_64-unix/"*; do
  [ -L "$f" ] && [ ! -e "$f" ] && ln -sfn ../external/libd3dshared.dylib "$f"
done
# the goldberg bundle's steamclient next to the asset bundle's steam_api DLLs (newer than the goldberg bundle's,
# and the ones setup installs); the goldberg bundle's own steam_api DLLs stay in assets/goldberg-bundle
cp -Rp "$WORK/goldberg/steamclient" "$R/goldberg/steamclient"
cp -Rp "$WORK/goldberg" "$M/assets/goldberg-bundle"
mkdir -p "$M/graphics"
cp -Rp "$GX/d3dmetal" "$GX/external" "$M/graphics/"
[ -f "$BUNDLES/metalsharp-bundle-manifest.tsv" ] && cp -p "$BUNDLES/metalsharp-bundle-manifest.tsv" "$M/bundle-manifest.tsv"

# --- relocatable: libraries named by their build machines' paths are found next to their users ----------------------
python3 -I "$HERE/x86_64/relocate-macho.py" "$C"
# The oldest macOS the release supports is 15.0: payloads linked on a newer macOS without a deployment target are held
# to it once the macOS 15 SDK shows they need nothing newer (macos-floor.py; signing below)
python3 -I "$HERE/macos-floor.py" --sdk "${MACOS15_SDK:?set MACOS15_SDK to a macOS 15 SDK (MacOSX15.x.sdk)}" --fix "$C"

# The app's main executable is Contents/MacOS/wine, whose signature is bound to the app's Info.plist; outside the app
# (the x86_64 install's runtime/wine/bin, laid out from it) that copy does not run. A copy signed on its own goes in
# wine-bin, which setup lays over runtime/wine/bin.
cp -p "$C/MacOS/wine" "$M/wine-bin/wine"

# --- the app --------------------------------------------------------------------------------------------------------
mkdir -p "$C/Resources"
# actool (the icon) comes with Xcode, not the command line tools
xcrun -f actool >/dev/null 2>&1 || export DEVELOPER_DIR=${DEVELOPER_DIR:-$HOME/Downloads/Xcode-beta.app/Contents/Developer}
xcrun actool "$HERE/x86_64/$ICON.icon" --compile "$C/Resources" --app-icon "$ICON" \
  --platform macosx --minimum-deployment-target 15.0 --output-partial-info-plist "$WORK/icon-partial.plist" >/dev/null
# Zink (OpenGL on Vulkan; ZINK: build-zink.sh x86_64's install-x86_64/zink), which ntdll serves for opengl32.dll in
# WineMetalGL's place with SharpGL_Switch=1
if [ -n "${ZINK:-}" ]; then
  rm -rf "$C/lib/zink"; cp -Rp "$ZINK" "$C/lib/zink"
fi
# KosmicKrisp (Vulkan on Metal; KOSMICKRISP: build-kosmickrisp.sh x86_64's install-x86_64/kosmickrisp): with
# SharpVK_Switch=1 win32u opens its Khronos loader (lib/kosmickrisp/libvulkan_loader.dylib) in MoltenVK's place
if [ -n "${KOSMICKRISP:-}" ]; then
  rm -rf "$C/lib/kosmickrisp"; cp -Rp "$KOSMICKRISP" "$C/lib/kosmickrisp"
fi

# WineMetalGL (OpenGL 1.0-4.6 on Metal; WINEMETALGL: MetalSharp Wine's build-winemetalgl-x86_64.sh output), the
# x86_64 Wine's default OpenGL as on MetalSharp Wine: its module in place of the bundle's and opengl32 forwarders in
# lib/winemetalgl, which ntdll serves for opengl32.dll
if [ -n "${WINEMETALGL:-}" ]; then
  cp -p "$WINEMETALGL"/wine/x86_64-windows/winemetalgl.dll "$C/lib/wine/x86_64-windows/"
  cp -p "$WINEMETALGL"/wine/i386-windows/winemetalgl.dll "$C/lib/wine/i386-windows/"
  cp -p "$WINEMETALGL"/wine/x86_64-unix/winemetalgl.so "$WINEMETALGL"/wine/x86_64-unix/libwinemetalgl.dylib "$C/lib/wine/x86_64-unix/"
  rm -rf "$C/lib/winemetalgl"; cp -Rp "$WINEMETALGL/lib" "$C/lib/winemetalgl"
fi

# MetalCL (OpenCL 3.1 on Metal; METALCL: scripts/stage-metalcl.sh's deps/metalcl/x86_64): its module beside Wine's,
# and its opencl.dll in lib/metalcl, which scripts/metalcl-prefix.sh puts in a prefix. Wine's own opencl.dll stays.
if [ -n "${METALCL:-}" ]; then
  for d in x86_64-windows i386-windows; do
    cp -p "$METALCL/wine-x86_64/$d/metalcl.dll" "$C/lib/wine/$d/"
    mkdir -p "$C/lib/metalcl/$d"; cp -p "$METALCL/wine-x86_64/$d/opencl.dll" "$C/lib/metalcl/$d/"
  done
  for f in metalcl.so libMetalCL.dylib libMetalCLCompiler.dylib; do cp -p "$METALCL/wine-x86_64/x86_64-unix/$f" "$C/lib/wine/x86_64-unix/"; done
  rm -rf "$C/share/licenses/metalcl"; mkdir -p "$C/share/licenses"
  cp -Rp "$METALCL/LICENSES" "$C/share/licenses/metalcl"
  cp -p "$METALCL/LICENSE" "$METALCL/VERSION" "$C/share/licenses/metalcl/"
fi

# MetalVR (METALVR: MetalSharp Wine's install/ after build-metalvr.sh), as on MetalSharp Wine: the OpenXR runtime and
# OpenComposite in lib/metalvr, x86_64 Windows code this Wine runs as it is, and metalvrd, which is arm64 like the
# Mac it runs on, beside the x86_64 Wine. scripts/metalvr-prefix.sh makes it a prefix's runtime
if [ -n "${METALVR:-}" ]; then
  need "$METALVR/bin/metalvrd"
  need "$METALVR/lib/metalvr/x86_64-windows/metalvr_openxr.dll"
  cp -p "$METALVR/bin/metalvrd" "$C/MacOS/metalvrd"
  rm -rf "$C/lib/metalvr"; cp -Rp "$METALVR/lib/metalvr" "$C/lib/metalvr"
fi

# Microsoft's x64 VC++ 2015-2022 runtime DLLs (VCRUN_X64, from vc_redist.x64.exe): prefixes shared with MetalSharp
# Wine hold the ARM64X ones its installer puts in under FEX, which this Wine cannot run; the backend swaps these in
# (ms_wine_fit_prefix_vcrun)
if [ -n "${VCRUN_X64:-}" ]; then
  mkdir -p "$M/redist/vcrun2022-x64" "$C/share/licenses/vcrun2022"
  cp -p "$VCRUN_X64"/*.dll "$VCRUN_X64"/VERSION "$M/redist/vcrun2022-x64/"
  [ -f "$VCRUN_X64/LICENSE.rtf" ] && cp -p "$VCRUN_X64/LICENSE.rtf" "$C/share/licenses/vcrun2022/"
fi

# Programs run from the x86_64 install's runtime/wine/bin/wine, outside any app bundle: winemac.drv shows them with
# share/wine/MetalSharp-Wine.icns in the Dock (MetalSharp Wine's fix), as the app's own programs show its icon
cp -p "$C/Resources/$ICON.icns" "$C/share/wine/$ICON.icns"
# Microsoft's Edge WebView2 Evergreen bootstrapper, unmodified (wine-x86_64 patch 0060): kernelbase runs it in a prefix
# the first time a program there loads WebView2Loader.dll, and it installs the WebView2 Runtime from Microsoft.
mkdir -p "$C/share/wine/webview2"
cp -p "$HERE/../resources/webview2/MicrosoftEdgeWebview2Setup.exe" "$C/share/wine/webview2/"
# Proton's per-game rules, as the FEX build ships them: ntdll applies them to the programs Steam starts (its [*] has
# DXVK_ENABLE_NVAPI=1, which DXVK's DLSS needs)
mkdir -p "$C/share/proton"
cp -p "$HERE/../resources/appcompat.env" "$C/share/proton/appcompat.env"
# What wine.inf copies into every prefix (FontFiles, ShaderCompilers.ntamd64 and .ntx86): Liberation as arial/times/cour
# .ttf for programs that open fonts by file name (Unity), and Microsoft's shader compilers (scripts/fetch-fonts.sh,
# scripts/stage-shader-compilers.sh), with their licenses
for f in arial arialbd ariali arialbi times timesbd timesi timesbi cour courbd couri courbi; do
  cp -p "$PREFIX_FILES/share/wine/fonts/$f.ttf" "$C/share/wine/fonts/"
done
mkdir -p "$C/share/wine/shadercompilers"
cp -Rp "$PREFIX_FILES/share/wine/shadercompilers/x64" "$PREFIX_FILES/share/wine/shadercompilers/x86" \
  "$C/share/wine/shadercompilers/"
[ -f "$PREFIX_FILES/share/wine/shadercompilers/VERSION" ] && cp -p "$PREFIX_FILES/share/wine/shadercompilers/VERSION" "$C/share/wine/shadercompilers/"
# SDL_GameControllerDB, which winebus loads before the registry's mappings (scripts/fetch-controllerdb.sh)
cp -p "$PREFIX_FILES/share/wine/gamecontrollerdb.txt" "$C/share/wine/"
for l in liberation-fonts dxc windows-sdk sdl-gamecontrollerdb; do
  [ -d "$PREFIX_FILES/share/licenses/$l" ] && mkdir -p "$C/share/licenses/$l" && cp -Rp "$PREFIX_FILES/share/licenses/$l/." "$C/share/licenses/$l/"
done
# Wine Mono 11.3.99 (Wine Mono's main at c019b64ba8; its x86 package, with the x86 and x86_64 runtimes), unpacked in
# share/wine/mono as the FEX build carries it (fetch-addons.sh). mscoree runs .NET programs on it, and wineboot upgrades
# a prefix's own older Wine Mono through its support package. WINE_MONO_X86 names the tarball if it is already here;
# otherwise it comes from MetalSharp Wine's wine-mono-11.3.99 release. Checked against that release's SHA256SUMS.
MONO_VERSION=11.3.99
MONO_TAR="${WINE_MONO_X86:-$WORK/wine-mono-$MONO_VERSION-x86.tar.xz}"
if [ ! -f "$MONO_TAR" ]; then
  mkdir -p "$(dirname "$MONO_TAR")"
  curl -fsSL -o "$MONO_TAR" \
    "https://github.com/metalsharp/MetalSharp-Wine/releases/download/wine-mono-$MONO_VERSION/wine-mono-$MONO_VERSION-x86.tar.xz"
fi
[ "$(shasum -a 256 "$MONO_TAR" | cut -d' ' -f1)" = 7414edf5784d3fd2632f8b936fcfca3c0cb10e476fb6ad30f7e9204526c255cb ] ||
  { echo "checksum mismatch: $MONO_TAR" >&2; exit 1; }
rm -rf "$C/share/wine/mono"
mkdir -p "$C/share/wine/mono"
tar -xf "$MONO_TAR" -C "$C/share/wine/mono"

# --- licenses: everything the app redistributes, in share/licenses (runtime/wine/share/licenses when installed) ----
#   DEPS_SRC: MetalSharp Wine's deps/src-x86_64 (what build-deps-x86_64.sh built: FFmpeg, GStreamer, GLib, ...) and
#   deps/src (the same projects' sources for the bundle's FreeType, GnuTLS, libpng, SDL2, MoltenVK, Vulkan loader...);
#   LICENSES_EXTRA: license folders with no source tree here (brotli, bzip2, DXC, Metal Shader Converter)
LIC="$C/share/licenses"
mkdir -p "$LIC"
license_from() {  # license_from <name> <source dir>: the source's license files into share/licenses/<name>
  local f
  mkdir -p "$LIC/$1"
  for f in "$2"/*; do
    case "$(basename "$f" | tr '[:upper:]' '[:lower:]')" in
      copying*|license*|licence*|lgpl*|gpl*|copyright*|notice*) [ -f "$f" ] && cp -p "$f" "$LIC/$1/" ;;
    esac
  done
  [ "$1" = freetype ] && cp -p "$2"/docs/FTL.TXT "$2"/docs/GPLv2.TXT "$LIC/$1/" 2>/dev/null
  return 0
}
LICENSED=(ffmpeg gettext glib gstreamer gstbase gstgood gstbad gstlibav libffi pcre2
          freetype gmp gnutls nettle libtasn1 libpng sdl2 moltenvk vkloader)
IFS=: read -r -a DEPS_DIRS <<< "${DEPS_SRC:-}"
for p in "${LICENSED[@]}"; do
  for d in "${DEPS_DIRS[@]}"; do
    s=$(ls -d "$d/$p"/*/ 2>/dev/null | head -1 || true)
    [ -n "$s" ] && { license_from "$p" "${s%/}"; break; }
  done
  [ -d "$LIC/$p" ] || echo "warning: no license source for $p" >&2
done
[ -n "${LICENSES_EXTRA:-}" ] && cp -R "$LICENSES_EXTRA"/. "$LIC/"
mkdir -p "$LIC/wine" "$LIC/zlib" "$LIC/mullion" "$LIC/dxvk-macos" "$LIC/vkd3d-proton" "$LIC/wfdxcompat"
# Wine (Wine 12.0-rc1 on WineForge's port, with MetalSharp's changes, LGPL-2.1-or-later), and NOTICES.md: the notices of the
# third-party code Wine imports
[ -n "${WINE_SRC:-}" ] && cp -p "$WINE_SRC/COPYING.LIB" "$WINE_SRC/LICENSE" "$WINE_SRC/AUTHORS" "$WINE_SRC/NOTICES.md" "$LIC/wine/"
# lsteamclient (WineForge's native Steam bridge, from Proton's lsteamclient with NotProton's macOS adaptations):
# its LICENSE is the Steamworks SDK license its Steam API headers come under; its sources keep their own notices
if [ -n "${WINE_SRC:-}" ] && [ -f "$WINE_SRC/dlls/lsteamclient/LICENSE" ]; then
  mkdir -p "$LIC/lsteamclient"
  cp -p "$WINE_SRC/dlls/lsteamclient/LICENSE" "$LIC/lsteamclient/"
fi
# WFDXCompat, WineForge's DirectX companion by Radim Vesely (LGPL-2.1-or-later): here and next to its runtime
WFDX_SRC=${WFDX_SRC:-$HERE/../src/wfdxcompat}
if [ -f "$WFDX_SRC/LICENSE" ]; then
  cp -p "$WFDX_SRC/LICENSE" "$LIC/wfdxcompat/"
  cp -p "$WFDX_SRC/LICENSE" "$M/runtime/wfdxcompat/LICENSE"
else
  echo "warning: no WFDXCompat license at $WFDX_SRC (WFDX_SRC)" >&2
fi
[ -n "${WINE_SRC:-}" ] && cp -p "$WINE_SRC/libs/zlib/LICENSE" "$LIC/zlib/"
cp -p "$MULLION/LICENSE" "$LIC/mullion/"
cp -p "$DXVK"/LICENSE* "$LIC/dxvk-macos/"
cp -p "$VKD3D"/LICENSE* "$LIC/vkd3d-proton/"
if [ -n "${METALVR:-}" ]; then
  mkdir -p "$LIC/metalvr"
  cp -Rp "$METALVR/lib/metalvr/LICENSE" "$METALVR/lib/metalvr/LICENSE.ALVR" "$METALVR/lib/metalvr/OpenComposite" "$LIC/metalvr/"
fi
chmod -R u+w "$LIC"
cat > "$C/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>$BUNDLE_ID</string>
  <key>CFBundleExecutable</key><string>wine</string>
  <key>CFBundleIconFile</key><string>$ICON</string>
  <key>CFBundleIconName</key><string>$ICON</string>
  <key>CFBundleName</key><string>MetalSharp Wine</string>
  <key>CFBundleDisplayName</key><string>MetalSharp Wine (x86_64)</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$VERSION</string>
  <key>CFBundleVersion</key><string>$VERSION</string>
  <key>CFBundleGetInfoString</key><string>MetalSharp Wine $VERSION (Wine 12.0-rc1, x86_64, Rosetta)</string>
  <key>LSArchitecturePriority</key><array><string>x86_64</string></array>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  <key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict></plist>
EOF

# Wine updates a prefix when wine.inf's modification time differs from the prefix's .update-timestamp: the bundles'
# files carry time 0, which would leave prefixes on a newer app's builtins never updated, so it is this build's time
touch "$C/share/wine/wine.inf"

# What it was made from
{
  echo "MetalSharp Wine $VERSION (x86_64)"
  echo "bundles: $(cd "$BUNDLES" && shasum -a 256 metalsharp-runtime.tar.zst metalsharp-graphics-dll.tar.zst \
    metalsharp-assets.tar.zst metalsharp-scripts-tools.tar.zst metalsharp-steam.tar.zst fnalibs.tar.zst \
    goldberg.tar.zst | tr '\n' ';')"
  echo "mullion: $(cat "$MULLION/VERSION")"
  echo "dxvk-macos: $(basename "$DXVK") $(shasum -a 256 "$DXVK/x86_64-windows/dxgi.dll" | cut -c1-12), $(basename "$DXVK_I386")"
  echo "vkd3d-proton: $(cat "$VKD3D/VERSION" 2>/dev/null || basename "$VKD3D")"
  echo "moltenvk: $(basename "$MOLTENVK")"
  [ -n "${METALVR:-}" ] && echo "metalvr: $(cat "$METALVR/lib/metalvr/VERSION")"
  if [ -n "${WINE_INSTALL:-}" ]; then echo "wine: $(git -C "$WINE_SRC" describe --always --dirty 2>/dev/null || echo built) (all of it)"
  elif [ -n "${WINE_BUILD:-}" ]; then echo "wine: $(git -C "$WINE_SRC" describe --always --dirty 2>/dev/null || echo rebuilt) ($WINE_MODULES)"; fi
  echo "media: $(ls "$MEDIA"/lib/libgstreamer-1.0.*.dylib | head -1 | xargs basename), $(ls "$MEDIA"/lib/libavcodec.*.*.dylib | head -1 | xargs basename)"
  echo "d3dmetal: $(/usr/libexec/PlistBuddy -c 'Print CFBundleShortVersionString' \
    "$D3DMETAL/external/D3DMetal.framework/Resources/Info.plist") (macOS 27 and later), $(/usr/libexec/PlistBuddy \
    -c 'Print CFBundleShortVersionString' "$D3DMETAL_GPTK3/external/D3DMetal.framework/Resources/Info.plist") (below)"
} > "$M/SOURCES.txt"

# --- signing --------------------------------------------------------------------------------------------------------
# Wine needs JIT-style memory and loads libraries the app did not sign (games' own); MetalSharp passes library paths
# and inserted libraries to it in the environment, which the hardened runtime otherwise strips.
ENT="$WORK/wine-x86_64.entitlements"
cat > "$ENT" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>com.apple.security.cs.allow-jit</key><true/>
  <key>com.apple.security.cs.allow-unsigned-executable-memory</key><true/>
  <key>com.apple.security.cs.disable-executable-page-protection</key><true/>
  <key>com.apple.security.cs.disable-library-validation</key><true/>
  <key>com.apple.security.cs.allow-dyld-environment-variables</key><true/>
</dict></plist>
EOF
# No secure timestamp unless TIMESTAMP=1 (notarization needs one; a Developer ID signature does not): a timestamp is a
# round trip to Apple's server for each of the app's ~1500 Mach-O files
opts=(-f -s "$IDENTITY")
[ "$IDENTITY" != - ] && opts+=(-o runtime)
[ "$IDENTITY" != - ] && [ "${TIMESTAMP:-0}" = 1 ] && opts+=(--timestamp)
apple_signed() {  # (no grep -q in a pipe: under pipefail its early exit fails the pipeline)
  local info; info=$(codesign -dvv "$1" 2>&1 || true)
  [[ $'\n'"$info"$'\n' == *$'\nAuthority=Software Signing\n'* ]]
}
# Inside out: frameworks, then every other Mach-O (in parallel: none of them contains another), then the main
# executable and the bundle. Apple-signed code (D3DMetal, libd3dshared, Metal Shader Converter) keeps Apple's signature.
# A framework that isn't Apple's (the asset bundle's GPTK copy) has Mach-O files of its own besides its binary
# (Resources/libdxcompiler.dylib, ...), which notarization checks one by one: they are signed before the framework
find "$C" -name '*.framework' -type d -prune | while read -r fw; do
  apple_signed "$fw" && continue
  find "$fw" -type f ! -path "$fw/Versions/*/_CodeSignature/*" | while read -r f; do
    [ "$(head -c 4 "$f" | xxd -p)" = cffaedfe ] || [ "$(head -c 4 "$f" | xxd -p)" = cafebabe ] || continue
    [ "$f" -ef "$fw/$(basename "$fw" .framework)" ] && continue
    codesign "${opts[@]}" "$f"
  done
  codesign "${opts[@]}" "$fw"
done
# the Mach-O files, by their magic in one pass (file(1) on each of the tree's files took minutes)
python3 -I - "$C" > "$WORK/macho.list" <<'PY'
import os, sys
magics = {b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xfe\xed\xfa\xce", b"\xca\xfe\xba\xbe"}
root = sys.argv[1]
for d, dirs, files in os.walk(root):
    dirs[:] = [x for x in dirs if not x.endswith(".framework")]
    for n in files:
        p = os.path.join(d, n)
        if os.path.islink(p) or p == os.path.join(root, "MacOS", "wine"):
            continue
        try:
            with open(p, "rb") as f:
                if f.read(4) in magics:
                    sys.stdout.write(p + "\0")
        except OSError:
            pass
PY
# the worker: signs its files unless Apple signed them; executables get the entitlements
cat > "$WORK/sign.sh" <<'SH'
#!/bin/bash
ent=$1; shift; opts=(-f -s "$SIGN_ID"); read -r -a flags <<< "$SIGN_FLAGS"; opts+=("${flags[@]}")
for f in "$@"; do
  info=$(codesign -dvv "$f" 2>&1 || true)
  [[ $'\n'"$info"$'\n' == *$'\nAuthority=Software Signing\n'* ]] && continue
  case "$(file -b "$f")" in
    *executable*) codesign "${opts[@]}" --entitlements "$ent" "$f" ;;
    *) codesign "${opts[@]}" "$f" ;;
  esac || { echo "codesign failed: $f" >&2; exit 255; }
done 2>&1 | grep -v 'replacing existing signature' >&2
exit "${PIPESTATUS[0]}"
SH
# Every file owner-writable: D3DMetal's trees come read-only from Apple's packages, and a read-only folder in the app
# stops whatever copies it from removing it again (MetalSharp's DMG staging failed on them). Modes are not sealed.
chmod -R u+w "$APP"
echo "signing $(tr -cd '\0' < "$WORK/macho.list" | wc -c | tr -d ' ') Mach-O files"
SIGN_ID="$IDENTITY" SIGN_FLAGS="${opts[*]:3}" xargs -0 -P "$(sysctl -n hw.ncpu)" -n 32 bash "$WORK/sign.sh" "$ENT" < "$WORK/macho.list"
codesign "${opts[@]}" --entitlements "$ENT" "$C/MacOS/wine"
codesign "${opts[@]}" --entitlements "$ENT" "$APP"
codesign --verify --deep --strict "$APP"
python3 -I "$HERE/macos-floor.py" --sdk "$MACOS15_SDK" "$APP"
rm -rf "$WORK"
# What every game relies on (launch.env, the Metal HUD, DLSS's NVIDIA GPU and NVAPI, on every lane): an app that fails
# it is not shipped
zsh "$HERE/smoke-routes.sh" "$APP"
[[ -z ${STEAM_DIR:-} ]] || zsh "$HERE/smoke-steam.sh" "$APP"
echo "built: $APP ($(du -sh "$APP" | cut -f1), signed by $IDENTITY)"
