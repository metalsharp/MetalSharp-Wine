# Additional makefile for Wine's native loader only. Its dependency is present
# when dyld binds the Metal calls, without DYLD environment variables or edits
# to Apple's frameworks. The outer bin/wine and wineserver stay unchanged.
cache_src := $(dir $(abspath $(lastword $(MAKEFILE_LIST))))
cache_lib := loader/libmetalsharp-cache.dylib
CACHE_ARCH ?= arm64

# The installed arm64 loader looks in lib (sign-app.sh adds the rpath
# after moving it to wine.app). The x86_64 package copies lib/wine.
loader/wine: $(cache_lib)
# Weak: without the library (a loader copied or run from elsewhere) Wine still starts, uncached.
loader/wine: LDFLAGS += -Wl,-weak_library,$(cache_lib),-rpath,@loader_path/ -Wl,-rpath,@loader_path/../..

# CoreFSCache has no public SDK stub. Allow just this weak import to resolve at launch.
$(cache_lib): $(cache_src)pipeline_cache.mm $(cache_src)cache.mk
	/usr/bin/clang++ -arch $(CACHE_ARCH) -std=c++17 -mmacosx-version-min=15.0 -O2 \
	  $(cache_test_flags) -Wall -Wextra -Werror -dynamiclib -framework Metal -framework Foundation \
	  -Wl,-U,_fscache_open_with_key -install_name @rpath/$(@F) $< -o $@

.PHONY: install-cache
install-cache: $(cache_lib)
	test -n "$(CACHE_DEST)" && test -n "$(CACHE_LICENSE)"
	install -d "$(CACHE_DEST)" "$(CACHE_LICENSE)"
	install -m 755 $< "$(CACHE_DEST)/"
	install -m 644 $(cache_src)pipeline_cache.mm $(cache_src)LICENSE $(cache_src)cache.mk "$(CACHE_LICENSE)/"
