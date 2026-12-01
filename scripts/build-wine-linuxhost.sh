#!/bin/bash
# Build the Linux engine's Wine, the x86-64 Linux side of wine -linuxhost: src/wine (branch source/wine, the same tree
# build-wine.sh builds for arm64 macOS, with the Linux engine's drivers from Zagrios/voile-wine) for x86-64 Linux,
# which src/lkd runs on macOS arm64. Its unix side is x86-64 Linux,
# built with zig cc for glibc 2.36; its PE modules are x86-64 and i386 (new WoW64), built with llvm-mingw. Its
# Linux-only drivers talk to the engine's window server: wineobelisk.drv (display, input), wineobeliskaudio.drv (audio)
# and nptunix (Neptune's Direct3D frames). After Zagrios/voile's scripts/build-linux.sh.
#   build/linux/stage/wine   the Wine, laid out for /opt/wine in the guest
#   build/linux/debian-root  the Debian trixie root the guest runs on (Voile's archive, linux-sources.txt)
# Needs llvm-mingw (scripts/fetch-toolchain.sh) and FreeType for the build tools (brew install freetype). Each step reruns only when its inputs change.
#   WINE_LINUX_SRC=<dir>  another checkout of the source (default src/wine)
# build-wine.sh configures src/wine in its own tree, and Wine builds out of tree only from an unconfigured source: the
# build then uses a copy of the checkout (its HEAD and uncommitted changes) in build/linux/src/wine.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
SOURCES="${WINE_LINUX_SRC:-$ROOT/src/wine}"
LINUX="$ROOT/build/linux"
DOWNLOADS="$ROOT/downloads/linux"
ZIG="$LINUX/zig"
TOOLS="$LINUX/tools"
SYSROOT="$LINUX/sysroot"
NATIVE="$LINUX/obj/wine-tools"
OBJECTS="$LINUX/obj/wine"
STAGE="$LINUX/stage"
MINGW="${MINGW:-$(ls -d "$ROOT"/toolchain/llvm-mingw-*-ucrt-macos-universal 2>/dev/null | grep -v orig | tail -1)}"
JOBS=4  # the engine's own limit for the whole machine (src/lkd/docs/V1.md)
TARGET=x86_64-linux-gnu.2.36
export PATH="/opt/homebrew/opt/bison/bin:/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin"
export ZIG_GLOBAL_CACHE_DIR="$LINUX/zig-cache" ZIG_LOCAL_CACHE_DIR="$LINUX/zig-cache-local"
unset CFLAGS CXXFLAGS LDFLAGS CPPFLAGS CC CXX
# What the guest Wine does without: no X11 and no system audio (wsd and wineobeliskaudio replace them). Vulkan is the
# Debian root's loader with Mesa's Venus driver (build-neptune.sh), which the render server serves on MetalSharp's
# MoltenVK. i386 adds the PE modules of new WoW64, which runs 32-bit programs in 64-bit processes.
WINE_OPTIONS=(--enable-win64 --enable-archs=i386,x86_64 --disable-tests --without-x --without-fontconfig
    --with-gstreamer --without-pulse --without-alsa --without-cups --without-sdl --with-vulkan
    --without-opengl --without-dbus --without-udev --without-usb --without-v4l2 --without-gphoto --without-sane
    --without-pcap --without-krb5 --without-oss --without-capi --without-netapi --without-unwind
    --without-wayland --without-inotify)
# The engine's host pages are 16 KiB and the guest's 4 KiB: code and often-written data in one 16 KiB page make
# every store fault and drop the code's translations. Each PT_LOAD of a Wine library starts on its own 16 KiB page.
# The sysroot's libraries are linked, not shipped: the guest root has them, built against a newer glibc than zig's
# target (2.36), so their symbols of later versions stay unresolved at link time.
WINE_UNIX_LDFLAGS="-Wl,-z,max-page-size=16384 -L$SYSROOT/usr/lib/x86_64-linux-gnu -Wl,--allow-shlib-undefined"
# Older EAC launcher modules (ELDEN RING's) start the game only from a loader named wine64-preloader beside a wine64.
WINE_PRELOADER=wine64-preloader

