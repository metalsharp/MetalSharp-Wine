/* The WineMetalGL bridge of MetalSharp's Linux engine: what the guest module (winemetalgl.so for x86-64 Linux) and
 * the host plugin (libwinemetalgl_bridge.dylib, arm64 macOS, which fexdarwin-run loads through FEXDARWIN_THUNKS)
 * share. The guest makes two thunk calls (fexdarwin_thunks.h): one for the core's driver ABI
 * (include/winemetalgl/driver.h), one for its GL commands (tools/gen/thunk_gen.py). Both take a guest pointer to one
 * of the structs below. Every field is 64 bits wide, so the layout is the same for both. */
#ifndef WMGL_BRIDGE_ABI_H
#define WMGL_BRIDGE_ABI_H

#include <stdint.h>

/* The thunks' names; their SHA-256 sums are the guest's thunk bytes and the host's export keys. */
#define WMGL_BRIDGE_DRIVER_THUNK "winemetalgl_bridge_driver_v1"
#define WMGL_BRIDGE_GL_THUNK "winemetalgl_bridge_gl_v1"

#define WMGL_BRIDGE_MAX_ARGS 24

/* A GL command: its index in the generated tables, its arguments as the guest passed them, its result. */
struct wmgl_bridge_gl
{
    uint64_t id;
    uint64_t args[WMGL_BRIDGE_MAX_ARGS];
    uint64_t ret;
};

enum wmgl_bridge_op
{
    WMGL_BRIDGE_INITIALIZE,            /* a0 ABI version; ret: wmgl_initialize's (0: ready) */
    WMGL_BRIDGE_GET_PIXEL_FORMATS,     /* a0 formats, a1 max, a2 onscreen; ret: total */
    WMGL_BRIDGE_SURFACE_CREATE_WINDOW, /* a0 format, a1 width, a2 height; ret: surface (a pbuffer shown through wsd) */
    WMGL_BRIDGE_SURFACE_CREATE_PBUFFER,/* a0 format, a1 width, a2 height; ret: surface */
    WMGL_BRIDGE_SURFACE_DESTROY,       /* a0 surface */
    WMGL_BRIDGE_SURFACE_FLUSH,         /* a0 surface, a1 flags, a2 width, a3 height, a4 interval */
    WMGL_BRIDGE_SURFACE_SWAP,          /* a0 surface; ret: wmgl_surface_swap's */
    WMGL_BRIDGE_SURFACE_SET_OUTPUT,    /* a0 surface, a1 width, a2 height */
    WMGL_BRIDGE_SURFACE_PRESENT_BYTES, /* a0 surface, a1 bytes (guest), a2 length, a3 stride, a4 width, a5 height;
                                          ret: 1 once the frame is in the bytes */
    WMGL_BRIDGE_CONTEXT_CREATE,        /* a0 format, a1 share, a2 attribs, a3 error; ret: context */
    WMGL_BRIDGE_CONTEXT_DESTROY,       /* a0 context */
    WMGL_BRIDGE_MAKE_CURRENT,          /* a0 context, a1 draw, a2 read; ret: wmgl_make_current's */
    WMGL_BRIDGE_RENDERER_STRING,       /* ret: a guest string */
    WMGL_BRIDGE_VIDEO_MEMORY_MB,       /* ret */
    WMGL_BRIDGE_MAX_VERSIONS,          /* a0..a3 int pointers */
    WMGL_BRIDGE_MAX_ES_VERSION,        /* a0, a1 int pointers; ret 0 when the core has no OpenGL ES */
    WMGL_BRIDGE_VERSION,               /* a0..a2 int pointers; ret 0 when the core does not say */
    WMGL_BRIDGE_BATCH_BEGIN,
    WMGL_BRIDGE_BATCH_END,
    WMGL_BRIDGE_BUFFER_MEMORY_LOW,     /* buffer storage below 4 GiB from now on (a 32-bit program: wow64) */
    WMGL_BRIDGE_HAS,                   /* a0 guest name of an optional core export; ret 1 when the core has it */
};

struct wmgl_bridge_driver
{
    uint64_t op;
    uint64_t args[6];
    uint64_t ret;
};

#endif
