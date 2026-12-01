/* The guest side of the Linux engine's WineMetalGL bridge (bridge_abi.h): winemetalgl.so built for x86-64 Linux with
 * WMGL_BRIDGE reaches the core through fexdarwin's thunks instead of dlopen. */
#ifndef WMGL_BRIDGE_GUEST_H
#define WMGL_BRIDGE_GUEST_H

#include "wmgl_unix.h"
#include "bridge_abi.h"

/* The two thunks (guest.c). */
void wmgl_bridge_gl_call( struct wmgl_bridge_gl *call );
uint64_t wmgl_bridge_driver( uint64_t op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5 );

/* Fills struct wmgl_core_procs core with the generated stubs (wine_gl_thunk_guest.gen.c). */
void wmgl_thunk_fill_core( void );

/* For unix_main.c: the core through the bridge, and its optional exports. */
BOOL wmgl_bridge_load_core( void );
void *wmgl_bridge_core_symbol( const char *name );

/* The wsd windows (window_wsd.c): a window surface's frames go to the window server through them. */
void wmgl_wsd_bind_surface( void *host, void *surface, int width, int height );
void wmgl_wsd_resize_surface( void *surface, int width, int height );
void wmgl_wsd_forget_surface( void *surface );
/* Whether `surface` is a window's; if so its frame is presented (1 if it reached wsd). */
BOOL wmgl_wsd_present( void *surface, int *presented );

#endif
