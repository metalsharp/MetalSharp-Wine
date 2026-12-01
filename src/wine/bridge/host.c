/* libwinemetalgl_bridge.dylib: the host side of the Linux engine's WineMetalGL bridge (bridge_abi.h). fexdarwin-run
 * loads it (FEXDARWIN_THUNKS); the guest's winemetalgl.so calls it through two thunks, and it runs the core,
 * libwinemetalgl.dylib next to it, in the game's own process, on the calling thread.
 *
 * Guest memory is host memory at an offset: arguments are translated here (the generated handlers,
 * wine_gl_thunk_host.gen.c, and the commands below), and what the guest reads back must lie in guest memory: buffer
 * storage (wmgl_set_buffer_memory) and returned strings are allocated there, through the guest's own mmap. */
#include <CommonCrypto/CommonDigest.h>
#include <dlfcn.h>
#include <libgen.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "bridge_host.h"
#include "fexdarwin_thunks.h"
#include "winemetalgl/driver.h"

#define GL_ELEMENT_ARRAY_BUFFER_BINDING 0x8895

/* Linux x86-64 */
#define LX_SYS_mmap 9
#define LX_SYS_munmap 11
#define LX_PROT_READ_WRITE 3
#define LX_MAP_PRIVATE_ANONYMOUS 0x22
#define LX_MAP_32BIT 0x40

static struct fexdarwin_thunk_api api;
void **wmgl_bridge_procs;
static void (*p_glGetIntegerv)(GLenum, GLint *);

static struct
{
    int (*initialize)(unsigned int);
    unsigned int (*get_pixel_formats)(struct wmgl_pixel_format *, unsigned int, unsigned int *);
    wmgl_surface *(*surface_create_window)(void *, int, int, int);
    wmgl_surface *(*surface_create_pbuffer)(int, int, int);
    void (*surface_destroy)(wmgl_surface *);
    void (*surface_flush)(wmgl_surface *, unsigned int, int, int, int);
    int (*surface_swap)(wmgl_surface *);
    void (*surface_set_output)(wmgl_surface *, int, int);
    int (*surface_present_bytes)(wmgl_surface *, void *, size_t, size_t, int, int);
    wmgl_context *(*context_create)(int, wmgl_context *, const int *, int *);
    void (*context_destroy)(wmgl_context *);
    int (*make_current)(wmgl_context *, wmgl_surface *, wmgl_surface *);
    void *(*get_proc_address)(const char *);
    const char *(*renderer_string)(void);
    unsigned int (*video_memory_mb)(void);
    void (*max_versions)(int *, int *, int *, int *);
    void (*max_es_version)(int *, int *);
    void (*version)(int *, int *, int *);
    void (*set_buffer_memory)(void *(*)(size_t), void (*)(void *, size_t));
    void (*batch_begin)(void);
    void (*batch_end)(void);
} core;
static void *core_handle;
static int core_ready = -1;  /* -1: not loaded yet, 0: failed, 1: ready */
static pthread_mutex_t core_lock = PTHREAD_MUTEX_INITIALIZER;
static int buffer_memory_low;

/* ------------------------------------------------------------ pointers */

void *wmgl_bridge_pointer(uint64_t guest)
{
    return guest ? (void *)(uintptr_t)(api.guest_base + guest) : NULL;
}

void *wmgl_bridge_pointer_unless_bound(uint64_t guest, unsigned int binding)
{
    GLint bound = 0;
    if (!guest) return NULL;
    if (p_glGetIntegerv) p_glGetIntegerv(binding, &bound);
    return bound ? (void *)(uintptr_t)guest : wmgl_bridge_pointer(guest);
}

static int in_window(const void *host)
{
    uintptr_t h = (uintptr_t)host;
    return h >= api.guest_base && h - api.guest_base < api.window_size;
}

uint64_t wmgl_bridge_guest_pointer(const void *host)
{
    if (!host) return 0;
    if (in_window(host)) return (uintptr_t)host - api.guest_base;
    fprintf(stderr, "winemetalgl bridge: %p is outside guest memory: the guest gets NULL\n", host);
    return 0;
}

