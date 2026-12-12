#!/bin/zsh
# SDL_GameControllerDB (zlib; github.com/mdqinc/SDL_GameControllerDB) at a pinned commit, in
# install/share/wine/gamecontrollerdb.txt: the community's SDL mappings for controllers SDL itself
# doesn't know. winebus loads it at startup, before the mappings in the registry and in
# SDL_GAMECONTROLLERCONFIG, which win. Move the pin with each release.
set -e
source ${0:A:h}/env.sh
REV=7593c5fe37f730b9a0dba7f60e1cb2d22ee6e4de   # 2026-12-03
D=$ROOT/downloads/gamecontrollerdb/$REV
mkdir -p $D
for f sum in gamecontrollerdb.txt 5156e1b381397ae7d06644d28967668fa9efa17fa3764a0d78d9761a6006c61d \
             LICENSE 97f35b302b361680ec1e891e95d2d52097bb95abff361434916d99dc1305f127; do
  [[ -f $D/$f ]] || curl -fsSL -o $D/$f https://raw.githubusercontent.com/mdqinc/SDL_GameControllerDB/$REV/$f
  [[ $(shasum -a 256 $D/$f | cut -d' ' -f1) == $sum ]] || { echo "checksum mismatch: $D/$f" >&2; exit 1; }
done
mkdir -p $ROOT/install/share/wine $ROOT/install/share/licenses/sdl-gamecontrollerdb
cp $D/gamecontrollerdb.txt $ROOT/install/share/wine/
cp $D/LICENSE $ROOT/install/share/licenses/sdl-gamecontrollerdb/
echo "gamecontrollerdb.txt: $(grep -c ',platform:Mac OS X' $D/gamecontrollerdb.txt) macOS mappings"
