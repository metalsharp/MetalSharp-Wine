/* WineMetalGL driver ABI: the C interface the Wine module (src/wine/unix)
 * uses to drive the WineMetalGL core (libwinemetalgl.dylib). The module loads
 * the library with dlopen and resolves these symbols with dlsym; GL entry points are obtained
 * through wmgl_get_proc_address, never as exported symbols.
 *
 * Every function is called on the Unix side of Wine. Pointers are host
 * pointers. Contexts and surfaces are opaque handles owned by the core.
 *
 * Bump WMGL_DRIVER_ABI_VERSION whenever a struct or signature changes; the
 * core refuses to initialise for a different version.
 */
#ifndef WINEMETALGL_DRIVER_H
#define WINEMETALGL_DRIVER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WMGL_DRIVER_ABI_VERSION 1

struct wmgl_pixel_format
{
    int draw_to_window;
    int draw_to_pbuffer;
    int double_buffer;
    int stereo;
    int color_bits;        /* cColorBits, WGL_COLOR_BITS_ARB: red + green + blue, and alpha where the format
                              has it, as Windows drivers count them (32 for RGBA8) */
    int red_bits, green_bits, blue_bits, alpha_bits;
    int red_shift, green_shift, blue_shift, alpha_shift;
    int depth_bits;
    int stencil_bits;
    int accum_bits;        /* total accumulation bits (compatibility profile) */
    int aux_buffers;
    int sample_buffers;
    int samples;
    int srgb_capable;
    int float_components;
    int max_pbuffer_width, max_pbuffer_height, max_pbuffer_pixels;
};

/* Context creation errors reported through *error. */
#define WMGL_ERROR_NONE             0
#define WMGL_ERROR_INVALID_VERSION  1  /* ERROR_INVALID_VERSION_ARB */
#define WMGL_ERROR_INVALID_PROFILE  2  /* ERROR_INVALID_PROFILE_ARB */
#define WMGL_ERROR_INVALID_ATTRIB   3
#define WMGL_ERROR_BAD_SHARE        4
#define WMGL_ERROR_NO_DEVICE        5  /* no Metal device */

/* Flags for wmgl_surface_flush (mirror win32u's GL_FLUSH_* bits). */
#define WMGL_FLUSH_FINISHED  0x01
#define WMGL_FLUSH_INTERVAL  0x02
#define WMGL_FLUSH_UPDATED   0x04
#define WMGL_FLUSH_PRESENT   0x08

typedef struct wmgl_context wmgl_context;
typedef struct wmgl_surface wmgl_surface;

/* Returns 0 on success. Makes no Metal device: the first context or surface
 * does, so a process that never draws leaves Metal untouched (Metal takes a
 * shader cache path only before the process's first device). On a machine
 * without a Metal device wmgl_context_create fails with WMGL_ERROR_NO_DEVICE. */
int wmgl_initialize(unsigned int abi_version);

/* Fills up to max formats; returns the total count. *onscreen receives the
 * number of formats (at the start of the list) usable for windows. Format
 * numbers passed back to the core are 1-based indices into this list. */
unsigned int wmgl_get_pixel_formats(struct wmgl_pixel_format *formats, unsigned int max, unsigned int *onscreen);

/* layer is a CAMetalLayer*; width/height are in device pixels. */
wmgl_surface *wmgl_surface_create_window(void *layer, int format, int width, int height);
wmgl_surface *wmgl_surface_create_pbuffer(int format, int width, int height);
void wmgl_surface_destroy(wmgl_surface *surface);
void wmgl_surface_flush(wmgl_surface *surface, unsigned int flags, int width, int height, int interval);
int wmgl_surface_swap(wmgl_surface *surface);
/* Draws the surface's back buffer, as wmgl_surface_swap draws it into the window, into memory instead: BGRA8,
 * `stride` bytes a row, top row first, for hosts whose window server shows frames from memory (the Linux engine's
 * wsd). `bytes` and `length` are page-aligned and `stride` a multiple of 256; returns 1 once the GPU has written the
 * frame. Optional: cores before 4.3.0 do not export it. */