/* A pointer GL wrote back: guest memory's as a guest pointer, an offset (below the window) as it is. */
static uint64_t written_pointer(const void *host)
{
    if (!host || in_window(host)) return wmgl_bridge_guest_pointer(host);
    if ((uintptr_t)host < api.guest_base) return (uintptr_t)host;
    return 0;
}

/* -------------------------------------------------------- guest memory */

/* `size` bytes of guest memory, aligned to `alignment` (a power of two of at least 16 KiB): its host address. */
static void *guest_alloc(size_t size, size_t alignment, int low)
{
    const size_t page = 16384;
    size_t length = (size + page - 1) & ~(page - 1);
    int64_t g = api.guest_syscall(LX_SYS_mmap, 0, (int64_t)(length + alignment), LX_PROT_READ_WRITE,
                                  LX_MAP_PRIVATE_ANONYMOUS | (low ? LX_MAP_32BIT : 0), -1, 0);
    uint64_t start, aligned;
    if (g < 0 && g > -4096) return NULL;
    start = (uint64_t)g;
    aligned = (start + alignment - 1) & ~(uint64_t)(alignment - 1);
    if (aligned > start) api.guest_syscall(LX_SYS_munmap, (int64_t)start, (int64_t)(aligned - start), 0, 0, 0, 0);
    if (start + length + alignment > aligned + length)
        api.guest_syscall(LX_SYS_munmap, (int64_t)(aligned + length), (int64_t)(start + length + alignment - aligned - length),
                          0, 0, 0, 0);
    return wmgl_bridge_pointer(aligned);
}

static void *buffer_allocate(size_t size)
{
    return guest_alloc(size, 65536, buffer_memory_low);
}

static void buffer_release(void *memory, size_t size)
{
    const size_t page = 16384;
    if (memory && in_window(memory))
        api.guest_syscall(LX_SYS_munmap, (int64_t)wmgl_bridge_guest_pointer(memory), (int64_t)((size + page - 1) & ~(page - 1)),
                          0, 0, 0, 0);
}

/* Copies of the core's strings in guest memory, made once for each (the core's strings stay). */
static struct { const char *host; uint64_t guest; } strings[512];
static unsigned int string_count;
static char *string_pool;
static size_t string_pool_left;
static pthread_mutex_t string_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t guest_string(const char *host)
{
    uint64_t guest = 0;
    size_t length;
    unsigned int i;
    if (!host) return 0;
    pthread_mutex_lock(&string_lock);
    for (i = 0; i < string_count; i++)
        if (strings[i].host == host) { guest = strings[i].guest; break; }
    if (!guest)
    {
        length = strlen(host) + 1;
        if (length > string_pool_left)
        {
            size_t size = length > 262144 ? length : 262144;
            if ((string_pool = guest_alloc(size, 16384, buffer_memory_low))) string_pool_left = size;
        }
        if (string_pool && length <= string_pool_left)
        {
            memcpy(string_pool, host, length);
            guest = wmgl_bridge_guest_pointer(string_pool);
            string_pool += length;
            string_pool_left -= length;
            if (string_count < sizeof(strings) / sizeof(strings[0]))
                strings[string_count++] = (typeof(strings[0])){host, guest};
        }
    }
    pthread_mutex_unlock(&string_lock);
    return guest;
}

/* --------------------------------------------------------------- core */

