/* The host plugin of the Linux engine's bridge (host.c): what the generated GL handlers (wine_gl_thunk_host.gen.c)
 * use. */
#ifndef WMGL_BRIDGE_HOST_H
#define WMGL_BRIDGE_HOST_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "bridge_abi.h"
#define WINE_UNIX_LIB 1
#include "wmgl_gltypes.h"

typedef void (*wmgl_bridge_handler)(const uint64_t *args, uint64_t *ret);

extern const char *const wmgl_bridge_names[];
extern const unsigned int wmgl_bridge_count;
extern const wmgl_bridge_handler wmgl_bridge_handlers[];
/* The core's entry point of each command, in wmgl_bridge_names order. */
extern void **wmgl_bridge_procs;

/* A guest pointer as a host pointer (0: NULL). */
void *wmgl_bridge_pointer(uint64_t guest);
/* Likewise, unless a buffer is bound at `binding` (GL_ARRAY_BUFFER_BINDING...): GL then reads it as an offset. */
void *wmgl_bridge_pointer_unless_bound(uint64_t guest, unsigned int binding);
/* A host pointer the guest can use: inside the guest window, as guest memory is (0 when it is not, logged). */
uint64_t wmgl_bridge_guest_pointer(const void *host);

#endif
