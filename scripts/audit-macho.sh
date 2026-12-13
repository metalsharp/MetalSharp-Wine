#!/bin/zsh
# Audit Mach-O files under the given directories:
#  - arm64 only (no x86_64 slices), except MetalSharp's payloads (share/metalsharp), whose x86_64 ones are kept for its
#    Rosetta routes
#  - Apple-signed code (Metal Shader Converter, universal) is checked for its minimum macOS only: its license forbids
#    changing it
#  - LC_BUILD_VERSION minos <= 15.0, or 27.0 in Apple's D3DMetal of Game Porting Toolkit 4.0 (runtime/d3dmetal-gptk4-*),
#    a lane MetalSharp offers on macOS 27 and later only
#  - no dependencies on Homebrew or other non-system, non-bundle paths
# Usage: audit-macho.sh <dir>... ; exits non-zero on any violation.
bad=0
# STRICT=1: a relocatable bundle may not reference anything in the build tree either.
# The build tree's own libraries are fine in the unpackaged audit, under either name: deps/ may be a link to another
# checkout's (a second build tree sharing one), and its libraries then carry that checkout's path.
deps=${${:-$ROOT/deps}:A}
[[ $STRICT == 1 ]] && allowed='^(/usr/lib/|/System/|@rpath/|@loader_path/|@executable_path/)' \
                  || allowed='^(/usr/lib/|/System/|@rpath/|@loader_path/|@executable_path/|'"$ROOT"'|'"$deps"'/)'
newsyms=($(sed -n 's/^ac_cv_func_\(.*\)=no$/_\1/p' ${0:A:h}/config.site))
for d in "$@"; do
  for f in $(find $d -type f \( -name '*.dylib' -o -name '*.so' -o -perm -u+x \) 2>/dev/null); do
    file -b $f | grep -q Mach-O || continue
    apple=0; codesign -dvv $f 2>&1 | grep -qx 'Authority=Software Signing' && apple=1
    archs=$(lipo -archs $f 2>/dev/null)
    [[ $archs == arm64 || $f == */share/metalsharp/* || $apple == 1 ]] || { echo "ARCH  $f: $archs"; bad=1; }
    newest=15.0; [[ $f == */runtime/d3dmetal-gptk4-*/* && $apple == 1 ]] && newest=27.0
    # every slice's minimum, not only the first
    for minos in $(vtool -show-build $f 2>/dev/null | awk '/minos/{print $2}' | sort -u); do
      [[ $(printf '%s\n%s\n' $minos $newest | sort -V | tail -1) == $newest ]] || { echo "MINOS $f: $minos"; bad=1; }
    done
    (( apple )) && continue
    # (otool -L names each slice of a universal file in a line of its own, ending in ':')
    otool -L $f | grep -v ':$' | awk '{print $1}' | grep -vE "$allowed" \
      | sed "s|^|DEP   $f: |" | grep . && bad=1
    [[ $STRICT == 1 ]] && otool -l $f | awk '/LC_RPATH/{getline; getline; print $2}' | grep '^/' \
      | sed "s|^|RPATH $f: |" | grep . && bad=1
    for s in $(nm -u $f 2>/dev/null); do (( ${newsyms[(Ie)$s]} )) && { echo "NEWSYM $f: $s"; bad=1; }; done
  done
done
exit $bad