static int load_core(void)
{
    Dl_info info;
    char path[4096], *dir;
    unsigned int i;

    pthread_mutex_lock(&core_lock);
    if (core_ready >= 0) goto done;
    core_ready = 0;
    if (!dladdr((void *)load_core, &info) || !info.dli_fname) goto done;
    snprintf(path, sizeof(path), "%s", info.dli_fname);
    dir = dirname(path);
    snprintf(path, sizeof(path), "%s/libwinemetalgl.dylib", dir);
    if (!(core_handle = dlopen(path, RTLD_NOW | RTLD_LOCAL)))
    {
        fprintf(stderr, "winemetalgl bridge: cannot load %s: %s\n", path, dlerror());
        goto done;
    }
#define LOAD(field, name) *(void **)&core.field = dlsym(core_handle, name)
    LOAD(initialize, "wmgl_initialize");
    LOAD(get_pixel_formats, "wmgl_get_pixel_formats");
    LOAD(surface_create_window, "wmgl_surface_create_window");
    LOAD(surface_create_pbuffer, "wmgl_surface_create_pbuffer");
    LOAD(surface_destroy, "wmgl_surface_destroy");
    LOAD(surface_flush, "wmgl_surface_flush");
    LOAD(surface_swap, "wmgl_surface_swap");
    LOAD(surface_set_output, "wmgl_surface_set_output");
    LOAD(surface_present_bytes, "wmgl_surface_present_bytes");
    LOAD(context_create, "wmgl_context_create");
    LOAD(context_destroy, "wmgl_context_destroy");
    LOAD(make_current, "wmgl_make_current");
    LOAD(get_proc_address, "wmgl_get_proc_address");
    LOAD(renderer_string, "wmgl_renderer_string");
    LOAD(video_memory_mb, "wmgl_video_memory_mb");
    LOAD(max_versions, "wmgl_max_versions");
    LOAD(max_es_version, "wmgl_max_es_version");
    LOAD(version, "wmgl_version");
    LOAD(set_buffer_memory, "wmgl_set_buffer_memory");
    LOAD(batch_begin, "wmgl_batch_begin");
    LOAD(batch_end, "wmgl_batch_end");
#undef LOAD
    if (!core.initialize || !core.get_proc_address || !core.surface_create_window || !core.surface_present_bytes ||
        !core.context_create || !core.make_current)
    {
        fprintf(stderr, "winemetalgl bridge: %s lacks what the bridge needs (WineMetalGL 4.3 or later)\n", path);
        goto done;
    }
    if (!(wmgl_bridge_procs = calloc(wmgl_bridge_count, sizeof(void *)))) goto done;
    for (i = 0; i < wmgl_bridge_count; i++) wmgl_bridge_procs[i] = core.get_proc_address(wmgl_bridge_names[i]);
    *(void **)&p_glGetIntegerv = core.get_proc_address("glGetIntegerv");
    /* What the guest maps must be guest memory (glMapBuffer...). */
    if (core.set_buffer_memory) core.set_buffer_memory(buffer_allocate, buffer_release);
    core_ready = 1;
done:
    pthread_mutex_unlock(&core_lock);
    return core_ready;
}

static int ints(uint64_t guest)
{
    return (int)(int64_t)guest;
}