int wmgl_surface_present_bytes(wmgl_surface *surface, void *bytes, size_t length, size_t stride, int width, int height);
/* The size a window surface is shown at, in device pixels (0, 0: its own):
 * the back buffer is scaled up to it (MetalFX spatial) when it is larger. */
void wmgl_surface_set_output(wmgl_surface *surface, int width, int height);
/* The refresh period, in seconds, of the screen a window surface is shown on
 * (0: unknown), which paces swap intervals above 1 and frame rate limits;
 * the host calls it again when the window moves to another screen or the
 * screen's refresh rate changes. Optional: cores before 4.8.0 do not export it. */
void wmgl_surface_set_refresh(wmgl_surface *surface, double period);

/* attribs: WGL_CONTEXT_* name/value pairs terminated by 0, may be NULL. */
wmgl_context *wmgl_context_create(int format, wmgl_context *share, const int *attribs, int *error);
void wmgl_context_destroy(wmgl_context *context);
/* Makes the context current on the calling thread (NULL releases). */
int wmgl_make_current(wmgl_context *context, wmgl_surface *draw, wmgl_surface *read);

void *wmgl_get_proc_address(const char *name);

/* Renderer information for WGL_WINE_query_renderer. */
const char *wmgl_renderer_string(void);
unsigned int wmgl_video_memory_mb(void);
void wmgl_max_versions(int *core_major, int *core_minor, int *compat_major, int *compat_minor);
/* The highest OpenGL ES version of contexts created with
 * WGL_CONTEXT_ES_PROFILE_BIT_EXT. Optional: cores before OpenGL ES do not
 * export it. */
void wmgl_max_es_version(int *major, int *minor);
/* WineMetalGL's own version (WGL_RENDERER_VERSION_WINE). Optional: cores
 * before 2.0.0 do not export it. */
void wmgl_version(int *major, int *minor, int *patch);
/* Memory for buffer objects' storage, for hosts whose clients see part of
 * the address space only (32-bit Windows applications under Wine's wow64,
 * which must be able to address mapped buffers): `allocate` returns memory
 * of at least `size` bytes aligned to 64 KiB (NULL on failure), `release`
 * frees it. Call before creating contexts. Optional: cores before 3.0.0 do
 * not export it. */
void wmgl_set_buffer_memory(void *(*allocate)(size_t size), void (*release)(void *memory, size_t size));

/* A game's own settings: the text of winemetalgl.conf beside its .exe
 * (WINEMETALGL_*=value lines, as in the settings file), over the settings
 * file's values and under the environment's. Call before creating contexts.
 * Optional: cores before 4.0.0 do not export it. */
void wmgl_apply_game_settings(const char *text);
/* Diagnostics, for tests: the WINEMETALGL_STATS counters of the calling
 * thread (src/core/stats.h). wmgl_stats_enable(1) counts without logging
 * (0 stops counting unless WINEMETALGL_STATS is set), wmgl_stats_reset zeroes
 * the counters, and wmgl_stats_counter reads one by name ("draws", "waits",
 * "commits", "indirectGpu", "tessMetal", "passEnds.commit", ...), returning
 * 0 for an unknown name. Optional: cores before 3.2.0 do not export them. */
/* One autorelease pool around a batch of GL calls instead of one per call
 * (the Wine module's batches, src/wine/unix/unix_main.c). */
void wmgl_batch_begin(void);
void wmgl_batch_end(void);

void wmgl_stats_enable(int enable);
void wmgl_stats_reset(void);
int wmgl_stats_counter(const char *name, unsigned long long *value);
/* Logging (src/core/util/log.h), so that the Wine module's messages share
 * the core's levels, log file and crash history. wmgl_log_set_host names the
 * program (the Windows executable's path) and the host (Wine's version) for
 * the banner and the log file's name; call it before wmgl_initialize.
 * wmgl_log_level returns the highest level (0 error .. 3 trace, -1 none) that
 * a category ("wine", "pe", ...; unknown names are "wine") keeps, so callers
 * can skip building messages; wmgl_log_write logs one message (a trailing
 * newline is dropped). Optional: cores before 3.3.0 do not export them. */
void wmgl_log_set_host(const char *program, const char *host_version);
int wmgl_log_level(const char *category);
void wmgl_log_write(int level, const char *category, const char *text);

