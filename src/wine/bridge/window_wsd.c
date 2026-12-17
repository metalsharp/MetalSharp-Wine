/* Windows on the Linux engine (wmgl_window.h): there is no Cocoa view in the game's process; the window server, wsd,
 * shows frames from shared memory instead. Each window surface has a few memfd buffers, attached once to its
 * top-level window's wsd window (WSD_BUFFER_ATTACH, through wineobelisk.so's exported wsd connection, as Neptune's
 * nptunix does). A swap has the core draw the frame into a free one on the GPU (wmgl_surface_present_bytes), then
 * puts it in the window's overlay plane over the client area (WSD_PRESENT_REGION); wsd gives it back once it has
 * replaced it (the release listener). */

#include <dlfcn.h>
#include <errno.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "bridge_guest.h"
#include "wsd_protocol.h"

#define BUFFERS 3

struct frame_buffer
{
    int fd;
    void *memory;
    uint32_t id;    /* wsd's name for it, 0: none */
    int in_use;     /* presented and not given back yet */
};

struct wsd_host
{
    struct wmgl_placement where;
    void *surface;
    int width, height;      /* the surface's */
    uint32_t window_id;     /* its top-level window's wsd window */
    uint32_t named_window;  /* the one that was told the driver's name */
    uint32_t index;         /* in hosts[], for buffer ids */
    uint32_t stride, buffer_width, buffer_height;
    size_t size;
    struct frame_buffer buffers[BUFFERS];
    unsigned int next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t released = PTHREAD_COND_INITIALIZER;
static struct wsd_host *hosts[256];

static BOOL (*p_send)( UINT type, const void *payload, UINT len, int fd );
static void (*p_set_release_listener)( void (*)( UINT, UINT, UINT64 ) );
static UINT64 (*p_next_serial)( void );
static BOOL (*p_client_rect)( UINT window_id, int *x, int *y, UINT *w, UINT *h );

static uint64_t now_ns( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (uint64_t)ts.tv_sec * 1000000000ull + ts.tv_nsec;
}

/* Called on wineobelisk's event thread. */
static void on_release( UINT buffer_id, UINT shown, UINT64 serial )
{
    unsigned int h = (buffer_id >> 4) & 0xff, i = buffer_id & 0xf;
    (void)shown;
    (void)serial;
    if ((buffer_id & 0xf0000000) != 0xc0000000 || i >= BUFFERS) return;
    pthread_mutex_lock( &lock );
    if (hosts[h] && hosts[h]->buffers[i].id == buffer_id)
    {
        hosts[h]->buffers[i].in_use = 0;
        pthread_cond_broadcast( &released );
    }
    pthread_mutex_unlock( &lock );
}

static BOOL bind_wsd( void )
{
    void *handle;
    if (p_send) return TRUE;
    if (!(handle = dlopen( "wineobelisk.so", RTLD_NOW | RTLD_NOLOAD )))
    {
        WMGL_ERR( "wineobelisk.so is not loaded: no window server to show OpenGL frames\n" );
        return FALSE;
    }
    *(void **)&p_set_release_listener = dlsym( handle, "obelisk_wsd_set_release_listener" );
    *(void **)&p_next_serial = dlsym( handle, "obelisk_wsd_next_serial" );
    *(void **)&p_client_rect = dlsym( handle, "obelisk_wsd_client_rect" );
    *(void **)&p_send = dlsym( handle, "obelisk_wsd_send" );
    if (!p_send || !p_set_release_listener || !p_next_serial || !p_client_rect)
    {
        WMGL_ERR( "wineobelisk.so lacks the wsd API\n" );
        p_send = NULL;
        return FALSE;
    }
    p_set_release_listener( on_release );
    return TRUE;
}

void *wmgl_window_create( const struct wmgl_placement *placement, void *device, void **layer )
{
    struct wsd_host *host;
    unsigned int i;
    (void)device;
    if (!(host = calloc( 1, sizeof(*host) ))) return NULL;
    host->where = *placement;
    host->window_id = placement->obelisk_window;
    for (i = 0; i < BUFFERS; i++) host->buffers[i].fd = -1;
    pthread_mutex_lock( &lock );
    for (i = 0; i < ARRAY_SIZE(hosts) && hosts[i]; i++) {}
    if (i == ARRAY_SIZE(hosts))
    {
        pthread_mutex_unlock( &lock );
        free( host );
        return NULL;
    }
    host->index = i;
    hosts[i] = host;
    pthread_mutex_unlock( &lock );
    if (!host->window_id) WMGL_WARN( "window %#llx has no wsd window\n", (unsigned long long)placement->hwnd );
    *layer = host;
    return host;
}

void wmgl_window_place( void *opaque, const struct wmgl_placement *placement )
{
    struct wsd_host *host = opaque;
    pthread_mutex_lock( &lock );
    host->where = *placement;
    if (placement->obelisk_window) host->window_id = placement->obelisk_window;
    pthread_mutex_unlock( &lock );
}

/* wsd shows frames from memory: no screen refresh to pace against. */
double wmgl_window_refresh_period( void *opaque )
{
    (void)opaque;
    return 0.0;
}

/* Under lock. */
static void free_buffers( struct wsd_host *host )
{
    unsigned int i;
    for (i = 0; i < BUFFERS; i++)
    {
        struct frame_buffer *b = &host->buffers[i];
        if (b->id && p_send)
        {
            struct wsd_buffer detach = { b->id };
            p_send( WSD_BUFFER_DETACH, &detach, sizeof(detach), -1 );
        }
        if (b->memory) munmap( b->memory, host->size );
        if (b->fd >= 0) close( b->fd );
        memset( b, 0, sizeof(*b) );
        b->fd = -1;
    }
    host->size = 0;
}

void wmgl_window_destroy( void *opaque )
{
    struct wsd_host *host = opaque;
    if (!host) return;
    pthread_mutex_lock( &lock );
    if (host->window_id && p_send)
    {
        struct wsd_present_region empty;
        memset( &empty, 0, sizeof(empty) );
        empty.present.window_id = host->window_id;
        p_send( WSD_PRESENT_REGION, &empty, sizeof(empty), -1 );  /* 0x0: the overlay plane goes */
    }
    free_buffers( host );
    hosts[host->index] = NULL;
    pthread_mutex_unlock( &lock );
    free( host );
}

/* The core picks its own Metal device on the host. */
void *wmgl_window_default_device( void )
{
    return (void *)1;
}

void wmgl_wsd_bind_surface( void *opaque, void *surface, int width, int height )
{
    struct wsd_host *host = opaque;
    pthread_mutex_lock( &lock );
    host->surface = surface;
    host->width = width;
    host->height = height;
    pthread_mutex_unlock( &lock );
}

/* Under lock. */
static struct wsd_host *host_of( void *surface )
{
    unsigned int i;
    if (!surface) return NULL;
    for (i = 0; i < ARRAY_SIZE(hosts); i++)
        if (hosts[i] && hosts[i]->surface == surface) return hosts[i];
    return NULL;
}

void wmgl_wsd_resize_surface( void *surface, int width, int height )
{
    struct wsd_host *host;
    pthread_mutex_lock( &lock );
    if ((host = host_of( surface )))
    {
        host->width = width;
        host->height = height;
    }
    pthread_mutex_unlock( &lock );
}

void wmgl_wsd_forget_surface( void *surface )
{
    struct wsd_host *host;
    pthread_mutex_lock( &lock );
    if ((host = host_of( surface ))) host->surface = NULL;
    pthread_mutex_unlock( &lock );
}

/* Names WineMetalGL in wsd's Metal HUD, which is the one the frames are shown with: the core's own line
 * (core/metal/hud.mm) is for a layer in its process. Under lock. */
static void name_driver( struct wsd_host *host )
{
    struct { struct wsd_window window; char name[64]; } msg;
    int major = 0, minor = 0, patch = 0, len;
    if (host->named_window == host->window_id) return;
    host->named_window = host->window_id;
    if (wmgl.version) wmgl.version( &major, &minor, &patch );
    len = major ? snprintf( msg.name, sizeof(msg.name), "WineMetalGL %d.%d.%d", major, minor, patch )
                : snprintf( msg.name, sizeof(msg.name), "WineMetalGL" );
    msg.window.window_id = host->window_id;
    p_send( WSD_WINDOW_DRIVER, &msg, sizeof(msg.window) + len, -1 );
}

/* Buffers for the surface's size, attached to its window. Under lock. */
static BOOL ensure_buffers( struct wsd_host *host )
{
    unsigned int i;
    if (host->size && host->buffer_width == (uint32_t)host->width && host->buffer_height == (uint32_t)host->height)
        return TRUE;
    free_buffers( host );
    host->buffer_width = host->width;
    host->buffer_height = host->height;
    host->stride = (host->width * 4 + 255) & ~255u;
    host->size = ((size_t)host->stride * host->height + 16383) & ~(size_t)16383;
    for (i = 0; i < BUFFERS; i++)
    {
        struct frame_buffer *b = &host->buffers[i];
        struct wsd_buffer_attach attach;
        if ((b->fd = memfd_create( "winemetalgl-frame", MFD_CLOEXEC )) < 0 || ftruncate( b->fd, host->size ) < 0 ||
            (b->memory = mmap( NULL, host->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0 )) == MAP_FAILED)
        {
            WMGL_ERR( "no memory for a %ux%u frame: %s\n", host->buffer_width, host->buffer_height, strerror( errno ) );
            b->memory = NULL;
            free_buffers( host );
            return FALSE;
        }
        memset( &attach, 0, sizeof(attach) );
        /* wineobelisk passes the releases of ids with the top bit set to the listener; Neptune's stay below 0xc0000000 */
        attach.buffer_id = 0xc0000000u | (host->index << 4) | i;
        attach.width = host->buffer_width;
        attach.height = host->buffer_height;
        attach.stride = host->stride;
        attach.format = WSD_FMT_BGRA8;
        attach.size = (uint64_t)host->stride * host->buffer_height;
        if (!p_send( WSD_BUFFER_ATTACH, &attach, sizeof(attach), b->fd ))
        {
            WMGL_ERR( "wsd refused a %ux%u frame buffer\n", host->buffer_width, host->buffer_height );
            free_buffers( host );
            return FALSE;
        }
        b->id = attach.buffer_id;
    }
    WMGL_INFO( "window %#llx: %d frame buffers of %ux%u for wsd window %u\n", (unsigned long long)host->where.hwnd, BUFFERS,
               host->buffer_width, host->buffer_height, host->window_id );
    return TRUE;
}

BOOL wmgl_wsd_present( void *surface, int *presented )
{
    struct wsd_host *host;
    struct frame_buffer *b = NULL;
    struct wsd_present_region region;
    struct timespec deadline;
    unsigned int i;
    int x = 0, y = 0;
    UINT w, h;
    uint64_t stride, size, memory;
    int width, height;

    *presented = 0;
    pthread_mutex_lock( &lock );
    if (!(host = host_of( surface )))
    {
        pthread_mutex_unlock( &lock );
        return FALSE;  /* a pbuffer */
    }
    if (!host->window_id || host->width <= 0 || host->height <= 0 || !bind_wsd() || !ensure_buffers( host ))
    {
        pthread_mutex_unlock( &lock );
        return TRUE;
    }
    name_driver( host );
    /* A free buffer, waiting at most 100 ms for wsd to give one back (a frame it never took is then reused). */
    clock_gettime( CLOCK_REALTIME, &deadline );
    deadline.tv_nsec += 100000000;
    if (deadline.tv_nsec >= 1000000000) { deadline.tv_sec++; deadline.tv_nsec -= 1000000000; }
    for (;;)
    {
        for (i = 0; i < BUFFERS && !b; i++)
        {
            struct frame_buffer *candidate = &host->buffers[(host->next + i) % BUFFERS];
            if (!candidate->in_use) b = candidate;
        }
        if (b || pthread_cond_timedwait( &released, &lock, &deadline ) == ETIMEDOUT) break;
    }
    if (!b) b = &host->buffers[host->next % BUFFERS];
    host->next = (unsigned int)(b - host->buffers) + 1;
    b->in_use = 1;
    memory = (uint64_t)(uintptr_t)b->memory;
    size = host->size;
    stride = host->stride;
    width = host->buffer_width;
    height = host->buffer_height;
    pthread_mutex_unlock( &lock );

    if (!wmgl_bridge_driver( WMGL_BRIDGE_SURFACE_PRESENT_BYTES, (uint64_t)(uintptr_t)surface, memory, size, stride, width,
                             height ))
    {
        b->in_use = 0;
        return TRUE;
    }
    w = width;
    h = height;
    if (!p_client_rect( host->window_id, &x, &y, &w, &h ))
    {
        x = y = 0;
        w = width;
        h = height;
    }
    memset( &region, 0, sizeof(region) );
    region.present.window_id = host->window_id;
    region.present.buffer_id = b->id;
    region.present.serial = p_next_serial();
    region.present.client_time_ns = now_ns();
    region.x = x + host->where.x;
    region.y = y + host->where.y;
    region.width = host->where.width > 0 ? (UINT)host->where.width : w;
    region.height = host->where.height > 0 ? (UINT)host->where.height : h;
    *presented = p_send( WSD_PRESENT_REGION, &region, sizeof(region), -1 ) ? 1 : 0;
    return TRUE;
}