static void driver_call(uint64_t guest_args)
{
    struct wmgl_bridge_driver *call = wmgl_bridge_pointer(guest_args);
    const uint64_t *a = call->args;
    void *p0 = (void *)(uintptr_t)a[0];
    uint64_t ret = 0;

    if (call->op != WMGL_BRIDGE_INITIALIZE && call->op != WMGL_BRIDGE_HAS && core_ready != 1) { call->ret = 0; return; }
    switch (call->op)
    {
    case WMGL_BRIDGE_INITIALIZE:
        ret = load_core() == 1 ? (uint64_t)(int64_t)core.initialize((unsigned int)a[0]) : (uint64_t)-1;
        break;
    case WMGL_BRIDGE_GET_PIXEL_FORMATS:
        ret = core.get_pixel_formats(wmgl_bridge_pointer(a[0]), (unsigned int)a[1], wmgl_bridge_pointer(a[2]));
        break;
    case WMGL_BRIDGE_SURFACE_CREATE_WINDOW:
        ret = (uintptr_t)core.surface_create_window(NULL, ints(a[0]), ints(a[1]), ints(a[2]));
        break;
    case WMGL_BRIDGE_SURFACE_CREATE_PBUFFER:
        ret = (uintptr_t)core.surface_create_pbuffer(ints(a[0]), ints(a[1]), ints(a[2]));
        break;
    case WMGL_BRIDGE_SURFACE_DESTROY: core.surface_destroy(p0); break;
    case WMGL_BRIDGE_SURFACE_FLUSH:
        core.surface_flush(p0, (unsigned int)a[1], ints(a[2]), ints(a[3]), ints(a[4]));
        break;
    case WMGL_BRIDGE_SURFACE_SWAP: ret = (uint64_t)(int64_t)core.surface_swap(p0); break;
    case WMGL_BRIDGE_SURFACE_SET_OUTPUT:
        if (core.surface_set_output) core.surface_set_output(p0, ints(a[1]), ints(a[2]));
        break;
    case WMGL_BRIDGE_SURFACE_PRESENT_BYTES:
        ret = (uint64_t)(int64_t)core.surface_present_bytes(p0, wmgl_bridge_pointer(a[1]), (size_t)a[2], (size_t)a[3],
                                                            ints(a[4]), ints(a[5]));
        break;
    case WMGL_BRIDGE_CONTEXT_CREATE:
        ret = (uintptr_t)core.context_create(ints(a[0]), (wmgl_context *)(uintptr_t)a[1], wmgl_bridge_pointer(a[2]),
                                             wmgl_bridge_pointer(a[3]));
        break;
    case WMGL_BRIDGE_CONTEXT_DESTROY: core.context_destroy(p0); break;
    case WMGL_BRIDGE_MAKE_CURRENT:
        ret = (uint64_t)(int64_t)core.make_current(p0, (wmgl_surface *)(uintptr_t)a[1], (wmgl_surface *)(uintptr_t)a[2]);
        break;
    case WMGL_BRIDGE_RENDERER_STRING: ret = guest_string(core.renderer_string ? core.renderer_string() : NULL); break;
    case WMGL_BRIDGE_VIDEO_MEMORY_MB: ret = core.video_memory_mb ? core.video_memory_mb() : 0; break;
    case WMGL_BRIDGE_MAX_VERSIONS:
        core.max_versions(wmgl_bridge_pointer(a[0]), wmgl_bridge_pointer(a[1]), wmgl_bridge_pointer(a[2]),
                          wmgl_bridge_pointer(a[3]));
        break;
    case WMGL_BRIDGE_MAX_ES_VERSION:
        if ((ret = core.max_es_version != NULL)) core.max_es_version(wmgl_bridge_pointer(a[0]), wmgl_bridge_pointer(a[1]));
        break;
    case WMGL_BRIDGE_VERSION:
        if ((ret = core.version != NULL))
            core.version(wmgl_bridge_pointer(a[0]), wmgl_bridge_pointer(a[1]), wmgl_bridge_pointer(a[2]));
        break;
    case WMGL_BRIDGE_BATCH_BEGIN: if (core.batch_begin) core.batch_begin(); break;
    case WMGL_BRIDGE_BATCH_END: if (core.batch_end) core.batch_end(); break;
    case WMGL_BRIDGE_BUFFER_MEMORY_LOW: buffer_memory_low = 1; ret = 1; break;
    case WMGL_BRIDGE_HAS:
    {
        const char *name = wmgl_bridge_pointer(a[0]);
        ret = name && load_core() == 1 && dlsym(core_handle, name) != NULL;
        break;
    }
    }
    call->ret = ret;
}

static void gl_call(uint64_t guest_args)
{
    struct wmgl_bridge_gl *call = wmgl_bridge_pointer(guest_args);
    if (call->id >= wmgl_bridge_count || !wmgl_bridge_procs || !wmgl_bridge_procs[call->id])
    {
        call->ret = 0;
        return;
    }
    wmgl_bridge_handlers[call->id](call->args, &call->ret);
}

/* ------------------------------------------------- hand-written commands */


