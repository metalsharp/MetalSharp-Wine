# Additional makefile for Wine's native loader only. Its dependency is present
# when dyld binds the Metal calls, without DYLD environment variables or edits
# to Apple's frameworks. The outer bin/wine and wineserver stay unchanged.
cache_scripts := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
cache_lib := loader/libmetalsharp-cache.dylib
cache_src := $(cache_scripts)../downloads/d3dmetal-cache/$(CACHE_ARCH)
cache_rev := 81a09ae4bf5702e5d7c5b2fa7c677bf906fe4544
cache_url := https://raw.githubusercontent.com/MathiasKowoll/MacGameFix/$(cache_rev)
CACHE_ARCH ?= arm64

# The installed arm64 loader looks in lib (sign-app.sh adds the rpath
# after moving it to wine.app). The x86_64 package copies lib/wine.
loader/wine: $(cache_lib)
loader/wine: LDFLAGS += -Wl,-needed_library,$(cache_lib),-rpath,@loader_path/ -Wl,-rpath,@loader_path/../..

# MacGameFix #393, including #392. Check cached files too. Pin source and
# GPL text together so a clean build cannot silently pick up new plugin code.
.PHONY: cache-source
cache-source:
	@mkdir -p "$(cache_src)"
	@set -e; fetch() { \
	  dst="$(cache_src)/$${1##*/}"; \
	  if ! printf '%s  %s\n' "$$2" "$$dst" | shasum -a 256 -c - >/dev/null 2>&1; then \
	    curl -fLsS --retry 3 "$(cache_url)/$$1" -o "$$dst.tmp"; \
	    printf '%s  %s\n' "$$2" "$$dst.tmp" | shasum -a 256 -c -; \
	    mv "$$dst.tmp" "$$dst"; \
	  fi; \
	}; \
	fetch fixes/pbz-pipeline-cache/pipeline_cache.mm 34270d0d8cdf5cef6d752852319f65be88023822b5c0190bd36d39af674c81cb; \
	fetch LICENSE e57f1c320b8cf8798a7d2ff83a6f9e06a33a03585f6e065fea97f1d86db84052

$(cache_lib): $(cache_scripts)d3dmetal-cache.mm $(cache_scripts)d3dmetal-cache.mk $(cache_scripts)d3dmetal-cache.patch | cache-source
	patch -s -o loader/metalsharp-pipelines.mm "$(cache_src)/pipeline_cache.mm" < "$(cache_scripts)d3dmetal-cache.patch"
	/usr/bin/clang++ -arch $(CACHE_ARCH) -std=c++17 -mmacosx-version-min=15.0 -O2 \
	  $(cache_test_flags) -Wall -Wextra -Werror -dynamiclib -framework Metal -framework Foundation \
	  -install_name @rpath/$(@F) $< loader/metalsharp-pipelines.mm -o $@

.PHONY: install-cache
install-cache: $(cache_lib)
	test -n "$(CACHE_DEST)" && test -n "$(CACHE_LICENSE)"
	install -d "$(CACHE_DEST)" "$(CACHE_LICENSE)"
	install -m 755 $< "$(CACHE_DEST)/"
	install -m 644 "$(cache_src)/LICENSE" "$(cache_src)/pipeline_cache.mm" "$(cache_scripts)d3dmetal-cache.patch" \
	  "$(cache_scripts)d3dmetal-cache.mm" "$(cache_scripts)d3dmetal-cache.mk" "$(CACHE_LICENSE)/"