/* For MetalVR (WGL_WMGL_metalvr_interop). Optional: cores up to 4.7.1 do not
 * export them.
 * wmgl_export_texture_iosurface gives the current context's 2D texture
 * immutable storage of one level in an IOSurface other processes can look up,
 * in GL_RGBA8, GL_SRGB8_ALPHA8 or GL_RGBA16F, and returns the surface's ID
 * (0: not possible). Its row 0 is the texture's, at the bottom of the image.
 * wmgl_mark_frame flushes the current context and returns a mark that
 * completes with all the work its share group has flushed (0: none runs).
 * wmgl_wait_frame_mark needs no current context. It waits up to timeout_ms
 * (~0u: without limit) and returns 1 once the mark is complete. */
unsigned int wmgl_export_texture_iosurface(unsigned int texture, unsigned int internalformat, int width, int height);
unsigned long long wmgl_mark_frame(void);
int wmgl_wait_frame_mark(unsigned long long mark, unsigned int timeout_ms);

/* Objects shared with OpenCL (cl_khr_gl_sharing), for MetalCL, which runs in
 * the same process on the same Metal device but on a queue of its own.
 * Optional: older cores do not export these.
 *
 * A wmgl_share_group stands for a context's objects and outlives the context.
 * A wmgl_shared_object is a buffer, texture image or renderbuffer of it whose
 * Metal storage stays as it is from then on, until the program specifies it
 * anew (OpenCL leaves that undefined). Both are released with their release
 * function, on any thread.
 *
 * OpenCL and OpenGL take turns with an object. wmgl_shared_acquire flushes the
 * calling thread's context and returns once the GPU has done all of the
 * group's flushed work. wmgl_shared_return gives objects back when OpenCL's
 * work on them has been submitted: what OpenGL does from then on waits for
 * that work, until wmgl_shared_finished(ticket) says that it is done, which
 * must happen, also if it failed. */
typedef struct wmgl_share_group wmgl_share_group;
typedef struct wmgl_shared_object wmgl_shared_object;

#define WMGL_SHARED_BUFFER       0x8892  /* GL_ARRAY_BUFFER, for any buffer object */
#define WMGL_SHARED_RENDERBUFFER 0x8D41  /* GL_RENDERBUFFER; others are texture targets or cube map faces */

#define WMGL_SHARE_NO_OBJECT     1  /* no such object, or it has no storage */
#define WMGL_SHARE_BAD_TARGET    2  /* not the texture's target, or one that is not shared */
#define WMGL_SHARE_BAD_LEVEL     3
#define WMGL_SHARE_BAD_FORMAT    4  /* not stored as OpenCL would read it: depth, compressed, RGB, ... */
#define WMGL_SHARE_MULTISAMPLE   5
#define WMGL_SHARE_NO_CONTEXT    6  /* the storage must change, and no context of the group is current */

struct wmgl_shared_info
{
    void *storage;                  /* id<MTLBuffer> or id<MTLTexture>, kept by the shared object */
    unsigned long long offset, size;  /* bytes: a buffer's, or a buffer texture's range */
    unsigned int target;            /* the object's: WMGL_SHARED_*, or a texture's target */
    unsigned int internal_format;   /* sized */
    unsigned int level, levels;     /* in the Metal texture: the level, and how many it has */
    unsigned int slice;             /* a cube map face's */
    unsigned int width, height, depth;  /* of the level; layers count as depth (a 1D array's as height) */
};

wmgl_share_group *wmgl_share_group_of(wmgl_context *context);
void wmgl_share_group_release(wmgl_share_group *group);
wmgl_shared_object *wmgl_shared_create(wmgl_share_group *group, unsigned int target, unsigned int name, int level,
                                       struct wmgl_shared_info *info, int *error);
void wmgl_shared_release(wmgl_shared_object *object);
/* 1: the objects still have the storage wmgl_shared_create gave. */
int wmgl_shared_acquire(wmgl_shared_object *const *objects, unsigned int count);
unsigned long long wmgl_shared_return(wmgl_shared_object *const *objects, unsigned int count);
void wmgl_shared_finished(wmgl_share_group *group, unsigned long long ticket);

#ifdef __cplusplus
}
#endif

#endif /* WINEMETALGL_DRIVER_H */