static unsigned int index_of(const char *name)
{
    /* wmgl_bridge_names is sorted (tools/gen/thunk_gen.py) */
    unsigned int low = 0, high = wmgl_bridge_count;
    while (low < high)
    {
        unsigned int mid = (low + high) / 2;
        int c = strcmp(wmgl_bridge_names[mid], name);
        if (!c) return mid;
        if (c < 0) low = mid + 1;
        else high = mid;
    }
    return 0;
}

/* The host pointers of an array of `count` guest pointers (NULL when the array is), in `buffer` when it fits. */
static const void **pointer_array(uint64_t guest, int64_t count, const void **buffer, size_t room, int offsets)
{
    const uint64_t *items = wmgl_bridge_pointer(guest);
    const void **out;
    int64_t i;
    if (!items || count <= 0) return NULL;
    out = (size_t)count <= room ? buffer : malloc(count * sizeof(*out));
    if (!out) return NULL;
    for (i = 0; i < count; i++) out[i] = offsets ? (const void *)(uintptr_t)items[i] : wmgl_bridge_pointer(items[i]);
    return out;
}

static void free_array(const void **array, const void **buffer)
{
    if (array && array != buffer) free((void *)array);
}

#define ARG(type, i) ({ type v_; memcpy(&v_, &args[i], sizeof(v_)); v_; })

void manual_glGetString(const uint64_t *args, uint64_t *ret)
{
    const GLubyte *(*fn)(GLenum) = (void *)wmgl_bridge_procs[index_of("glGetString")];
    *ret = guest_string((const char *)fn(ARG(GLenum, 0)));
}

void manual_glGetStringi(const uint64_t *args, uint64_t *ret)
{
    const GLubyte *(*fn)(GLenum, GLuint) = (void *)wmgl_bridge_procs[index_of("glGetStringi")];
    *ret = guest_string((const char *)fn(ARG(GLenum, 0), ARG(GLuint, 1)));
}

static void shader_source(const char *name, const uint64_t *args)
{
    void (*fn)(GLuint, GLsizei, const GLchar *const *, const GLint *) = (void *)wmgl_bridge_procs[index_of(name)];
    const void *buffer[64], **strings = pointer_array(args[2], ARG(GLsizei, 1), buffer, 64, 0);
    fn(ARG(GLuint, 0), ARG(GLsizei, 1), (const GLchar *const *)strings, wmgl_bridge_pointer(args[3]));
    free_array(strings, buffer);
}

void manual_glShaderSource(const uint64_t *args, uint64_t *ret) { shader_source("glShaderSource", args); *ret = 0; }
void manual_glShaderSourceARB(const uint64_t *args, uint64_t *ret) { shader_source("glShaderSourceARB", args); *ret = 0; }

static void create_shader_program(const char *name, const uint64_t *args, uint64_t *ret)
{
    GLuint (*fn)(GLenum, GLsizei, const GLchar *const *) = (void *)wmgl_bridge_procs[index_of(name)];
    const void *buffer[64], **strings = pointer_array(args[2], ARG(GLsizei, 1), buffer, 64, 0);
    *ret = fn(ARG(GLenum, 0), ARG(GLsizei, 1), (const GLchar *const *)strings);
    free_array(strings, buffer);
}

void manual_glCreateShaderProgramv(const uint64_t *args, uint64_t *ret) { create_shader_program("glCreateShaderProgramv", args, ret); }
void manual_glCreateShaderProgramvEXT(const uint64_t *args, uint64_t *ret) { create_shader_program("glCreateShaderProgramvEXT", args, ret); }

static void feedback_varyings(const char *name, const uint64_t *args)
{
    void (*fn)(GLuint, GLsizei, const GLchar *const *, GLenum) = (void *)wmgl_bridge_procs[index_of(name)];
    const void *buffer[64], **names = pointer_array(args[2], ARG(GLsizei, 1), buffer, 64, 0);
    fn(ARG(GLuint, 0), ARG(GLsizei, 1), (const GLchar *const *)names, ARG(GLenum, 3));
    free_array(names, buffer);
}

