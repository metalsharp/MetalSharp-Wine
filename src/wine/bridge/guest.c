/* The Linux engine's winemetalgl.so: the core's driver ABI and GL commands through fexdarwin's thunks
 * (bridge_abi.h), which the host plugin, libwinemetalgl_bridge.dylib, serves in this same process natively. */
#include "bridge_guest.h"
#include "wine_gl_thunk_bytes.gen.h"

/* The thunks: 0F 3F and the SHA-256 of their names (FEX's thunk convention). Each takes its struct in RDI. */
void wmgl_bridge_driver_thunk( struct wmgl_bridge_driver *call );
__asm__( ".text\n.globl wmgl_bridge_driver_thunk\n.hidden wmgl_bridge_driver_thunk\n"
         "wmgl_bridge_driver_thunk:\n.byte " WMGL_BRIDGE_DRIVER_THUNK_BYTES "\n" );
void wmgl_bridge_gl_thunk( struct wmgl_bridge_gl *call );
__asm__( ".text\n.globl wmgl_bridge_gl_thunk\n.hidden wmgl_bridge_gl_thunk\n"
         "wmgl_bridge_gl_thunk:\n.byte " WMGL_BRIDGE_GL_THUNK_BYTES "\n" );

void wmgl_bridge_gl_call( struct wmgl_bridge_gl *call )
{
    wmgl_bridge_gl_thunk( call );
}

uint64_t wmgl_bridge_driver( uint64_t op, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5 )
{
    struct wmgl_bridge_driver call = { op, { a0, a1, a2, a3, a4, a5 }, 0 };
    wmgl_bridge_driver_thunk( &call );
    return call.ret;
}

#define P(x) ((uint64_t)(uintptr_t)(x))
#define I(x) ((uint64_t)(int64_t)(x))

static int bridge_initialize( unsigned int abi_version )
{
    return (int)wmgl_bridge_driver( WMGL_BRIDGE_INITIALIZE, abi_version, 0, 0, 0, 0, 0 );
}

static unsigned int bridge_get_pixel_formats( struct wmgl_pixel_format *formats, unsigned int max, unsigned int *onscreen )
{
    return (unsigned int)wmgl_bridge_driver( WMGL_BRIDGE_GET_PIXEL_FORMATS, P(formats), max, P(onscreen), 0, 0, 0 );
}

/* `layer` is the window's wsd host (window_wsd.c): the core makes an offscreen surface, which wmgl_wsd_present shows. */
static void *bridge_surface_create_window( void *layer, int format, int width, int height )
{
    void *surface = (void *)(uintptr_t)wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_CREATE_WINDOW, I(format), I(width), I(height),
                                                           0, 0, 0 );
    if (surface) wmgl_wsd_bind_surface( layer, surface, width, height );
    return surface;
}

static void *bridge_surface_create_pbuffer( int format, int width, int height )
{
    return (void *)(uintptr_t)wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_CREATE_PBUFFER, I(format), I(width), I(height), 0, 0, 0 );
}

static void bridge_surface_destroy( void *surface )
{
    wmgl_wsd_forget_surface( surface );
    wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_DESTROY, P(surface), 0, 0, 0, 0, 0 );
}

static void bridge_surface_flush( void *surface, unsigned int flags, int width, int height, int interval )
{
    if (flags & WMGL_FLUSH_UPDATED) wmgl_wsd_resize_surface( surface, width, height );
    wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_FLUSH, P(surface), flags, I(width), I(height), I(interval), 0 );
}

static int bridge_surface_swap( void *surface )
{
    int presented;
    if (wmgl_wsd_present( surface, &presented )) return presented;
    return (int)wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_SWAP, P(surface), 0, 0, 0, 0, 0 );
}

static void bridge_surface_set_output( void *surface, int width, int height )
{
    wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_SET_OUTPUT, P(surface), I(width), I(height), 0, 0, 0 );
}

static void *bridge_context_create( int format, void *share, const int *attribs, int *error )
{
    return (void *)(uintptr_t)wmgl_bridge_driver( WMGL_BRIDGE_CONTEXT_CREATE, I(format), P(share), P(attribs), P(error), 0, 0 );
}

static void bridge_context_destroy( void *context )
{
    wmgl_bridge_driver( WMGL_BRIDGE_CONTEXT_DESTROY, P(context), 0, 0, 0, 0, 0 );
}

static int bridge_make_current( void *context, void *draw, void *read )
{
    return (int)wmgl_bridge_driver( WMGL_BRIDGE_MAKE_CURRENT, P(context), P(draw), P(read), 0, 0, 0 );
}