fail() { echo "!! $*" >&2; exit 1; }
[[ -f "$SOURCES/configure" ]] || fail "no Wine source in $SOURCES: zsh scripts/fetch-sources.sh, or set WINE_LINUX_SRC"
[[ -x "$MINGW/bin/ld.lld" ]] || fail "llvm-mingw is missing: zsh scripts/fetch-toolchain.sh"

source_line() { grep "^$1 " "$ROOT/scripts/linux-sources.txt"; }
field_url() { source_line "$1" | cut -d' ' -f2; }
field_sha() { source_line "$1" | cut -d' ' -f3; }
verified() { [[ -f "$1" && "$(shasum -a 256 "$1" | cut -d' ' -f1)" == "$2" ]]; }
# fetch NAME: the pinned file, downloaded once and checked (a URL's #name is its file name)
fetch() {
    local url sha file
    url="$(field_url "$1")"; sha="$(field_sha "$1")"
    file="$DOWNLOADS/${url##*[/#]}"
    if ! verified "$file" "$sha"; then
        mkdir -p "$DOWNLOADS"
        echo "==> fetching $1" >&2
        curl -fL --retry 3 --progress-bar -o "$file.partial" "${url%%#*}" >&2
        verified "$file.partial" "$sha" || fail "checksum mismatch for $url"
        mv "$file.partial" "$file"
    fi
    echo "$file"
}
current() { [[ -f "$LINUX/stamps/$1" && "$(cat "$LINUX/stamps/$1")" == "$2" ]]; }
stamp() { mkdir -p "$LINUX/stamps"; printf '%s' "$2" > "$LINUX/stamps/$1"; }
tree_key() { printf '%s-%s' "$(git -C "$1" rev-parse HEAD)" "$(git -C "$1" diff HEAD | shasum -a 256 | cut -c1-16)"; }

# A configured checkout (build-wine.sh's in-tree build) is copied, unconfigured, to build/linux/src/wine once per
# tree_key; the keys below stay those of the checkout.
CHECKOUT="$SOURCES"
if [[ -f "$SOURCES/config.status" || -f "$SOURCES/Makefile" ]]; then
    SOURCES="$LINUX/src/wine"
    key="$(tree_key "$CHECKOUT")"
    if [[ "$(cat "$LINUX/src/wine.key" 2>/dev/null)" != "$key" ]]; then
        echo "==> copying $CHECKOUT (configured in its tree) to $SOURCES"
        rm -rf "$SOURCES"; mkdir -p "$SOURCES"
        git -C "$CHECKOUT" archive HEAD | tar -x -C "$SOURCES"
        git -C "$CHECKOUT" diff HEAD --binary | (cd "$SOURCES" && git apply --allow-empty)
        printf '%s' "$key" > "$LINUX/src/wine.key"
    fi
fi

# zig cc is the x86-64 Linux C compiler (glibc 2.36 ABI); llvm-mingw's lld and binutils do the rest.
build_zig() {
    local archive key tool
    archive="$(fetch zig)"; key="$(field_sha zig)"
    current zig "$key" && return
    echo "==> zig"
    rm -rf "$ZIG" "$TOOLS"
    mkdir -p "$ZIG" "$TOOLS/bin" "$TOOLS/stub"
    tar -xJf "$archive" -C "$ZIG" --strip-components 1
    # zig cc ignores -nostartfiles and cannot make a static-pie without libc: the wine-preloader link
    # (-static-pie -nostartfiles, objects without relocations) goes straight to ld.lld.
    cat > "$TOOLS/bin/x86_64-linux-gnu-gcc" <<WRAPPER
#!/bin/sh
case " \$* " in
  *" -nostartfiles "*" -static-pie "*|*" -static-pie "*" -nostartfiles "*)
    out=; objs=
    while [ \$# -gt 0 ]; do
      case "\$1" in -o) out=\$2; shift;; -static-pie|-nostartfiles|-nodefaultlibs|-m64|-std=*) ;; *) objs="\$objs \$1";; esac
      shift
    done
    exec '$MINGW/bin/ld.lld' -pie --no-dynamic-linker -z norelro -o "\$out" \$objs;;