void manual_glTransformFeedbackVaryings(const uint64_t *args, uint64_t *ret) { feedback_varyings("glTransformFeedbackVaryings", args); *ret = 0; }
void manual_glTransformFeedbackVaryingsEXT(const uint64_t *args, uint64_t *ret) { feedback_varyings("glTransformFeedbackVaryingsEXT", args); *ret = 0; }

void manual_glGetUniformIndices(const uint64_t *args, uint64_t *ret)
{
    void (*fn)(GLuint, GLsizei, const GLchar *const *, GLuint *) = (void *)wmgl_bridge_procs[index_of("glGetUniformIndices")];
    const void *buffer[64], **names = pointer_array(args[2], ARG(GLsizei, 1), buffer, 64, 0);
    fn(ARG(GLuint, 0), ARG(GLsizei, 1), (const GLchar *const *)names, wmgl_bridge_pointer(args[3]));
    free_array(names, buffer);
    *ret = 0;
}

static void multi_draw_elements(const char *name, const uint64_t *args, int base_vertex)
{
    GLint element_buffer = 0;
    const GLsizei drawcount = ARG(GLsizei, 4);
    const void *buffer[256], **indices;
    if (p_glGetIntegerv) p_glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &element_buffer);
    indices = pointer_array(args[3], drawcount, buffer, 256, element_buffer != 0);
    if (base_vertex)
    {
        void (*fn)(GLenum, const GLsizei *, GLenum, const void *const *, GLsizei, const GLint *) =
            (void *)wmgl_bridge_procs[index_of(name)];
        fn(ARG(GLenum, 0), wmgl_bridge_pointer(args[1]), ARG(GLenum, 2), indices, drawcount, wmgl_bridge_pointer(args[5]));
    }
    else
    {
        void (*fn)(GLenum, const GLsizei *, GLenum, const void *const *, GLsizei) = (void *)wmgl_bridge_procs[index_of(name)];
        fn(ARG(GLenum, 0), wmgl_bridge_pointer(args[1]), ARG(GLenum, 2), indices, drawcount);
    }
    free_array(indices, buffer);
}

void manual_glMultiDrawElements(const uint64_t *args, uint64_t *ret) { multi_draw_elements("glMultiDrawElements", args, 0); *ret = 0; }
void manual_glMultiDrawElementsEXT(const uint64_t *args, uint64_t *ret) { multi_draw_elements("glMultiDrawElementsEXT", args, 0); *ret = 0; }
void manual_glMultiDrawElementsBaseVertex(const uint64_t *args, uint64_t *ret) { multi_draw_elements("glMultiDrawElementsBaseVertex", args, 1); *ret = 0; }
void manual_glMultiDrawElementsBaseVertexEXT(const uint64_t *args, uint64_t *ret) { multi_draw_elements("glMultiDrawElementsBaseVertexEXT", args, 1); *ret = 0; }

/* The debug callbacks the guest installs are guest code, which the core cannot call: the core gets none (the
 * guest's winemetalgl.so answers glGetPointerv for them itself, unix_main.c). */
static void get_pointer(const char *name, const uint64_t *args)
{
    void (*fn)(GLenum, void **) = (void *)wmgl_bridge_procs[index_of(name)];
    uint64_t *out = wmgl_bridge_pointer(args[1]);
    void *value = NULL;
    if (!out) return;
    fn(ARG(GLenum, 0), &value);
    *out = written_pointer(value);
}

void manual_glGetPointerv(const uint64_t *args, uint64_t *ret) { get_pointer("glGetPointerv", args); *ret = 0; }
void manual_glGetPointervEXT(const uint64_t *args, uint64_t *ret) { get_pointer("glGetPointervEXT", args); *ret = 0; }
void manual_glGetPointervKHR(const uint64_t *args, uint64_t *ret) { get_pointer("glGetPointervKHR", args); *ret = 0; }

static void get_pointer2(const char *name, const uint64_t *args)
{
    void (*fn)(GLuint, GLenum, void **) = (void *)wmgl_bridge_procs[index_of(name)];
    uint64_t *out = wmgl_bridge_pointer(args[2]);
    void *value = NULL;
    if (!out) return;
    fn(ARG(GLuint, 0), ARG(GLenum, 1), &value);
    *out = written_pointer(value);
}