/* The module fills its tables through wmgl_thunk_fill_core, never by name. */
static void *bridge_get_proc_address( const char *name )
{
    (void)name;
    return NULL;
}

static const char *bridge_renderer_string( void )
{
    return (const char *)(uintptr_t)wmgl_bridge_driver( WMGL_BRIDGE_RENDERER_STRING, 0, 0, 0, 0, 0, 0 );
}

static unsigned int bridge_video_memory_mb( void )
{
    return (unsigned int)wmgl_bridge_driver( WMGL_BRIDGE_VIDEO_MEMORY_MB, 0, 0, 0, 0, 0, 0 );
}

static void bridge_max_versions( int *core_major, int *core_minor, int *compat_major, int *compat_minor )
{
    wmgl_bridge_driver( WMGL_BRIDGE_MAX_VERSIONS, P(core_major), P(core_minor), P(compat_major), P(compat_minor), 0, 0 );
}

static void bridge_version( int *major, int *minor, int *patch )
{
    if (!wmgl_bridge_driver( WMGL_BRIDGE_VERSION, P(major), P(minor), P(patch), 0, 0, 0 )) *major = *minor = *patch = 0;
}

static void bridge_max_es_version( int *major, int *minor )
{
    if (!wmgl_bridge_driver( WMGL_BRIDGE_MAX_ES_VERSION, P(major), P(minor), 0, 0, 0, 0 )) *major = *minor = 0;
}

static void bridge_batch_begin( void )
{
    wmgl_bridge_driver( WMGL_BRIDGE_BATCH_BEGIN, 0, 0, 0, 0, 0, 0 );
}

static void bridge_batch_end( void )
{
    wmgl_bridge_driver( WMGL_BRIDGE_BATCH_END, 0, 0, 0, 0, 0, 0 );
}

/* For 32-bit programs (unix_wow64.c): the host allocates buffer storage below 4 GiB itself, the guest's allocator
 * functions being guest code. */
static void bridge_set_buffer_memory( void *(*allocate)( size_t ), void (*release)( void *, size_t ) )
{
    (void)allocate;
    (void)release;
    wmgl_bridge_driver( WMGL_BRIDGE_BUFFER_MEMORY_LOW, 0, 0, 0, 0, 0, 0 );
}

static BOOL core_has( const char *name )
{
    return wmgl_bridge_driver( WMGL_BRIDGE_HAS, P(name), 0, 0, 0, 0, 0 ) != 0;
}

void *wmgl_bridge_core_symbol( const char *name )
{
    static const struct { const char *name; void *function; } optional[] =
    {
        {"wmgl_batch_begin", bridge_batch_begin},
        {"wmgl_batch_end", bridge_batch_end},
        {"wmgl_set_buffer_memory", bridge_set_buffer_memory},
        {"wmgl_max_es_version", bridge_max_es_version},
    };
    unsigned int i;
    for (i = 0; i < ARRAY_SIZE(optional); i++)
        if (!strcmp( name, optional[i].name )) return core_has( name ) ? optional[i].function : NULL;
    return NULL;  /* the core's log and the rest: the module logs to stderr */
}

BOOL wmgl_bridge_load_core( void )
{
    int status = bridge_initialize( WMGL_DRIVER_ABI_VERSION );
    if (status)
    {
        WMGL_ERR( "the WineMetalGL bridge has no core (status %d): is libwinemetalgl_bridge.dylib in FEXDARWIN_THUNKS?\n",
                  status );
        return FALSE;
    }
    wmgl.initialize = bridge_initialize;
    wmgl.get_pixel_formats = bridge_get_pixel_formats;
    wmgl.surface_create_window = bridge_surface_create_window;
    wmgl.surface_create_pbuffer = bridge_surface_create_pbuffer;
    wmgl.surface_destroy = bridge_surface_destroy;
    wmgl.surface_flush = bridge_surface_flush;
    wmgl.surface_swap = bridge_surface_swap;
    wmgl.surface_set_output = core_has( "wmgl_surface_set_output" ) ? bridge_surface_set_output : NULL;
    wmgl.context_create = bridge_context_create;
    wmgl.context_destroy = bridge_context_destroy;
    wmgl.make_current = bridge_make_current;
    wmgl.get_proc_address = bridge_get_proc_address;
    wmgl.renderer_string = bridge_renderer_string;
    wmgl.video_memory_mb = bridge_video_memory_mb;
    wmgl.max_versions = bridge_max_versions;
    wmgl.version = core_has( "wmgl_version" ) ? bridge_version : NULL;
    wmgl_thunk_fill_core();
    WMGL_INFO( "winemetalgl.so: the core runs on the host, through the Linux engine's bridge\n" );
    return TRUE;
}
