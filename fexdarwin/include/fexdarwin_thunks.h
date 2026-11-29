/* fexdarwin_thunks.h: the interface between fexdarwin-run and a thunk plugin, a native arm64 macOS library that guest
 * x86-64 code calls directly (FEX's thunk convention).
 *
 * The guest side of a thunk is a function made of the bytes 0F 3F followed by a 32-byte SHA-256 (FEX's MAKE_THUNK).
 * FEXCore translates it into a call to the plugin function registered under that hash, with one argument: the guest's
 * RDI, a guest address (usually of a struct holding the arguments and the result), then returns to the caller.
 *
 * Guest memory is host memory at an offset: the host address of guest address g is guest_base + g. A plugin
 * translates every guest pointer it receives and every host pointer it hands back (which must lie inside the guest
 * window, as memory from guest_syscall's mmap does).
 *
 * fexdarwin-run loads each plugin named in FEXDARWIN_THUNKS (host paths separated by ':') at startup and calls its
 * fexdarwin_thunk_init. A plugin function runs on the calling guest thread's host thread; it must not call back into
 * guest code. */
#ifndef FEXDARWIN_THUNKS_H
#define FEXDARWIN_THUNKS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FEXDARWIN_THUNK_API_VERSION 1

struct fexdarwin_thunk_api
{
    uint32_t version;     /* FEXDARWIN_THUNK_API_VERSION */
    uint64_t guest_base;  /* host address of guest address 0 */
    uint64_t window_size; /* guest addresses are below it */
    /* A Linux x86-64 system call made for the calling guest thread, as if the guest had made it (mmap, munmap,
     * memfd_create...): its result, or a negative Linux errno. */
    int64_t (*guest_syscall)(int64_t nr, int64_t a0, int64_t a1, int64_t a2, int64_t a3, int64_t a4, int64_t a5);
};

struct fexdarwin_thunk_export
{
    uint8_t sha256[32];
    void (*function)(uint64_t guest_args);
};

/* Exported by each plugin: returns its table of exports and sets *count, or NULL to load nothing. */
typedef const struct fexdarwin_thunk_export *fexdarwin_thunk_init_fn(const struct fexdarwin_thunk_api *api, size_t *count);
#define FEXDARWIN_THUNK_INIT "fexdarwin_thunk_init"

#ifdef __cplusplus
}
#endif

#endif