void manual_glGetVertexAttribPointerv(const uint64_t *args, uint64_t *ret) { get_pointer2("glGetVertexAttribPointerv", args); *ret = 0; }
void manual_glGetVertexAttribPointervARB(const uint64_t *args, uint64_t *ret) { get_pointer2("glGetVertexAttribPointervARB", args); *ret = 0; }
void manual_glGetBufferPointerv(const uint64_t *args, uint64_t *ret) { get_pointer2("glGetBufferPointerv", args); *ret = 0; }
void manual_glGetBufferPointervARB(const uint64_t *args, uint64_t *ret) { get_pointer2("glGetBufferPointervARB", args); *ret = 0; }
void manual_glGetBufferPointervOES(const uint64_t *args, uint64_t *ret) { get_pointer2("glGetBufferPointervOES", args); *ret = 0; }
void manual_glGetNamedBufferPointerv(const uint64_t *args, uint64_t *ret) { get_pointer2("glGetNamedBufferPointerv", args); *ret = 0; }

void manual_glDebugMessageCallback(const uint64_t *args, uint64_t *ret) { (void)args; *ret = 0; }
void manual_glDebugMessageCallbackARB(const uint64_t *args, uint64_t *ret) { (void)args; *ret = 0; }
void manual_glDebugMessageCallbackAMD(const uint64_t *args, uint64_t *ret) { (void)args; *ret = 0; }
void manual_glDebugMessageCallbackKHR(const uint64_t *args, uint64_t *ret) { (void)args; *ret = 0; }

/* ptr names a sync object: the core's handle, passed as it is. */
static void object_ptr_label(const char *name, const uint64_t *args)
{
    void (*fn)(const void *, GLsizei, const GLchar *) = (void *)wmgl_bridge_procs[index_of(name)];
    fn((const void *)(uintptr_t)args[0], ARG(GLsizei, 1), wmgl_bridge_pointer(args[2]));
}

void manual_glObjectPtrLabel(const uint64_t *args, uint64_t *ret) { object_ptr_label("glObjectPtrLabel", args); *ret = 0; }
void manual_glObjectPtrLabelKHR(const uint64_t *args, uint64_t *ret) { object_ptr_label("glObjectPtrLabelKHR", args); *ret = 0; }

static void get_object_ptr_label(const char *name, const uint64_t *args)
{
    void (*fn)(const void *, GLsizei, GLsizei *, GLchar *) = (void *)wmgl_bridge_procs[index_of(name)];
    fn((const void *)(uintptr_t)args[0], ARG(GLsizei, 1), wmgl_bridge_pointer(args[2]), wmgl_bridge_pointer(args[3]));
}

void manual_glGetObjectPtrLabel(const uint64_t *args, uint64_t *ret) { get_object_ptr_label("glGetObjectPtrLabel", args); *ret = 0; }
void manual_glGetObjectPtrLabelKHR(const uint64_t *args, uint64_t *ret) { get_object_ptr_label("glGetObjectPtrLabelKHR", args); *ret = 0; }

/* -------------------------------------------------------------- exports */

static struct fexdarwin_thunk_export exports[2];

const struct fexdarwin_thunk_export *fexdarwin_thunk_init(const struct fexdarwin_thunk_api *host, size_t *count)
{
    if (!host || host->version != FEXDARWIN_THUNK_API_VERSION) return NULL;
    api = *host;
    CC_SHA256(WMGL_BRIDGE_DRIVER_THUNK, (CC_LONG)strlen(WMGL_BRIDGE_DRIVER_THUNK), exports[0].sha256);
    exports[0].function = driver_call;
    CC_SHA256(WMGL_BRIDGE_GL_THUNK, (CC_LONG)strlen(WMGL_BRIDGE_GL_THUNK), exports[1].sha256);
    exports[1].function = gl_call;
    *count = 2;
    return exports;
}