esac
case " \$* " in
  *" -shared "*) exec '$ZIG/zig' cc -target $TARGET "\$@" -L'$TOOLS/stub' -Wl,--as-needed -lgcc_s;;
esac
exec '$ZIG/zig' cc -target $TARGET "\$@"
WRAPPER
    printf '#!/bin/sh\nexec %q c++ -target %s "$@"\n' "$ZIG/zig" "$TARGET" > "$TOOLS/bin/x86_64-linux-gnu-g++"
    printf '#!/bin/sh\nexec %q cc -target %s -E "$@"\n' "$ZIG/zig" "$TARGET" > "$TOOLS/bin/x86_64-linux-gnu-cpp"
    printf '#!/bin/sh\nexec %q ar "$@"\n' "$ZIG/zig" > "$TOOLS/bin/x86_64-linux-gnu-ar"
    printf '#!/bin/sh\nexec %q ranlib "$@"\n' "$ZIG/zig" > "$TOOLS/bin/x86_64-linux-gnu-ranlib"
    printf '#!/bin/sh\nexec %q "$@"\n' "$MINGW/bin/ld.lld" > "$TOOLS/bin/x86_64-linux-gnu-ld"
    for tool in nm objdump readelf strip objcopy; do
        printf '#!/bin/sh\nexec %q "$@"\n' "$MINGW/bin/llvm-$tool" > "$TOOLS/bin/x86_64-linux-gnu-$tool"
    done
    chmod +x "$TOOLS"/bin/*
    # ntdll.so needs _Unwind_Find_FDE, which glibc systems get from libgcc_s.so.1 (zig ships none): link against a
    # stub with that soname; the guest loads the real one from the Debian root.
    echo 'void *_Unwind_Find_FDE(void *pc, void *bases) { return 0; }' > "$TOOLS/stub/stub.c"
    "$ZIG/zig" cc -target "$TARGET" -shared -Wl,-soname,libgcc_s.so.1 -o "$TOOLS/stub/libgcc_s.so" "$TOOLS/stub/stub.c"
    stamp zig "$key"
}

build_root() {
    local archive key
    archive="$(fetch debian-root)"; key="$(field_sha debian-root)"
    current debian-root "$key" && return
    echo "==> Debian root"
    rm -rf "$LINUX/debian-root"
    mkdir -p "$LINUX/debian-root"
    tar -xJf "$archive" -C "$LINUX/debian-root" --strip-components 1
    stamp debian-root "$key"
}

# Headers of FreeType, GnuTLS, GStreamer and GLib for the guest's versions (Debian -dev packages), linked against the
# root's libraries, and the X11 key symbols (headers only: the guest has no X11). libdrm's headers and pkg-config files
# are for build-venus.sh's Mesa, which builds against this sysroot too.
DEV_PACKAGES=(debian-freetype-dev debian-gnutls-dev debian-x11proto-dev debian-gstreamer-dev debian-gst-plugins-base-dev
    debian-gio-dev debian-libdrm-dev)
build_sysroot() {
    local key package archive member library paths
    key="$(field_sha debian-root)"
    for package in "${DEV_PACKAGES[@]}"; do key+="-$(field_sha "$package")"; done
    current sysroot "$key" && return
    echo "==> sysroot"
    rm -rf "$SYSROOT"
    mkdir -p "$SYSROOT/usr/lib/x86_64-linux-gnu"
    for package in "${DEV_PACKAGES[@]}"; do
        archive="$(fetch "$package")"
        member="$(ar t "$archive" | grep '^data.tar')"
        paths=(./usr/include)
        [[ "$package" == debian-gio-dev ]] && paths+=(./usr/lib/x86_64-linux-gnu/glib-2.0/include)
        [[ "$package" == debian-libdrm-dev ]] && paths+=(./usr/lib/x86_64-linux-gnu/pkgconfig)
        ar p "$archive" "$member" | tar -xf - -C "$SYSROOT" "${paths[@]}"
    done
    for library in libfreetype.so.6 libgnutls.so.30 libgstreamer-1.0.so.0 libgstvideo-1.0.so.0 libgstaudio-1.0.so.0 \
        libgsttag-1.0.so.0 libgobject-2.0.so.0 libglib-2.0.so.0 libvulkan.so.1 libdrm.so.2; do
        ln -sf "$LINUX/debian-root/root/usr/lib/x86_64-linux-gnu/$library" \
            "$SYSROOT/usr/lib/x86_64-linux-gnu/${library%.so.*}.so"
    done
    stamp sysroot "$key"
}

# The build tools (winebuild, widl, wrc, makedep...) for this Mac, from the same source.
build_tools() {
    local key
    key="$(tree_key "$CHECKOUT")"
    current wine-tools "$key" && return
    echo "==> Wine tools $(git -C "$CHECKOUT" rev-parse --short=12 HEAD)"
    rm -rf "$NATIVE"
    mkdir -p "$NATIVE"
    (
        cd "$NATIVE"
        export PATH="$MINGW/bin:$PATH"
        "$SOURCES/configure" --enable-archs=x86_64 --disable-tests --without-x --without-gnutls \
            --without-gstreamer --without-vulkan --without-opengl --without-cups --without-sdl --without-unwind \
            --without-coreaudio --without-pcap --without-krb5 --without-netapi --without-capi >/dev/null
        nice -n 10 make -j"$JOBS" __tooldeps__ >/dev/null
    )
    # wrc reads the locale data from the nls folder beside its build tree
    mkdir -p "$NATIVE/nls"
    ln -sf "$SOURCES/nls/locale.nls" "$NATIVE/nls/locale.nls"
    stamp wine-tools "$key"
}

build_wine() {
    local key unix="$STAGE/wine/lib/wine/x86_64-unix" gstreamer_cflags gstreamer_libs
    key="$(tree_key "$CHECKOUT") $(field_sha zig) $(cat "$LINUX/stamps/sysroot") ${WINE_OPTIONS[*]} $WINE_UNIX_LDFLAGS"
    key+=" $WINE_PRELOADER"
    current wine "$key" && return
    echo "==> Wine for Linux $(git -C "$CHECKOUT" rev-parse --short=12 HEAD)"
    gstreamer_cflags="-I$SYSROOT/usr/include/gstreamer-1.0 -I$SYSROOT/usr/include/glib-2.0"
    gstreamer_cflags+=" -I$SYSROOT/usr/lib/x86_64-linux-gnu/glib-2.0/include"
    gstreamer_libs="-L$SYSROOT/usr/lib/x86_64-linux-gnu -lgstvideo-1.0 -lgstaudio-1.0 -lgsttag-1.0 -lgstreamer-1.0"
    gstreamer_libs+=" -lgobject-2.0 -lglib-2.0 -Wl,--allow-shlib-undefined"
    [[ -d "$STAGE/wine" ]] && chmod -R u+w "$STAGE/wine"
    rm -rf "$OBJECTS" "$STAGE/wine"
    mkdir -p "$OBJECTS"
    (
        cd "$OBJECTS"
        export PATH="$TOOLS/bin:$MINGW/bin:$PATH"
        # WineForge's Steam bridge (lsteamclient, steam.exe) links Valve's Linux steamclient, which this engine
        # doesn't carry yet: Steam games come with Obelisk's Steam host
        enable_lsteamclient=no enable_steam_exe=no \
        "$SOURCES/configure" --host=x86_64-linux-gnu --with-wine-tools="$NATIVE" --prefix=/opt/wine \
            "${WINE_OPTIONS[@]}" LDFLAGS="$WINE_UNIX_LDFLAGS" \
            FREETYPE_CFLAGS="-I$SYSROOT/usr/include/freetype2" \
            FREETYPE_LIBS="-L$SYSROOT/usr/lib/x86_64-linux-gnu -lfreetype -Wl,--allow-shlib-undefined" \
            GNUTLS_CFLAGS="-I$SYSROOT/usr/include" \
            GNUTLS_LIBS="-L$SYSROOT/usr/lib/x86_64-linux-gnu -lgnutls -Wl,--allow-shlib-undefined" \
            GSTREAMER_CFLAGS="$gstreamer_cflags" GSTREAMER_LIBS="$gstreamer_libs"
        nice -n 10 make -j"$JOBS"
        make install-lib prefix="$STAGE/wine" bindir="$STAGE/wine/bin" libdir="$STAGE/wine/lib" \
            dlldir="$STAGE/wine/lib/wine" datadir="$STAGE/wine/share" fontdir="$STAGE/wine/share/wine/fonts" \
            nlsdir="$STAGE/wine/share/wine/nls"
    )
    # A build with only x86-64 unix libraries (new WoW64 for 32-bit programs) installs the loader under
    # lib/wine/x86_64-unix; bin/wine points at it.
    ln -sf ../lib/wine/x86_64-unix/wine "$STAGE/wine/bin/wine"
    mv "$unix/wine-preloader" "$unix/$WINE_PRELOADER"
    ln -s "$WINE_PRELOADER" "$unix/wine-preloader"
    ln -s wine "$unix/wine64"
    echo "Wine for Linux $(git -C "$CHECKOUT" rev-parse --short=12 HEAD)" > "$STAGE/wine/VERSION"
    stamp wine "$key"
}

# MetalSharp's fonts and Wine's add-ons. The fonts (fetch-fonts.sh: Liberation under the Windows names), which
# wine.inf's FontFiles copies into the prefix: without them setupapi asks for the missing source as for a disk to insert, which nobody answers, and
# prefix creation never ends
stage_fonts() {
    local fonts="$ROOT/install/share/wine/fonts"
    ls "$fonts"/arial.ttf >/dev/null 2>&1 || zsh "$ROOT/scripts/fetch-fonts.sh"
    mkdir -p "$STAGE/wine/share/wine/fonts" "$STAGE/wine/share/licenses"
    cp "$fonts"/*.ttf "$STAGE/wine/share/wine/fonts/"
    cp -R "$ROOT/install/share/licenses/liberation-fonts" "$STAGE/wine/share/licenses/"
    # Wine Mono and Wine Gecko (fetch-addons.sh), which a new prefix installs: Rocket League starts from Psyonix's
    # .NET Framework 4.8 Launcher.exe
    local share="$ROOT/install/share/wine"
    ls -d "$share"/mono/wine-mono-* >/dev/null 2>&1 || zsh "$ROOT/scripts/fetch-addons.sh"
    chmod -R u+w "$STAGE/wine/share/wine/mono" "$STAGE/wine/share/wine/gecko" 2>/dev/null || true
    rm -rf "$STAGE/wine/share/wine/mono" "$STAGE/wine/share/wine/gecko"
    ditto "$share/mono" "$STAGE/wine/share/wine/mono"
    ditto "$share/gecko" "$STAGE/wine/share/wine/gecko"
    # install/ keeps them read-only; the stage is rebuilt, so its copies stay writable
    chmod -R u+w "$STAGE/wine/share/wine/mono" "$STAGE/wine/share/wine/gecko"
}

build_zig
build_root
build_sysroot
build_tools
build_wine
stage_fonts
echo "Wine for Linux: $STAGE/wine ($(cat "$STAGE/wine/VERSION"))"
