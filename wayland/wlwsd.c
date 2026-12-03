/* wlwsd: a Wayland compositor for the engine's guest whose windows are wsd's (see ../wsd/PROTOCOL.md).
 *
 * An x86-64 Linux program run inside the engine. Linux programs that draw with Wayland (GTK, Qt, SDL, Tauri) connect to
 * it at $XDG_RUNTIME_DIR/$WAYLAND_DISPLAY, and each of their toplevels and popups becomes a Cocoa window of wsd, which
 * presents it with Metal and sends back the mouse, the keyboard and the window's moves. No X server and no VNC: the
 * windows are the Mac's own.
 *
 * What it serves: wl_compositor 4, wl_subcompositor 1, wl_shm (libwayland's), wl_output 3, wl_seat 5 (pointer and
 * keyboard), xdg_wm_base 2 (toplevels and popups), wl_data_device_manager 3 (inside the guest only). A window's
 * picture is its surface tree, composed in software into a buffer shared with wsd: shared-memory clients, which
 * is what toolkits draw with when they have no GPU. GPU buffers (linux-dmabuf) come later.
 *
 * Coordinates: wsd speaks pixels at its effective scale S (2 on a Retina screen); wl_output says scale S, so a
 * toolkit draws S times as many pixels as its logical size. A window's wsd size is its window geometry times S.
 *
 * Keyboard: the Mac's virtual keycodes become evdev ones, and the keymap is an XKB keymap (evdev keycodes, us
 * layout) read from the file WLWSD_KEYMAP names. Command and Control both act as Control, so Cmd-C copies.
 *
 * Usage: wlwsd [--socket NAME]   with WINE_OBELISK_SOCKET or WSD_SOCKET the path of wsd's socket. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server.h>
#include "xdg-shell-server-protocol.h"
#include "wsd_protocol.h"

#define NBUF 2                      /* wsd buffers per window: 16 windows fit in its 32 */
#define ALIGN_STRIDE 256

static void logf_(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("wlwsd: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
#define LOG(...) logf_(__VA_ARGS__)

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static uint32_t now_ms(void) { return (uint32_t)(now_ns() / 1000000ull); }

/* ---- state ------------------------------------------------------------------------------------- */

struct win;

enum role { ROLE_NONE, ROLE_XDG, ROLE_SUB, ROLE_CURSOR };

struct surf {
    struct wl_resource *res;
    enum role role;
    /* pending */
    struct wl_resource *p_buffer;
    int p_attached;
    int32_t p_scale;
    struct wl_list p_frames;        /* wl_callback resources (link via wl_resource_get_link) */
    struct wl_listener p_buffer_destroy;
    /* current */
    struct wl_resource *buffer;     /* held until replaced */
    struct wl_listener buffer_destroy;
    int32_t scale;
    int32_t bw, bh;                 /* current buffer size in pixels */
    struct xsurf *xs;               /* ROLE_XDG */
    struct sub *sub;                /* ROLE_SUB */
    struct wl_list subs;            /* struct sub.link, bottom to top */
    struct wl_list link;            /* all surfaces */
};

struct sub {
    struct wl_resource *res;
    struct surf *s, *parent;
    int32_t x, y, px, py;
    int pos_pending;
    struct wl_list link;            /* parent's subs */
};

struct buf {
    uint32_t id;
    int fd;
    uint8_t *map;
    size_t size;
    uint32_t w, h, stride;
    int busy;
};

struct win {
    uint32_t id;
    struct xsurf *xs;
    int popup;
    struct win *parent;
    struct buf b[NBUF];
    int created, shown;
    int32_t x, y;                   /* content top-left, screen pixels */
    uint32_t w, h;                  /* wsd content size, pixels */
    int dirty;
    struct wl_list frames;          /* committed frame callbacks waiting for a present */
    struct wl_list link;
};

struct xsurf {
    struct wl_resource *res;        /* xdg_surface */
    struct wl_resource *role_res;   /* xdg_toplevel or xdg_popup */
    struct surf *s;
    int is_popup;
    struct xsurf *parent;           /* popup parent */
    int32_t gx, gy, gw, gh, has_geom;
    int32_t pgx, pgy, pgw, pgh, p_has_geom;
    uint32_t last_serial;
    int configured;
    struct win *win;
    /* toplevel */
    char title[256];
    int maximized, fullscreen, want_max, want_full;
    int32_t saved_w, saved_h, saved_x, saved_y;
    int32_t cfg_w, cfg_h;           /* last configured logical size */
    /* popup */
    int32_t pop_x, pop_y, pop_w, pop_h; /* logical, relative to the parent's window geometry */
    int grab;
};

struct positioner {
    int32_t w, h, ax, ay, aw, ah, ox, oy;
    uint32_t anchor, gravity, adjust;
};

static struct wl_display *dpy;
static int wsd_fd = -1;
static struct wsd_hello_reply hello;
static int S = 1;                   /* output scale */
static struct wl_list surfaces, windows;
static struct wl_list seats;        /* wl_seat resources */
static struct wl_list pointers, keyboards;
static struct surf *ptr_focus;
static struct win *ptr_win;
static struct surf *kbd_focus;
static uint32_t win_ids_used;       /* bitmask of wsd window ids 1..16 */
static uint32_t buf_ids_used;       /* bitmask 1..32 */
static int keymap_fd = -1;
static uint32_t keymap_size;
static uint32_t mods_depressed, mods_locked;
static int caps_on;
static uint32_t last_button_serial;
static int buttons_down;
static uint32_t cursor_next = WSD_CURSOR_FIRST_DEFINED;
static int cursor_hidden;
static struct surf *cursor_surf;
static int32_t cursor_hx, cursor_hy;
/* interactive move / resize */
static struct win *drag_win;
static int drag_kind;               /* 1 move, 2 resize */
static uint32_t drag_edges;
static float drag_gx, drag_gy;      /* grab point, window pixels */
static int32_t drag_x0, drag_y0, drag_w0, drag_h0;
static float drag_sx, drag_sy;      /* screen-pixel pointer at grab */

/* ---- wsd connection ------------------------------------------------------------------------------ */

static int send_all(int fd, const void *p, size_t n)
{
    const char *c = p;
    while (n) {
        ssize_t w = send(fd, c, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        c += w;
        n -= (size_t)w;
    }
    return 0;
}

static void wsd_send(uint32_t type, const void *a, size_t alen, const void *b, size_t blen, int fd)
{
    struct wsd_hdr h = { type, (uint32_t)(alen + blen) };
    if (h.len > WSD_MAX_PAYLOAD) return;
    char msg[sizeof h + WSD_MAX_PAYLOAD];
    memcpy(msg, &h, sizeof h);
    if (alen) memcpy(msg + sizeof h, a, alen);
    if (blen) memcpy(msg + sizeof h + alen, b, blen);
    size_t n = sizeof h + alen + blen;
    if (fd >= 0) {
        union { struct cmsghdr c; char b[CMSG_SPACE(sizeof(int))]; } u;
        memset(&u, 0, sizeof u);
        struct iovec iov = { msg, n };
        struct msghdr m = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = u.b, .msg_controllen = sizeof u.b };
        struct cmsghdr *c = CMSG_FIRSTHDR(&m);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        memcpy(CMSG_DATA(c), &fd, sizeof(int));
        ssize_t w;
        do w = sendmsg(wsd_fd, &m, MSG_NOSIGNAL); while (w < 0 && errno == EINTR);
        if (w < 0) { LOG("wsd: sendmsg: %s", strerror(errno)); exit(1); }
        if ((size_t)w < n && send_all(wsd_fd, msg + w, n - (size_t)w) < 0) exit(1);
        return;
    }
    if (send_all(wsd_fd, msg, n) < 0) { LOG("wsd: connection lost"); exit(1); }
}
#define WSD(type, s) wsd_send(type, &(s), sizeof(s), NULL, 0, -1)

static int wsd_connect(const char *path)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un a = { .sun_family = AF_UNIX };
    if (fd < 0 || strlen(path) >= sizeof a.sun_path) return -1;
    strcpy(a.sun_path, path);
    if (connect(fd, (struct sockaddr *)&a, sizeof a) < 0) { close(fd); return -1; }
    return fd;
}

static int read_exact(int fd, void *p, size_t n)
{
    char *c = p;
    while (n) {
        ssize_t r = recv(fd, c, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        c += r;
        n -= (size_t)r;
    }
    return 0;
}

/* ---- buffers and composition -------------------------------------------------------------------- */

static uint32_t alloc_id(uint32_t *mask, int max)
{
    for (int i = 0; i < max; i++)
        if (!(*mask & (1u << i))) { *mask |= 1u << i; return (uint32_t)i + 1; }
    return 0;
}
static void free_id(uint32_t *mask, uint32_t id) { if (id) *mask &= ~(1u << (id - 1)); }

static void buf_free(struct buf *b)
{
    if (b->id) {
        struct wsd_buffer m = { b->id };
        WSD(WSD_BUFFER_DETACH, m);
        free_id(&buf_ids_used, b->id);
    }
    if (b->map) munmap(b->map, b->size);
    if (b->fd >= 0) close(b->fd);
    memset(b, 0, sizeof *b);
    b->fd = -1;
}

static int buf_make(struct buf *b, uint32_t w, uint32_t h)
{
    buf_free(b);
    uint32_t id = alloc_id(&buf_ids_used, WSD_MAX_BUFFERS);
    if (!id) { LOG("out of wsd buffers"); return -1; }
    b->stride = (w * 4 + ALIGN_STRIDE - 1) & ~(uint32_t)(ALIGN_STRIDE - 1);
    b->size = ((size_t)b->stride * h + 65535) & ~(size_t)65535;
    b->fd = memfd_create("wlwsd", MFD_CLOEXEC);
    if (b->fd < 0 || ftruncate(b->fd, (off_t)b->size) < 0) { LOG("memfd: %s", strerror(errno)); free_id(&buf_ids_used, id); return -1; }
    b->map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, b->fd, 0);
    if (b->map == MAP_FAILED) { b->map = NULL; LOG("mmap: %s", strerror(errno)); free_id(&buf_ids_used, id); return -1; }
    b->w = w;
    b->h = h;
    b->id = id;
    struct wsd_buffer_attach a = { id, w, h, b->stride, WSD_FMT_BGRA8, 0, 0, (uint64_t)b->stride * h };
    wsd_send(WSD_BUFFER_ATTACH, &a, sizeof a, NULL, 0, b->fd);
    return 0;
}

/* Blits the surface (and its subsurfaces) at logical (ox, oy) of the window picture, `over` for alpha blending. */
static void blit_surface(struct buf *dst, struct surf *s, int32_t ox, int32_t oy, int over)
{
    struct wl_shm_buffer *sb = s->buffer ? wl_shm_buffer_get(s->buffer) : NULL;
    if (sb) {
        uint32_t fmt = wl_shm_buffer_get_format(sb);
        int sw = wl_shm_buffer_get_width(sb), sh = wl_shm_buffer_get_height(sb);
        int sstride = wl_shm_buffer_get_stride(sb);
        int bs = s->scale > 0 ? s->scale : 1;
        int opaque = fmt == WL_SHM_FORMAT_XRGB8888;
        wl_shm_buffer_begin_access(sb);
        const uint8_t *src = wl_shm_buffer_get_data(sb);
        /* destination pixels of one source pixel: S / bs (an integer when bs divides S, else nearest) */
        int lw = sw / bs, lh = sh / bs;
        int dx0 = ox * S, dy0 = oy * S, dw = lw * S, dh = lh * S;
        for (int dy = 0; dy < dh; dy++) {
            int y = dy0 + dy;
            if (y < 0 || (uint32_t)y >= dst->h) continue;
            int sy = (int)((int64_t)dy * sh / dh);
            const uint32_t *srow = (const uint32_t *)(src + (size_t)sy * sstride);
            uint32_t *drow = (uint32_t *)(dst->map + (size_t)y * dst->stride);
            if (dw == sw && !over) {
                int x0 = dx0, n = dw, sx0 = 0;
                if (x0 < 0) { sx0 = -x0; n += x0; x0 = 0; }
                if (x0 + n > (int)dst->w) n = (int)dst->w - x0;
                if (n <= 0) continue;
                if (opaque) for (int i = 0; i < n; i++) drow[x0 + i] = srow[sx0 + i] | 0xff000000u;
                else memcpy(drow + x0, srow + sx0, (size_t)n * 4);
                continue;
            }
            for (int dx = 0; dx < dw; dx++) {
                int x = dx0 + dx;
                if (x < 0 || (uint32_t)x >= dst->w) continue;
                uint32_t p = srow[(int64_t)dx * sw / dw];
                if (opaque) { drow[x] = p | 0xff000000u; continue; }
                if (!over) { drow[x] = p; continue; }
                uint32_t a = p >> 24;
                if (a == 255) { drow[x] = p; continue; }
                if (a == 0) continue;
                uint32_t d = drow[x], ia = 255 - a, r = 0;
                for (int sh8 = 0; sh8 < 32; sh8 += 8) {
                    uint32_t c = ((p >> sh8) & 255) + (((d >> sh8) & 255) * ia + 127) / 255;
                    r |= (c > 255 ? 255 : c) << sh8;
                }
                drow[x] = r;
            }
        }
        wl_shm_buffer_end_access(sb);
    }
    struct sub *c;
    wl_list_for_each(c, &s->subs, link) blit_surface(dst, c->s, ox + c->x, oy + c->y, 1);
}

static void geometry(struct xsurf *xs, int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    struct surf *s = xs->s;
    int bs = s->scale > 0 ? s->scale : 1;
    if (xs->has_geom && xs->gw > 0 && xs->gh > 0) { *x = xs->gx; *y = xs->gy; *w = xs->gw; *h = xs->gh; return; }
    *x = 0;
    *y = 0;
    *w = s->bw / bs;
    *h = s->bh / bs;
}

static void fire_frames(struct wl_list *list)
{
    struct wl_resource *r, *t;
    uint32_t ms = now_ms();
    wl_resource_for_each_safe(r, t, list) {
        wl_callback_send_done(r, ms);
        wl_resource_destroy(r);
    }
}

static void win_place_popup(struct win *w);

static void win_present(struct win *w)
{
    struct xsurf *xs = w->xs;
    int32_t gx, gy, gw, gh;
    geometry(xs, &gx, &gy, &gw, &gh);
    if (gw <= 0 || gh <= 0) return;
    uint32_t pw = (uint32_t)gw * S, ph = (uint32_t)gh * S;
    if (pw > 16384) pw = 16384;
    if (ph > 16384) ph = 16384;
    if (!w->created) {
        struct wsd_window_create c = { w->id, pw, ph,
            w->popup ? (WSD_STYLE_BORDERLESS | WSD_STYLE_NOACTIVATE | WSD_STYLE_TOPMOST) : WSD_STYLE_BORDERLESS };
        const char *t = xs->title;
        wsd_send(WSD_WINDOW_CREATE, &c, sizeof c, t, strlen(t), -1);
        w->created = 1;
        w->w = pw;
        w->h = ph;
        if (w->popup) win_place_popup(w);
        else {
            int32_t wx = hello.work_width ? hello.work_x : 0, wy = hello.work_width ? hello.work_y : 0;
            int32_t ww = hello.work_width ? (int32_t)hello.work_width : (int32_t)hello.display_width_px;
            int32_t wh = hello.work_width ? (int32_t)hello.work_height : (int32_t)hello.display_height_px;
            w->x = wx + (ww - (int32_t)pw) / 2;
            w->y = wy + (wh - (int32_t)ph) / 2;
            if (w->y < wy) w->y = wy;
            struct wsd_window_frame f = { w->id, WSD_FRAME_MOVE, w->x, w->y, 0, 0 };
            WSD(WSD_WINDOW_SET_FRAME, f);
        }
    } else if (pw != w->w || ph != w->h) {
        struct wsd_window_frame f = { w->id, WSD_FRAME_SIZE, 0, 0, pw, ph };
        if (w->popup) { f.flags |= WSD_FRAME_MOVE; }
        w->w = pw;
        w->h = ph;
        if (w->popup) { win_place_popup(w); f.x = w->x; f.y = w->y; }
        WSD(WSD_WINDOW_SET_FRAME, f);
    }
    struct buf *b = NULL;
    for (int i = 0; i < NBUF; i++) if (!w->b[i].busy) { b = &w->b[i]; break; }
    if (!b) { w->dirty = 1; return; }
    if (b->w != pw || b->h != ph || !b->id) {
        if (buf_make(b, pw, ph) < 0) return;
    }
    memset(b->map, 0, (size_t)b->stride * b->h);
    blit_surface(b, xs->s, -gx, -gy, 0);
    static uint64_t serial;
    struct wsd_present p = { w->id, b->id, ++serial, 0 };
    b->busy = 1;
    w->dirty = 0;
    WSD(WSD_PRESENT, p);
    if (!w->shown) {
        struct wsd_window_flag f = { w->id, w->popup ? 2u : 1u };
        WSD(WSD_WINDOW_SHOW, f);
        w->shown = 1;
    }
}

static struct win *win_new(struct xsurf *xs)
{
    uint32_t id = alloc_id(&win_ids_used, WSD_MAX_WINDOWS);
    if (!id) { LOG("out of wsd windows"); return NULL; }
    struct win *w = calloc(1, sizeof *w);
    w->id = id;
    w->xs = xs;
    w->popup = xs->is_popup;
    for (int i = 0; i < NBUF; i++) w->b[i].fd = -1;
    wl_list_init(&w->frames);
    wl_list_insert(&windows, &w->link);
    xs->win = w;
    return w;
}

static void win_destroy(struct win *w)
{
    if (!w) return;
    if (drag_win == w) drag_win = NULL;
    if (ptr_win == w) { ptr_win = NULL; }
    for (int i = 0; i < NBUF; i++) buf_free(&w->b[i]);
    if (w->created) {
        struct wsd_window m = { w->id };
        WSD(WSD_WINDOW_DESTROY, m);
    }
    fire_frames(&w->frames);
    free_id(&win_ids_used, w->id);
    if (w->xs) w->xs->win = NULL;
    wl_list_remove(&w->link);
    free(w);
}

static struct win *win_by_id(uint32_t id)
{
    struct win *w;
    wl_list_for_each(w, &windows, link) if (w->id == id) return w;
    return NULL;
}

/* ---- popups ------------------------------------------------------------------------------------- */

static void win_place_popup(struct win *w)
{
    struct xsurf *xs = w->xs, *ps = xs->parent;
    if (!ps || !ps->win) return;
    int32_t pgx, pgy, pgw, pgh;
    geometry(ps, &pgx, &pgy, &pgw, &pgh);
    /* the popup's position is relative to the parent's window geometry */
    w->x = ps->win->x + xs->pop_x * S;
    w->y = ps->win->y + xs->pop_y * S;
    int32_t sw = (int32_t)hello.display_width_px, sh = (int32_t)hello.display_height_px;
    if (w->x + (int32_t)w->w > sw) w->x = sw - (int32_t)w->w;
    if (w->y + (int32_t)w->h > sh) w->y = sh - (int32_t)w->h;
    if (w->x < 0) w->x = 0;
    if (w->y < 0) w->y = 0;
    struct wsd_window_frame f = { w->id, WSD_FRAME_MOVE, w->x, w->y, 0, 0 };
    WSD(WSD_WINDOW_SET_FRAME, f);
}

static void popup_dismiss(struct xsurf *xs)
{
    if (!xs || !xs->role_res || !xs->is_popup) return;
    xdg_popup_send_popup_done(xs->role_res);
    win_destroy(xs->win);
}

/* a press outside the grabbing popups closes them, topmost first */
static void popups_dismiss_except(struct win *keep)
{
    struct win *w, *t;
    wl_list_for_each_safe(w, t, &windows, link) {
        if (!w->popup || w == keep || !w->xs || !w->xs->grab) continue;
        /* keep the ancestors of the window pressed */
        int ancestor = 0;
        for (struct xsurf *p = keep ? keep->xs : NULL; p; p = p->parent) if (p == w->xs) ancestor = 1;
        if (!ancestor) popup_dismiss(w->xs);
    }
}

/* ---- wl_surface ---------------------------------------------------------------------------------- */

static struct surf *surf_from(struct wl_resource *r) { return wl_resource_get_user_data(r); }

static void buffer_destroyed(struct wl_listener *l, void *data)
{
    (void)data;
    struct surf *s = wl_container_of(l, s, buffer_destroy);
    s->buffer = NULL;
    wl_list_remove(&l->link);
    wl_list_init(&l->link);
}
static void p_buffer_destroyed(struct wl_listener *l, void *data)
{
    (void)data;
    struct surf *s = wl_container_of(l, s, p_buffer_destroy);
    s->p_buffer = NULL;
    wl_list_remove(&l->link);
    wl_list_init(&l->link);
}

static void res_destroy(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }

static void surf_attach(struct wl_client *c, struct wl_resource *r, struct wl_resource *buffer, int32_t x, int32_t y)
{
    (void)c; (void)x; (void)y;
    struct surf *s = surf_from(r);
    wl_list_remove(&s->p_buffer_destroy.link);
    wl_list_init(&s->p_buffer_destroy.link);
    s->p_buffer = buffer;
    s->p_attached = 1;
    if (buffer) wl_resource_add_destroy_listener(buffer, &s->p_buffer_destroy);
}
static void surf_damage(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{ (void)c; (void)r; (void)x; (void)y; (void)w; (void)h; }
static void frame_cb_destroy(struct wl_resource *r) { wl_list_remove(wl_resource_get_link(r)); }
static void surf_frame(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct surf *s = surf_from(r);
    struct wl_resource *cb = wl_resource_create(c, &wl_callback_interface, 1, id);
    if (!cb) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(cb, NULL, NULL, frame_cb_destroy);
    wl_list_insert(s->p_frames.prev, wl_resource_get_link(cb));
}
static void surf_region(struct wl_client *c, struct wl_resource *r, struct wl_resource *g) { (void)c; (void)r; (void)g; }
static void surf_transform(struct wl_client *c, struct wl_resource *r, int32_t t) { (void)c; (void)r; (void)t; }
static void surf_scale(struct wl_client *c, struct wl_resource *r, int32_t sc) { (void)c; surf_from(r)->p_scale = sc; }
static void surf_offset(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y) { (void)c; (void)r; (void)x; (void)y; }

static struct surf *root_of(struct surf *s)
{
    while (s && s->role == ROLE_SUB && s->sub && s->sub->parent) s = s->sub->parent;
    return s;
}

static void cursor_update(void);

static void xdg_commit(struct xsurf *xs);

static void surf_commit(struct wl_client *c, struct wl_resource *r)
{
    (void)c;
    struct surf *s = surf_from(r);
    if (s->p_attached) {
        if (s->buffer && s->buffer != s->p_buffer) wl_buffer_send_release(s->buffer);
        wl_list_remove(&s->buffer_destroy.link);
        wl_list_init(&s->buffer_destroy.link);
        s->buffer = s->p_buffer;
        if (s->buffer) {
            wl_resource_add_destroy_listener(s->buffer, &s->buffer_destroy);
            struct wl_shm_buffer *sb = wl_shm_buffer_get(s->buffer);
            s->bw = sb ? wl_shm_buffer_get_width(sb) : 0;
            s->bh = sb ? wl_shm_buffer_get_height(sb) : 0;
        } else s->bw = s->bh = 0;
        s->p_attached = 0;
        wl_list_remove(&s->p_buffer_destroy.link);
        wl_list_init(&s->p_buffer_destroy.link);
        s->p_buffer = NULL;
    }
    s->scale = s->p_scale;
    struct sub *sb;
    wl_list_for_each(sb, &s->subs, link) if (sb->pos_pending) { sb->x = sb->px; sb->y = sb->py; sb->pos_pending = 0; }
    struct surf *root = root_of(s);
    struct win *w = root && root->role == ROLE_XDG && root->xs ? root->xs->win : NULL;
    if (s->role == ROLE_XDG && s->xs) xdg_commit(s->xs);
    w = root && root->role == ROLE_XDG && root->xs ? root->xs->win : NULL;
    if (w) wl_list_insert_list(w->frames.prev, &s->p_frames);
    else fire_frames(&s->p_frames);
    wl_list_init(&s->p_frames);
    if (s->role == ROLE_SUB && w) win_present(w);
    if (s->role == ROLE_CURSOR && s == cursor_surf) cursor_update();
}

static const struct wl_surface_interface surf_impl = {
    res_destroy, surf_attach, surf_damage, surf_frame, surf_region, surf_region, surf_commit, surf_transform,
    surf_scale, surf_damage, surf_offset,
};

static void surf_destroy(struct wl_resource *r)
{
    struct surf *s = surf_from(r);
    if (ptr_focus == s) ptr_focus = NULL;
    if (kbd_focus == s) kbd_focus = NULL;
    if (cursor_surf == s) cursor_surf = NULL;
    fire_frames(&s->p_frames);
    wl_list_remove(&s->buffer_destroy.link);
    wl_list_remove(&s->p_buffer_destroy.link);
    struct sub *sb, *t;
    wl_list_for_each_safe(sb, t, &s->subs, link) { wl_list_remove(&sb->link); wl_list_init(&sb->link); sb->parent = NULL; }
    if (s->sub) { s->sub->s = NULL; }
    if (s->xs) s->xs->s = NULL;
    wl_list_remove(&s->link);
    free(s);
}

/* ---- wl_compositor, wl_region -------------------------------------------------------------------- */

static void region_noop(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{ (void)c; (void)r; (void)x; (void)y; (void)w; (void)h; }
static const struct wl_region_interface region_impl = { res_destroy, region_noop, region_noop };

static void comp_create_surface(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct surf *s = calloc(1, sizeof *s);
    s->res = wl_resource_create(c, &wl_surface_interface, wl_resource_get_version(r), id);
    if (!s->res) { free(s); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(s->res, &surf_impl, s, surf_destroy);
    s->scale = s->p_scale = 1;
    wl_list_init(&s->p_frames);
    wl_list_init(&s->subs);
    s->buffer_destroy.notify = buffer_destroyed;
    s->p_buffer_destroy.notify = p_buffer_destroyed;
    wl_list_init(&s->buffer_destroy.link);
    wl_list_init(&s->p_buffer_destroy.link);
    wl_list_insert(&surfaces, &s->link);
}
static void comp_create_region(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *g = wl_resource_create(c, &wl_region_interface, wl_resource_get_version(r), id);
    if (g) wl_resource_set_implementation(g, &region_impl, NULL, NULL);
}
static const struct wl_compositor_interface comp_impl = { comp_create_surface, comp_create_region };
static void bind_comp(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_compositor_interface, (int)v, id);
    if (r) wl_resource_set_implementation(r, &comp_impl, NULL, NULL);
}

/* ---- wl_subcompositor ---------------------------------------------------------------------------- */

static void sub_set_position(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y)
{
    (void)c;
    struct sub *sb = wl_resource_get_user_data(r);
    sb->px = x;
    sb->py = y;
    sb->pos_pending = 1;
}
static void sub_restack(struct wl_client *c, struct wl_resource *r, struct wl_resource *sib, int above)
{
    (void)c;
    struct sub *sb = wl_resource_get_user_data(r);
    struct surf *other = surf_from(sib);
    if (!sb->parent) return;
    wl_list_remove(&sb->link);
    if (other == sb->parent) {
        if (above) wl_list_insert(&sb->parent->subs, &sb->link);
        else wl_list_insert(&sb->parent->subs, &sb->link);
        return;
    }
    if (other->sub && other->sub->parent == sb->parent) {
        if (above) wl_list_insert(&other->sub->link, &sb->link);
        else wl_list_insert(other->sub->link.prev, &sb->link);
    } else wl_list_insert(sb->parent->subs.prev, &sb->link);
}
static void sub_place_above(struct wl_client *c, struct wl_resource *r, struct wl_resource *s) { sub_restack(c, r, s, 1); }
static void sub_place_below(struct wl_client *c, struct wl_resource *r, struct wl_resource *s) { sub_restack(c, r, s, 0); }
static void sub_noop(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static const struct wl_subsurface_interface sub_impl = { res_destroy, sub_set_position, sub_place_above,
                                                         sub_place_below, sub_noop, sub_noop };
static void sub_destroy(struct wl_resource *r)
{
    struct sub *sb = wl_resource_get_user_data(r);
    struct surf *parent = sb->parent;
    wl_list_remove(&sb->link);
    if (sb->s) { sb->s->sub = NULL; sb->s->role = ROLE_NONE; }
    free(sb);
    struct surf *root = root_of(parent);
    if (root && root->role == ROLE_XDG && root->xs && root->xs->win) win_present(root->xs->win);
}
static void subc_get(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surface,
                     struct wl_resource *parent)
{
    struct surf *s = surf_from(surface), *p = surf_from(parent);
    if (s->role != ROLE_NONE && s->role != ROLE_SUB) {
        wl_resource_post_error(r, WL_SUBCOMPOSITOR_ERROR_BAD_SURFACE, "surface has another role");
        return;
    }
    struct sub *sb = calloc(1, sizeof *sb);
    sb->res = wl_resource_create(c, &wl_subsurface_interface, 1, id);
    if (!sb->res) { free(sb); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(sb->res, &sub_impl, sb, sub_destroy);
    sb->s = s;
    sb->parent = p;
    s->role = ROLE_SUB;
    s->sub = sb;
    wl_list_insert(p->subs.prev, &sb->link);
}
static const struct wl_subcompositor_interface subc_impl = { res_destroy, subc_get };
static void bind_subc(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_subcompositor_interface, (int)v, id);
    if (r) wl_resource_set_implementation(r, &subc_impl, NULL, NULL);
}

/* ---- wl_output ----------------------------------------------------------------------------------- */

static struct wl_list outputs;
static void output_send(struct wl_resource *r)
{
    int32_t mmw = (int32_t)(hello.display_width_px * 254 / (S * 110 * 10)), mmh = (int32_t)(hello.display_height_px * 254 / (S * 110 * 10));
    wl_output_send_geometry(r, 0, 0, mmw, mmh, WL_OUTPUT_SUBPIXEL_UNKNOWN, "Apple", "Mac display", WL_OUTPUT_TRANSFORM_NORMAL);
    wl_output_send_mode(r, WL_OUTPUT_MODE_CURRENT | WL_OUTPUT_MODE_PREFERRED, (int32_t)hello.display_width_px,
                        (int32_t)hello.display_height_px, (int32_t)(hello.max_refresh_hz ? hello.max_refresh_hz : 60) * 1000);
    if (wl_resource_get_version(r) >= 2) wl_output_send_scale(r, S);
    if (wl_resource_get_version(r) >= 2) wl_output_send_done(r);
}
static void output_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct wl_output_interface output_impl = { output_release };
static void unlink_resource(struct wl_resource *r) { wl_list_remove(wl_resource_get_link(r)); }
static void bind_output(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_output_interface, (int)v, id);
    if (!r) return;
    wl_resource_set_implementation(r, &output_impl, NULL, unlink_resource);
    wl_list_insert(&outputs, wl_resource_get_link(r));
    output_send(r);
}

/* ---- wl_seat ------------------------------------------------------------------------------------- */

static void cursor_set_wsd(uint32_t id)
{
    struct wsd_cursor_set m = { id, 0 };
    WSD(WSD_CURSOR_SET, m);
}
static void cursor_visible(int v)
{
    if (v == !cursor_hidden) return;
    cursor_hidden = !v;
    struct wsd_window_flag f = { 0, (uint32_t)v };
    WSD(WSD_CURSOR_VISIBLE, f);
}

/* The cursor surface's picture becomes a wsd cursor (straight alpha, as wsd wants). */
static void cursor_update(void)
{
    struct surf *s = cursor_surf;
    struct wl_shm_buffer *sb = s && s->buffer ? wl_shm_buffer_get(s->buffer) : NULL;
    if (!sb) { cursor_visible(0); return; }
    int w = wl_shm_buffer_get_width(sb), h = wl_shm_buffer_get_height(sb), st = wl_shm_buffer_get_stride(sb);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) return;
    int bs = s->scale > 0 ? s->scale : 1;
    uint32_t stride = (uint32_t)w * 4;
    size_t size = ((size_t)stride * (size_t)h + 4095) & ~(size_t)4095;
    int fd = memfd_create("wlwsd-cursor", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) { if (fd >= 0) close(fd); return; }
    uint8_t *m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) { close(fd); return; }
    wl_shm_buffer_begin_access(sb);
    const uint8_t *src = wl_shm_buffer_get_data(sb);
    for (int y = 0; y < h; y++) {
        const uint32_t *sr = (const uint32_t *)(src + (size_t)y * st);
        uint32_t *dr = (uint32_t *)(m + (size_t)y * stride);
        for (int x = 0; x < w; x++) {
            uint32_t p = sr[x], a = p >> 24;
            if (a == 0 || a == 255) { dr[x] = p; continue; }
            uint32_t r = 0;
            for (int k = 0; k < 24; k += 8) { uint32_t c = ((p >> k) & 255) * 255 / a; r |= (c > 255 ? 255 : c) << k; }
            dr[x] = r | (a << 24);
        }
    }
    wl_shm_buffer_end_access(sb);
    munmap(m, size);
    /* the image is at the buffer's scale; wsd shows it at its own, so the hot spot is in image pixels */
    (void)bs;
    uint32_t id = cursor_next++;
    if (cursor_next >= WSD_CURSOR_FIRST_DEFINED + 64) cursor_next = WSD_CURSOR_FIRST_DEFINED;
    int32_t hx = cursor_hx * bs, hy = cursor_hy * bs;   /* wsd wants the hot spot inside the image */
    if (hx < 0) hx = 0;
    if (hy < 0) hy = 0;
    if (hx >= w) hx = w - 1;
    if (hy >= h) hy = h - 1;
    struct wsd_cursor_define d = { id, (uint32_t)w, (uint32_t)h, stride, hx, hy, 0, (uint64_t)stride * (uint64_t)h };
    if (getenv("WLWSD_DUMP")) LOG("cursor %u: %dx%d scale %d hot %d,%d", id, w, h, bs, d.hot_x, d.hot_y);
    wsd_send(WSD_CURSOR_DEFINE, &d, sizeof d, NULL, 0, fd);
    close(fd);
    cursor_set_wsd(id);
    cursor_visible(1);
}

static void ptr_set_cursor(struct wl_client *c, struct wl_resource *r, uint32_t serial, struct wl_resource *surface,
                           int32_t hx, int32_t hy)
{
    (void)c; (void)r; (void)serial;
    if (!ptr_focus || wl_resource_get_client(ptr_focus->res) != c) return;
    if (!surface) { cursor_surf = NULL; cursor_visible(0); return; }
    struct surf *s = surf_from(surface);
    s->role = ROLE_CURSOR;
    cursor_surf = s;
    cursor_hx = hx;
    cursor_hy = hy;
    /* GTK sets the hot spot of its next image before it commits that image: wait for the commit then */
    if (s->buffer && !s->p_attached) cursor_update();
}
static void ptr_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct wl_pointer_interface ptr_impl = { ptr_set_cursor, ptr_release };

static void kbd_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct wl_keyboard_interface kbd_impl = { kbd_release };

static void kbd_send_enter(struct wl_resource *k, struct surf *s)
{
    struct wl_array keys;
    wl_array_init(&keys);
    wl_keyboard_send_enter(k, wl_display_next_serial(dpy), s->res, &keys);
    wl_array_release(&keys);
    wl_keyboard_send_modifiers(k, wl_display_next_serial(dpy), mods_depressed, 0, mods_locked, 0);
}

static void seat_get_pointer(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *p = wl_resource_create(c, &wl_pointer_interface, wl_resource_get_version(r), id);
    if (!p) return;
    wl_resource_set_implementation(p, &ptr_impl, NULL, unlink_resource);
    wl_list_insert(&pointers, wl_resource_get_link(p));
}
static void seat_get_keyboard(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *k = wl_resource_create(c, &wl_keyboard_interface, wl_resource_get_version(r), id);
    if (!k) return;
    wl_resource_set_implementation(k, &kbd_impl, NULL, unlink_resource);
    wl_list_insert(&keyboards, wl_resource_get_link(k));
    if (keymap_fd >= 0) wl_keyboard_send_keymap(k, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, keymap_fd, keymap_size);
    if (wl_resource_get_version(k) >= 4) wl_keyboard_send_repeat_info(k, 30, 500);
    if (kbd_focus && wl_resource_get_client(kbd_focus->res) == c) kbd_send_enter(k, kbd_focus);
}
static void seat_get_touch(struct wl_client *c, struct wl_resource *r, uint32_t id) { (void)c; (void)r; (void)id; }
static void seat_release(struct wl_client *c, struct wl_resource *r) { (void)c; wl_resource_destroy(r); }
static const struct wl_seat_interface seat_impl = { seat_get_pointer, seat_get_keyboard, seat_get_touch, seat_release };
static void bind_seat(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_seat_interface, (int)v, id);
    if (!r) return;
    wl_resource_set_implementation(r, &seat_impl, NULL, unlink_resource);
    wl_list_insert(&seats, wl_resource_get_link(r));
    wl_seat_send_capabilities(r, WL_SEAT_CAPABILITY_POINTER | WL_SEAT_CAPABILITY_KEYBOARD);
    if (v >= 2) wl_seat_send_name(r, "seat0");
}

/* ---- xdg_shell ----------------------------------------------------------------------------------- */

static void send_configure(struct xsurf *xs)
{
    if (!xs->role_res) return;
    if (xs->is_popup) {
        xdg_popup_send_configure(xs->role_res, xs->pop_x, xs->pop_y, xs->pop_w, xs->pop_h);
    } else {
        struct wl_array states;
        wl_array_init(&states);
        uint32_t *st;
        if (xs->maximized) { st = wl_array_add(&states, sizeof *st); *st = XDG_TOPLEVEL_STATE_MAXIMIZED; }
        if (xs->fullscreen) { st = wl_array_add(&states, sizeof *st); *st = XDG_TOPLEVEL_STATE_FULLSCREEN; }
        if (xs->win && kbd_focus == xs->s) { st = wl_array_add(&states, sizeof *st); *st = XDG_TOPLEVEL_STATE_ACTIVATED; }
        xdg_toplevel_send_configure(xs->role_res, xs->cfg_w, xs->cfg_h, &states);
        wl_array_release(&states);
    }
    xs->last_serial = wl_display_next_serial(dpy);
    xdg_surface_send_configure(xs->res, xs->last_serial);
}

static void xdg_commit(struct xsurf *xs)
{
    if (xs->p_has_geom) {
        xs->gx = xs->pgx; xs->gy = xs->pgy; xs->gw = xs->pgw; xs->gh = xs->pgh;
        xs->has_geom = 1;
        xs->p_has_geom = 0;
    }
    if (!xs->role_res) return;
    if (!xs->configured) {           /* the initial commit: answer with the first configure */
        xs->configured = 1;
        send_configure(xs);
        return;
    }
    struct surf *s = xs->s;
    if (!s->buffer) {                 /* unmapped */
        if (xs->win) win_destroy(xs->win);
        return;
    }
    if (!xs->win && !win_new(xs)) return;
    win_present(xs->win);
    if (!xs->is_popup && xs->win && (xs->maximized || xs->fullscreen)) {
        int32_t x = xs->fullscreen ? 0 : hello.work_x, y = xs->fullscreen ? 0 : hello.work_y;
        if (xs->win->x != x || xs->win->y != y) {
            xs->win->x = x;
            xs->win->y = y;
            struct wsd_window_frame f = { xs->win->id, WSD_FRAME_MOVE, x, y, 0, 0 };
            WSD(WSD_WINDOW_SET_FRAME, f);
        }
    }
}

static void xsurf_destroy_res(struct wl_resource *r)
{
    struct xsurf *xs = wl_resource_get_user_data(r);
    if (xs->win) win_destroy(xs->win);
    if (xs->s) { xs->s->xs = NULL; xs->s->role = ROLE_NONE; }
    struct win *w;
    wl_list_for_each(w, &windows, link) if (w->xs && w->xs->parent == xs) w->xs->parent = NULL;
    free(xs);
}

static void role_destroy(struct wl_resource *r)
{
    struct xsurf *xs = wl_resource_get_user_data(r);
    if (!xs) return;
    if (xs->win) win_destroy(xs->win);
    xs->role_res = NULL;
    xs->configured = 0;
}

/* xdg_toplevel */
static struct xsurf *xs_of(struct wl_resource *r) { return wl_resource_get_user_data(r); }
static void tl_set_parent(struct wl_client *c, struct wl_resource *r, struct wl_resource *p) { (void)c; (void)r; (void)p; }
static void tl_set_title(struct wl_client *c, struct wl_resource *r, const char *t)
{
    (void)c;
    struct xsurf *xs = xs_of(r);
    snprintf(xs->title, sizeof xs->title, "%s", t);
    if (xs->win && xs->win->created) {
        struct wsd_window m = { xs->win->id };
        wsd_send(WSD_SET_TITLE, &m, sizeof m, xs->title, strlen(xs->title), -1);
    }
}
static void tl_set_app_id(struct wl_client *c, struct wl_resource *r, const char *t) { (void)c; (void)r; (void)t; }
static void tl_show_menu(struct wl_client *c, struct wl_resource *r, struct wl_resource *s, uint32_t serial, int32_t x, int32_t y)
{ (void)c; (void)r; (void)s; (void)serial; (void)x; (void)y; }

static void drag_begin(struct xsurf *xs, int kind, uint32_t edges)
{
    if (!xs->win || !buttons_down || ptr_win != xs->win) return;
    drag_win = xs->win;
    drag_kind = kind;
    drag_edges = edges;
    drag_x0 = xs->win->x;
    drag_y0 = xs->win->y;
    drag_w0 = (int32_t)xs->win->w;
    drag_h0 = (int32_t)xs->win->h;
}
static void tl_move(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial)
{ (void)c; (void)seat; (void)serial; drag_begin(xs_of(r), 1, 0); }
static void tl_resize(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial, uint32_t edges)
{ (void)c; (void)seat; (void)serial; drag_begin(xs_of(r), 2, edges); }
static void tl_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; (void)r; (void)w; (void)h; }

static void tl_maximize(struct xsurf *xs, int on)
{
    if (on == xs->maximized) return;
    xs->maximized = on;
    if (on) {
        int32_t gx, gy, gw, gh;
        geometry(xs, &gx, &gy, &gw, &gh);
        xs->saved_w = gw;
        xs->saved_h = gh;
        if (xs->win) { xs->saved_x = xs->win->x; xs->saved_y = xs->win->y; }
        uint32_t ww = hello.work_width ? hello.work_width : hello.display_width_px;
        uint32_t wh = hello.work_width ? hello.work_height : hello.display_height_px;
        xs->cfg_w = (int32_t)ww / S;
        xs->cfg_h = (int32_t)wh / S;
    } else {
        xs->cfg_w = xs->saved_w;
        xs->cfg_h = xs->saved_h;
        if (xs->win) {
            xs->win->x = xs->saved_x;
            xs->win->y = xs->saved_y;
            struct wsd_window_frame f = { xs->win->id, WSD_FRAME_MOVE, xs->saved_x, xs->saved_y, 0, 0 };
            WSD(WSD_WINDOW_SET_FRAME, f);
        }
    }
    send_configure(xs);
}
static void tl_set_max(struct wl_client *c, struct wl_resource *r) { (void)c; tl_maximize(xs_of(r), 1); }
static void tl_unset_max(struct wl_client *c, struct wl_resource *r) { (void)c; tl_maximize(xs_of(r), 0); }
static void tl_set_full(struct wl_client *c, struct wl_resource *r, struct wl_resource *o)
{
    (void)c; (void)o;
    struct xsurf *xs = xs_of(r);
    if (xs->fullscreen) return;
    xs->fullscreen = 1;
    int32_t gx, gy, gw, gh;
    geometry(xs, &gx, &gy, &gw, &gh);
    if (!xs->maximized) { xs->saved_w = gw; xs->saved_h = gh; }
    xs->cfg_w = (int32_t)hello.display_width_px / S;
    xs->cfg_h = (int32_t)hello.display_height_px / S;
    if (xs->win) { struct wsd_window_flag f = { xs->win->id, 1 }; WSD(WSD_WINDOW_FULLSCREEN, f); }
    send_configure(xs);
}
static void tl_unset_full(struct wl_client *c, struct wl_resource *r)
{
    (void)c;
    struct xsurf *xs = xs_of(r);
    if (!xs->fullscreen) return;
    xs->fullscreen = 0;
    if (xs->win) { struct wsd_window_flag f = { xs->win->id, 0 }; WSD(WSD_WINDOW_FULLSCREEN, f); }
    xs->cfg_w = xs->saved_w;
    xs->cfg_h = xs->saved_h;
    send_configure(xs);
}
static void tl_minimize(struct wl_client *c, struct wl_resource *r)
{
    (void)c;
    struct xsurf *xs = xs_of(r);
    if (xs->win && xs->win->created) { struct wsd_window_flag f = { xs->win->id, 1 }; WSD(WSD_WINDOW_MINIMIZE, f); }
}
static const struct xdg_toplevel_interface tl_impl = {
    res_destroy, tl_set_parent, tl_set_title, tl_set_app_id, tl_show_menu, tl_move, tl_resize, tl_size, tl_size,
    tl_set_max, tl_unset_max, tl_set_full, tl_unset_full, tl_minimize,
};

/* xdg_positioner */
static struct positioner *pos_of(struct wl_resource *r) { return wl_resource_get_user_data(r); }
static void pos_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; pos_of(r)->w = w; pos_of(r)->h = h; }
static void pos_anchor_rect(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{ (void)c; struct positioner *p = pos_of(r); p->ax = x; p->ay = y; p->aw = w; p->ah = h; }
static void pos_anchor(struct wl_client *c, struct wl_resource *r, uint32_t a) { (void)c; pos_of(r)->anchor = a; }
static void pos_gravity(struct wl_client *c, struct wl_resource *r, uint32_t g) { (void)c; pos_of(r)->gravity = g; }
static void pos_adjust(struct wl_client *c, struct wl_resource *r, uint32_t a) { (void)c; pos_of(r)->adjust = a; }
static void pos_offset(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y) { (void)c; pos_of(r)->ox = x; pos_of(r)->oy = y; }
static void pos_noop(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void pos_parent_size(struct wl_client *c, struct wl_resource *r, int32_t w, int32_t h) { (void)c; (void)r; (void)w; (void)h; }
static void pos_parent_cfg(struct wl_client *c, struct wl_resource *r, uint32_t s) { (void)c; (void)r; (void)s; }
static const struct xdg_positioner_interface pos_impl = { res_destroy, pos_size, pos_anchor_rect, pos_anchor, pos_gravity,
                                                          pos_adjust, pos_offset, pos_noop, pos_parent_size, pos_parent_cfg };
static void pos_free(struct wl_resource *r) { free(wl_resource_get_user_data(r)); }

static void positioner_place(const struct positioner *p, int32_t *x, int32_t *y)
{
    int32_t ax = p->ax, ay = p->ay;
    switch (p->anchor) {
    case XDG_POSITIONER_ANCHOR_TOP: ax += p->aw / 2; break;
    case XDG_POSITIONER_ANCHOR_BOTTOM: ax += p->aw / 2; ay += p->ah; break;
    case XDG_POSITIONER_ANCHOR_LEFT: ay += p->ah / 2; break;
    case XDG_POSITIONER_ANCHOR_RIGHT: ax += p->aw; ay += p->ah / 2; break;
    case XDG_POSITIONER_ANCHOR_TOP_LEFT: break;
    case XDG_POSITIONER_ANCHOR_BOTTOM_LEFT: ay += p->ah; break;
    case XDG_POSITIONER_ANCHOR_TOP_RIGHT: ax += p->aw; break;
    case XDG_POSITIONER_ANCHOR_BOTTOM_RIGHT: ax += p->aw; ay += p->ah; break;
    default: ax += p->aw / 2; ay += p->ah / 2; break;
    }
    int32_t px = ax, py = ay;
    switch (p->gravity) {
    case XDG_POSITIONER_GRAVITY_TOP: px -= p->w / 2; py -= p->h; break;
    case XDG_POSITIONER_GRAVITY_BOTTOM: px -= p->w / 2; break;
    case XDG_POSITIONER_GRAVITY_LEFT: px -= p->w; py -= p->h / 2; break;
    case XDG_POSITIONER_GRAVITY_RIGHT: py -= p->h / 2; break;
    case XDG_POSITIONER_GRAVITY_TOP_LEFT: px -= p->w; py -= p->h; break;
    case XDG_POSITIONER_GRAVITY_BOTTOM_LEFT: px -= p->w; break;
    case XDG_POSITIONER_GRAVITY_TOP_RIGHT: py -= p->h; break;
    case XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT: break;
    default: px -= p->w / 2; py -= p->h / 2; break;
    }
    *x = px + p->ox;
    *y = py + p->oy;
}

/* xdg_popup */
static void popup_grab(struct wl_client *c, struct wl_resource *r, struct wl_resource *seat, uint32_t serial)
{ (void)c; (void)seat; (void)serial; xs_of(r)->grab = 1; }
static void popup_reposition(struct wl_client *c, struct wl_resource *r, struct wl_resource *pos, uint32_t token)
{
    (void)c; (void)token;
    struct xsurf *xs = xs_of(r);
    struct positioner *p = pos_of(pos);
    positioner_place(p, &xs->pop_x, &xs->pop_y);
    xs->pop_w = p->w;
    xs->pop_h = p->h;
    send_configure(xs);
}
static const struct xdg_popup_interface popup_impl = { res_destroy, popup_grab, popup_reposition };

/* xdg_surface */
static void xsurf_get_toplevel(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct xsurf *xs = xs_of(r);
    xs->role_res = wl_resource_create(c, &xdg_toplevel_interface, wl_resource_get_version(r), id);
    if (!xs->role_res) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(xs->role_res, &tl_impl, xs, role_destroy);
}
static void xsurf_get_popup(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *parent,
                            struct wl_resource *pos)
{
    struct xsurf *xs = xs_of(r);
    xs->is_popup = 1;
    xs->parent = parent ? xs_of(parent) : NULL;
    struct positioner *p = pos_of(pos);
    positioner_place(p, &xs->pop_x, &xs->pop_y);
    xs->pop_w = p->w;
    xs->pop_h = p->h;
    xs->role_res = wl_resource_create(c, &xdg_popup_interface, wl_resource_get_version(r), id);
    if (!xs->role_res) { wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(xs->role_res, &popup_impl, xs, role_destroy);
}
static void xsurf_set_geom(struct wl_client *c, struct wl_resource *r, int32_t x, int32_t y, int32_t w, int32_t h)
{
    (void)c;
    struct xsurf *xs = xs_of(r);
    xs->pgx = x; xs->pgy = y; xs->pgw = w; xs->pgh = h;
    xs->p_has_geom = 1;
}
static void xsurf_ack(struct wl_client *c, struct wl_resource *r, uint32_t serial) { (void)c; (void)r; (void)serial; }
static const struct xdg_surface_interface xsurf_impl = { res_destroy, xsurf_get_toplevel, xsurf_get_popup, xsurf_set_geom, xsurf_ack };

static void wm_create_positioner(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct wl_resource *p = wl_resource_create(c, &xdg_positioner_interface, wl_resource_get_version(r), id);
    if (!p) return;
    wl_resource_set_implementation(p, &pos_impl, calloc(1, sizeof(struct positioner)), pos_free);
}
static void wm_get_xdg_surface(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *surface)
{
    struct surf *s = surf_from(surface);
    struct xsurf *xs = calloc(1, sizeof *xs);
    xs->res = wl_resource_create(c, &xdg_surface_interface, wl_resource_get_version(r), id);
    if (!xs->res) { free(xs); wl_client_post_no_memory(c); return; }
    wl_resource_set_implementation(xs->res, &xsurf_impl, xs, xsurf_destroy_res);
    xs->s = s;
    s->xs = xs;
    s->role = ROLE_XDG;
}
static void wm_pong(struct wl_client *c, struct wl_resource *r, uint32_t serial) { (void)c; (void)r; (void)serial; }
static const struct xdg_wm_base_interface wm_impl = { res_destroy, wm_create_positioner, wm_get_xdg_surface, wm_pong };
static void bind_wm(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &xdg_wm_base_interface, (int)v, id);
    if (r) wl_resource_set_implementation(r, &wm_impl, NULL, NULL);
}

/* ---- wl_data_device_manager: the selection between the guest's clients ------------------------------ */

struct dsource { struct wl_resource *res; struct wl_array mimes; };
static struct dsource *selection;
static struct wl_list data_devices;

static void ds_offer(struct wl_client *c, struct wl_resource *r, const char *mime)
{
    (void)c;
    struct dsource *s = wl_resource_get_user_data(r);
    char **p = wl_array_add(&s->mimes, sizeof *p);
    if (p) *p = strdup(mime);
}
static void ds_actions(struct wl_client *c, struct wl_resource *r, uint32_t a) { (void)c; (void)r; (void)a; }
static const struct wl_data_source_interface ds_impl = { ds_offer, res_destroy, ds_actions };
static void send_selection_to(struct wl_resource *dev);
static void ds_free(struct wl_resource *r)
{
    struct dsource *s = wl_resource_get_user_data(r);
    char **p;
    wl_array_for_each(p, &s->mimes) free(*p);
    wl_array_release(&s->mimes);
    if (selection == s) {
        selection = NULL;
        struct wl_resource *d;
        wl_resource_for_each(d, &data_devices) send_selection_to(d);
    }
    free(s);
}

static void offer_accept(struct wl_client *c, struct wl_resource *r, uint32_t serial, const char *m) { (void)c; (void)r; (void)serial; (void)m; }
static void offer_receive(struct wl_client *c, struct wl_resource *r, const char *mime, int32_t fd)
{
    (void)c; (void)r;
    if (selection) wl_data_source_send_send(selection->res, mime, fd);
    close(fd);
}
static void offer_finish(struct wl_client *c, struct wl_resource *r) { (void)c; (void)r; }
static void offer_actions(struct wl_client *c, struct wl_resource *r, uint32_t a, uint32_t p) { (void)c; (void)r; (void)a; (void)p; }
static const struct wl_data_offer_interface offer_impl = { offer_accept, offer_receive, res_destroy, offer_finish, offer_actions };

static void send_selection_to(struct wl_resource *dev)
{
    if (!selection) { wl_data_device_send_selection(dev, NULL); return; }
    struct wl_client *c = wl_resource_get_client(dev);
    struct wl_resource *o = wl_resource_create(c, &wl_data_offer_interface, wl_resource_get_version(dev), 0);
    if (!o) return;
    wl_resource_set_implementation(o, &offer_impl, NULL, NULL);
    wl_data_device_send_data_offer(dev, o);
    char **p;
    wl_array_for_each(p, &selection->mimes) wl_data_offer_send_offer(o, *p);
    wl_data_device_send_selection(dev, o);
}

static void dd_start_drag(struct wl_client *c, struct wl_resource *r, struct wl_resource *s, struct wl_resource *o,
                          struct wl_resource *i, uint32_t serial)
{ (void)c; (void)r; (void)s; (void)o; (void)i; (void)serial; }
static void dd_set_selection(struct wl_client *c, struct wl_resource *r, struct wl_resource *source, uint32_t serial)
{
    (void)c; (void)r; (void)serial;
    struct dsource *s = source ? wl_resource_get_user_data(source) : NULL;
    if (selection && selection != s) wl_data_source_send_cancelled(selection->res);
    selection = s;
    struct wl_resource *d;
    wl_resource_for_each(d, &data_devices) {
        if (kbd_focus && wl_resource_get_client(d) == wl_resource_get_client(kbd_focus->res)) send_selection_to(d);
    }
}
static const struct wl_data_device_interface dd_impl = { dd_start_drag, dd_set_selection, res_destroy };
static void ddm_create_source(struct wl_client *c, struct wl_resource *r, uint32_t id)
{
    struct dsource *s = calloc(1, sizeof *s);
    wl_array_init(&s->mimes);
    s->res = wl_resource_create(c, &wl_data_source_interface, wl_resource_get_version(r), id);
    if (!s->res) { free(s); return; }
    wl_resource_set_implementation(s->res, &ds_impl, s, ds_free);
}
static void ddm_get_device(struct wl_client *c, struct wl_resource *r, uint32_t id, struct wl_resource *seat)
{
    (void)seat;
    struct wl_resource *d = wl_resource_create(c, &wl_data_device_interface, wl_resource_get_version(r), id);
    if (!d) return;
    wl_resource_set_implementation(d, &dd_impl, NULL, unlink_resource);
    wl_list_insert(&data_devices, wl_resource_get_link(d));
}
static const struct wl_data_device_manager_interface ddm_impl = { ddm_create_source, ddm_get_device };
static void bind_ddm(struct wl_client *c, void *d, uint32_t v, uint32_t id)
{
    (void)d;
    struct wl_resource *r = wl_resource_create(c, &wl_data_device_manager_interface, (int)v, id);
    if (r) wl_resource_set_implementation(r, &ddm_impl, NULL, NULL);
}

/* ---- input from wsd ------------------------------------------------------------------------------ */

/* kVK_* to evdev KEY_*, 0 for none */
static const uint16_t mac2evdev[128] = {
    [0x00] = KEY_A, [0x01] = KEY_S, [0x02] = KEY_D, [0x03] = KEY_F, [0x04] = KEY_H, [0x05] = KEY_G, [0x06] = KEY_Z,
    [0x07] = KEY_X, [0x08] = KEY_C, [0x09] = KEY_V, [0x0A] = KEY_102ND, [0x0B] = KEY_B, [0x0C] = KEY_Q, [0x0D] = KEY_W,
    [0x0E] = KEY_E, [0x0F] = KEY_R, [0x10] = KEY_Y, [0x11] = KEY_T, [0x12] = KEY_1, [0x13] = KEY_2, [0x14] = KEY_3,
    [0x15] = KEY_4, [0x16] = KEY_6, [0x17] = KEY_5, [0x18] = KEY_EQUAL, [0x19] = KEY_9, [0x1A] = KEY_7,
    [0x1B] = KEY_MINUS, [0x1C] = KEY_8, [0x1D] = KEY_0, [0x1E] = KEY_RIGHTBRACE, [0x1F] = KEY_O, [0x20] = KEY_U,
    [0x21] = KEY_LEFTBRACE, [0x22] = KEY_I, [0x23] = KEY_P, [0x24] = KEY_ENTER, [0x25] = KEY_L, [0x26] = KEY_J,
    [0x27] = KEY_APOSTROPHE, [0x28] = KEY_K, [0x29] = KEY_SEMICOLON, [0x2A] = KEY_BACKSLASH, [0x2B] = KEY_COMMA,
    [0x2C] = KEY_SLASH, [0x2D] = KEY_N, [0x2E] = KEY_M, [0x2F] = KEY_DOT, [0x30] = KEY_TAB, [0x31] = KEY_SPACE,
    [0x32] = KEY_GRAVE, [0x33] = KEY_BACKSPACE, [0x35] = KEY_ESC, [0x36] = KEY_RIGHTCTRL, [0x37] = KEY_LEFTCTRL,
    [0x38] = KEY_LEFTSHIFT, [0x39] = KEY_CAPSLOCK, [0x3A] = KEY_LEFTALT, [0x3B] = KEY_LEFTCTRL,
    [0x3C] = KEY_RIGHTSHIFT, [0x3D] = KEY_RIGHTALT, [0x3E] = KEY_RIGHTCTRL, [0x40] = KEY_F17, [0x41] = KEY_KPDOT,
    [0x43] = KEY_KPASTERISK, [0x45] = KEY_KPPLUS, [0x47] = KEY_NUMLOCK, [0x48] = KEY_VOLUMEUP,
    [0x49] = KEY_VOLUMEDOWN, [0x4A] = KEY_MUTE, [0x4B] = KEY_KPSLASH, [0x4C] = KEY_KPENTER, [0x4E] = KEY_KPMINUS,
    [0x4F] = KEY_F18, [0x50] = KEY_F19, [0x51] = KEY_KPEQUAL, [0x52] = KEY_KP0, [0x53] = KEY_KP1, [0x54] = KEY_KP2,
    [0x55] = KEY_KP3, [0x56] = KEY_KP4, [0x57] = KEY_KP5, [0x58] = KEY_KP6, [0x59] = KEY_KP7, [0x5A] = KEY_F20,
    [0x5B] = KEY_KP8, [0x5C] = KEY_KP9, [0x5D] = KEY_YEN, [0x5E] = KEY_RO, [0x5F] = KEY_KPJPCOMMA, [0x60] = KEY_F5,
    [0x61] = KEY_F6, [0x62] = KEY_F7, [0x63] = KEY_F3, [0x64] = KEY_F8, [0x65] = KEY_F9, [0x67] = KEY_F11,
    [0x69] = KEY_F13, [0x6A] = KEY_F16, [0x6B] = KEY_F14, [0x6D] = KEY_F10, [0x6F] = KEY_F12, [0x71] = KEY_F15,
    [0x72] = KEY_INSERT, [0x73] = KEY_HOME, [0x74] = KEY_PAGEUP, [0x75] = KEY_DELETE, [0x76] = KEY_F4,
    [0x77] = KEY_END, [0x78] = KEY_F2, [0x79] = KEY_PAGEDOWN, [0x7A] = KEY_F1, [0x7B] = KEY_LEFT,
    [0x7C] = KEY_RIGHT, [0x7D] = KEY_DOWN, [0x7E] = KEY_UP,
};

/* XKB modifier masks of the evdev keymap: Shift, Lock, Control, Mod1 (Alt) */
enum { MOD_SHIFT = 1u << 0, MOD_LOCK = 1u << 1, MOD_CTRL = 1u << 2, MOD_ALT = 1u << 3 };
static int keys_down[256];

static void recompute_mods(void)
{
    uint32_t m = 0;
    if (keys_down[KEY_LEFTSHIFT] || keys_down[KEY_RIGHTSHIFT]) m |= MOD_SHIFT;
    if (keys_down[KEY_LEFTCTRL] || keys_down[KEY_RIGHTCTRL]) m |= MOD_CTRL;
    if (keys_down[KEY_LEFTALT] || keys_down[KEY_RIGHTALT]) m |= MOD_ALT;
    mods_depressed = m;
    mods_locked = caps_on ? MOD_LOCK : 0;
}

static struct surf *focus_target(struct win *w)
{
    /* the topmost grabbing popup of the client takes the keyboard */
    struct win *p;
    wl_list_for_each(p, &windows, link) if (p->popup && p->xs && p->xs->grab && p->xs->s) return p->xs->s;
    return w && w->xs ? w->xs->s : NULL;
}

static void kbd_set_focus(struct surf *s)
{
    if (s == kbd_focus) return;
    struct wl_resource *k;
    struct xsurf *old = kbd_focus ? kbd_focus->xs : NULL;
    if (kbd_focus) {
        wl_resource_for_each(k, &keyboards)
            if (wl_resource_get_client(k) == wl_resource_get_client(kbd_focus->res))
                wl_keyboard_send_leave(k, wl_display_next_serial(dpy), kbd_focus->res);
    }
    kbd_focus = s;
    if (s) {
        wl_resource_for_each(k, &keyboards)
            if (wl_resource_get_client(k) == wl_resource_get_client(s->res)) kbd_send_enter(k, s);
        struct wl_resource *d;
        wl_resource_for_each(d, &data_devices)
            if (wl_resource_get_client(d) == wl_resource_get_client(s->res)) send_selection_to(d);
    }
    if (old && !old->is_popup && old->role_res && old->configured) send_configure(old);
    if (s && s->xs && !s->xs->is_popup && s->xs->role_res && s->xs->configured) send_configure(s->xs);
}

static void send_mods(void)
{
    if (!kbd_focus) return;
    struct wl_resource *k;
    wl_resource_for_each(k, &keyboards)
        if (wl_resource_get_client(k) == wl_resource_get_client(kbd_focus->res))
            wl_keyboard_send_modifiers(k, wl_display_next_serial(dpy), mods_depressed, 0, mods_locked, 0);
}

static void on_key(const struct wsd_ev_key *e)
{
    if (e->flags & WSD_KEY_REPEAT) return;     /* the client repeats keys itself (repeat_info) */
    uint32_t mk = e->mac_keycode & 127;
    if (e->flags & WSD_KEY_ISO) {
        if (mk == 0x0A) mk = 0x32;
        else if (mk == 0x32) mk = 0x0A;
    }
    uint32_t code = mac2evdev[mk];
    if (!code) return;
    int down = (e->flags & WSD_KEY_DOWN) != 0;
    if (code == KEY_CAPSLOCK && down) caps_on = !caps_on;
    keys_down[code] = down;
    recompute_mods();
    if (!kbd_focus) {
        struct win *w = win_by_id(e->window_id);
        kbd_set_focus(focus_target(w));
    }
    if (!kbd_focus) return;
    struct wl_resource *k;
    uint32_t t = (uint32_t)(e->time_ns / 1000000ull);
    wl_resource_for_each(k, &keyboards)
        if (wl_resource_get_client(k) == wl_resource_get_client(kbd_focus->res))
            wl_keyboard_send_key(k, wl_display_next_serial(dpy), t, code,
                                 down ? WL_KEYBOARD_KEY_STATE_PRESSED : WL_KEYBOARD_KEY_STATE_RELEASED);
    send_mods();
}

/* the surface under window pixel (px, py), in surface-local logical coordinates */
static struct surf *pick(struct win *w, float px, float py, double *sx, double *sy)
{
    if (!w || !w->xs || !w->xs->s) return NULL;
    int32_t gx, gy, gw, gh;
    geometry(w->xs, &gx, &gy, &gw, &gh);
    *sx = px / S + gx;
    *sy = py / S + gy;
    return w->xs->s;
}

static void ptr_frame(struct wl_client *c)
{
    struct wl_resource *p;
    wl_resource_for_each(p, &pointers)
        if (wl_resource_get_client(p) == c && wl_resource_get_version(p) >= 5) wl_pointer_send_frame(p);
}

static void ptr_enter_motion(struct win *w, float x, float y, uint32_t t)
{
    double sx, sy;
    struct surf *s = pick(w, x, y, &sx, &sy);
    struct wl_resource *p;
    if (s != ptr_focus) {
        if (ptr_focus) {
            struct wl_client *oc = wl_resource_get_client(ptr_focus->res);
            wl_resource_for_each(p, &pointers)
                if (wl_resource_get_client(p) == oc) wl_pointer_send_leave(p, wl_display_next_serial(dpy), ptr_focus->res);
            ptr_frame(oc);
        }
        ptr_focus = s;
        ptr_win = w;
        if (s) {
            cursor_set_wsd(WSD_CURSOR_ARROW);
            cursor_visible(1);
            wl_resource_for_each(p, &pointers)
                if (wl_resource_get_client(p) == wl_resource_get_client(s->res))
                    wl_pointer_send_enter(p, wl_display_next_serial(dpy), s->res, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
        }
    }
    ptr_win = w;
    if (!s) return;
    wl_resource_for_each(p, &pointers)
        if (wl_resource_get_client(p) == wl_resource_get_client(s->res))
            wl_pointer_send_motion(p, t, wl_fixed_from_double(sx), wl_fixed_from_double(sy));
    ptr_frame(wl_resource_get_client(s->res));
}

static void drag_motion(float x, float y)
{
    struct win *w = drag_win;
    if (!w) return;
    /* the pointer in screen pixels: the window's position plus the window-relative position */
    float sx = (float)w->x + x, sy = (float)w->y + y;
    if (drag_sx == 0 && drag_sy == 0) { drag_sx = sx; drag_sy = sy; drag_gx = x; drag_gy = y; return; }
    int32_t dx = (int32_t)(sx - drag_sx), dy = (int32_t)(sy - drag_sy);
    if (drag_kind == 1) {
        w->x = drag_x0 + dx;
        w->y = drag_y0 + dy;
        if (hello.work_width && w->y < hello.work_y) w->y = hello.work_y;
        struct wsd_window_frame f = { w->id, WSD_FRAME_MOVE, w->x, w->y, 0, 0 };
        WSD(WSD_WINDOW_SET_FRAME, f);
        return;
    }
    struct xsurf *xs = w->xs;
    int32_t nw = drag_w0, nh = drag_h0;
    if (drag_edges & XDG_TOPLEVEL_RESIZE_EDGE_RIGHT) nw += dx;
    if (drag_edges & XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM) nh += dy;
    if (drag_edges & XDG_TOPLEVEL_RESIZE_EDGE_LEFT) nw -= dx;
    if (drag_edges & XDG_TOPLEVEL_RESIZE_EDGE_TOP) nh -= dy;
    if (nw < 64) nw = 64;
    if (nh < 64) nh = 64;
    int32_t nx = drag_x0, ny = drag_y0;
    if (drag_edges & XDG_TOPLEVEL_RESIZE_EDGE_LEFT) nx = drag_x0 + drag_w0 - nw;
    if (drag_edges & XDG_TOPLEVEL_RESIZE_EDGE_TOP) ny = drag_y0 + drag_h0 - nh;
    if (nx != w->x || ny != w->y) {
        w->x = nx;
        w->y = ny;
        struct wsd_window_frame f = { w->id, WSD_FRAME_MOVE, w->x, w->y, 0, 0 };
        WSD(WSD_WINDOW_SET_FRAME, f);
    }
    xs->cfg_w = nw / S;
    xs->cfg_h = nh / S;
    send_configure(xs);
}

static void on_motion(const struct wsd_ev_motion *e)
{
    struct win *w = win_by_id(e->window_id);
    if (!w) return;
    if (drag_win) {
        /* while dragging, motion is relative to the dragged window: AppKit keeps sending it there */
        if (w == drag_win) drag_motion(e->x, e->y);
        return;
    }
    ptr_enter_motion(w, e->x, e->y, (uint32_t)(e->time_ns / 1000000ull));
}

static void on_button(const struct wsd_ev_button *e)
{
    struct win *w = win_by_id(e->window_id);
    if (!w) return;
    uint32_t code = e->button == 0 ? BTN_LEFT : e->button == 1 ? BTN_RIGHT : e->button == 2 ? BTN_MIDDLE
                  : e->button == 3 ? BTN_SIDE : e->button == 4 ? BTN_EXTRA : BTN_TASK;
    if (e->down) {
        buttons_down++;
        popups_dismiss_except(w);
        if (!w->popup) kbd_set_focus(focus_target(w));
    } else if (buttons_down > 0) buttons_down--;
    if (drag_win && !e->down) {
        drag_win = NULL;
        drag_sx = drag_sy = 0;
        /* tell the client the button was released, as it would have heard */
    }
    ptr_enter_motion(w, e->x, e->y, (uint32_t)(e->time_ns / 1000000ull));
    if (!ptr_focus) return;
    uint32_t serial = wl_display_next_serial(dpy);
    if (e->down) last_button_serial = serial;
    struct wl_resource *p;
    wl_resource_for_each(p, &pointers)
        if (wl_resource_get_client(p) == wl_resource_get_client(ptr_focus->res))
            wl_pointer_send_button(p, serial, (uint32_t)(e->time_ns / 1000000ull), code,
                                   e->down ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED);
    ptr_frame(wl_resource_get_client(ptr_focus->res));
}

static void on_wheel(const struct wsd_ev_wheel *e)
{
    struct win *w = win_by_id(e->window_id);
    if (!w || !ptr_focus || ptr_win != w) return;
    uint32_t t = (uint32_t)(e->time_ns / 1000000ull);
    int precise = e->precise & WSD_WHEEL_PRECISE;
    /* AppKit: positive dy scrolls content down (the finger moves up); Wayland: positive scrolls down */
    double vy = precise ? -e->dy : -e->dy * 15.0, vx = precise ? -e->dx : -e->dx * 15.0;
    struct wl_resource *p;
    wl_resource_for_each(p, &pointers) {
        if (wl_resource_get_client(p) != wl_resource_get_client(ptr_focus->res)) continue;
        int v = wl_resource_get_version(p);
        if (v >= 5) wl_pointer_send_axis_source(p, precise ? WL_POINTER_AXIS_SOURCE_FINGER : WL_POINTER_AXIS_SOURCE_WHEEL);
        if (vy != 0) {
            if (v >= 5 && !precise) wl_pointer_send_axis_discrete(p, WL_POINTER_AXIS_VERTICAL_SCROLL, -e->dy > 0 ? 1 : -1);
            wl_pointer_send_axis(p, t, WL_POINTER_AXIS_VERTICAL_SCROLL, wl_fixed_from_double(vy));
        }
        if (vx != 0) {
            if (v >= 5 && !precise) wl_pointer_send_axis_discrete(p, WL_POINTER_AXIS_HORIZONTAL_SCROLL, -e->dx > 0 ? 1 : -1);
            wl_pointer_send_axis(p, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL, wl_fixed_from_double(vx));
        }
        if (v >= 5 && precise && (e->precise & WSD_WHEEL_END)) {
            wl_pointer_send_axis_stop(p, t, WL_POINTER_AXIS_VERTICAL_SCROLL);
            wl_pointer_send_axis_stop(p, t, WL_POINTER_AXIS_HORIZONTAL_SCROLL);
        }
    }
    ptr_frame(wl_resource_get_client(ptr_focus->res));
}

static void on_release(const struct wsd_ev_release *e)
{
    struct win *w;
    wl_list_for_each(w, &windows, link) {
        for (int i = 0; i < NBUF; i++) {
            if (w->b[i].id != e->buffer_id) continue;
            w->b[i].busy = 0;
            fire_frames(&w->frames);
            wl_list_init(&w->frames);
            if (w->dirty) win_present(w);
            return;
        }
    }
}

static void on_resize(const struct wsd_ev_resize *e)
{
    struct win *w = win_by_id(e->window_id);
    if (!w || !w->xs || w->popup) return;
    if (e->width_px == w->w && e->height_px == w->h) return;
    w->xs->cfg_w = (int32_t)e->width_px / S;
    w->xs->cfg_h = (int32_t)e->height_px / S;
    send_configure(w->xs);
}

static void on_frame(const struct wsd_window_frame *e)
{
    struct win *w = win_by_id(e->window_id);
    if (!w) return;
    if (e->flags & WSD_FRAME_MOVE) { w->x = e->x; w->y = e->y; }
    if ((e->flags & WSD_FRAME_SIZE) && w->xs && !w->popup && (e->width != w->w || e->height != w->h)) {
        w->xs->cfg_w = (int32_t)e->width / S;
        w->xs->cfg_h = (int32_t)e->height / S;
        send_configure(w->xs);
    }
}

static void on_wsd_event(uint32_t type, const void *p, uint32_t len)
{
    switch (type) {
    case WSD_EV_KEY: if (len >= sizeof(struct wsd_ev_key)) on_key(p); break;
    case WSD_EV_BUTTON: if (len >= sizeof(struct wsd_ev_button)) on_button(p); break;
    case WSD_EV_MOTION: if (len >= sizeof(struct wsd_ev_motion)) on_motion(p); break;
    case WSD_EV_WHEEL: if (len >= sizeof(struct wsd_ev_wheel)) on_wheel(p); break;
    case WSD_EV_RELEASE: if (len >= sizeof(struct wsd_ev_release)) on_release(p); break;
    case WSD_EV_RESIZE: if (len >= sizeof(struct wsd_ev_resize)) on_resize(p); break;
    case WSD_EV_FRAME: if (len >= sizeof(struct wsd_window_frame)) on_frame(p); break;
    case WSD_EV_FOCUS: {
        if (len < sizeof(struct wsd_window_flag)) break;
        const struct wsd_window_flag *f = p;
        struct win *w = win_by_id(f->window_id);
        if (f->value && w && !w->popup) kbd_set_focus(focus_target(w));
        else if (!f->value && w && kbd_focus && w->xs && kbd_focus == w->xs->s) kbd_set_focus(NULL);
        break;
    }
    case WSD_EV_CLOSE: {
        if (len < sizeof(struct wsd_window)) break;
        struct win *w = win_by_id(((const struct wsd_window *)p)->window_id);
        if (w && w->xs && w->xs->role_res && !w->popup) xdg_toplevel_send_close(w->xs->role_res);
        break;
    }
    case WSD_EV_ZOOM: {
        if (len < sizeof(struct wsd_window)) break;
        struct win *w = win_by_id(((const struct wsd_window *)p)->window_id);
        if (w && w->xs && !w->popup) tl_maximize(w->xs, !w->xs->maximized);
        break;
    }
    case WSD_EV_APP_DEACTIVATED: popups_dismiss_except(NULL); break;
    case WSD_EV_DISPLAY:
        if (len >= sizeof hello) {
            memcpy(&hello, p, sizeof hello);
            struct wl_resource *o;
            wl_resource_for_each(o, &outputs) output_send(o);
        }
        break;
    case WSD_EV_ERROR: {
        const struct wsd_ev_error *er = p;
        if (len >= sizeof *er) LOG("wsd refused request %u: %s", er->request_type, strerror(-er->code));
        break;
    }
    default: break;
    }
}

static char inbuf[1 << 16];
static size_t inlen;

static int on_wsd_readable(int fd, uint32_t mask, void *data)
{
    (void)data;
    if (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)) { LOG("wsd went away"); wl_display_terminate(dpy); return 0; }
    ssize_t r = recv(fd, inbuf + inlen, sizeof inbuf - inlen, MSG_DONTWAIT);
    if (r == 0) { LOG("wsd went away"); wl_display_terminate(dpy); return 0; }
    if (r < 0) return 0;
    inlen += (size_t)r;
    size_t off = 0;
    while (inlen - off >= sizeof(struct wsd_hdr)) {
        struct wsd_hdr h;
        memcpy(&h, inbuf + off, sizeof h);
        if (h.len > WSD_MAX_PAYLOAD) { LOG("wsd: bad message"); wl_display_terminate(dpy); return 0; }
        if (inlen - off < sizeof h + h.len) break;
        _Alignas(8) char payload[WSD_MAX_PAYLOAD];
        memcpy(payload, inbuf + off + sizeof h, h.len);
        on_wsd_event(h.type, payload, h.len);
        off += sizeof h + h.len;
    }
    memmove(inbuf, inbuf + off, inlen - off);
    inlen -= off;
    wl_display_flush_clients(dpy);
    return 0;
}

/* With WLWSD_DUMP set, creating the file $WLWSD_DUMP.req makes each window's last picture go to $WLWSD_DUMP-<id>.ppm
 * (a debugging aid; checked every second) */
static int on_dump(int sig, void *data)
{
    (void)sig; (void)data;
    const char *base = getenv("WLWSD_DUMP");
    if (!base) return 0;
    char req[512];
    snprintf(req, sizeof req, "%s.req", base);
    if (unlink(req) < 0) return 0;
    struct win *w;
    wl_list_for_each(w, &windows, link) {
        struct buf *b = NULL;
        for (int i = 0; i < NBUF; i++) if (w->b[i].map && (!b || w->b[i].busy)) b = &w->b[i];
        if (!b) continue;
        char path[512];
        snprintf(path, sizeof path, "%s-%u.ppm", base, w->id);
        FILE *f = fopen(path, "wb");
        if (!f) continue;
        fprintf(f, "P6\n%u %u\n255\n", b->w, b->h);
        for (uint32_t y = 0; y < b->h; y++) {
            const uint8_t *row = b->map + (size_t)y * b->stride;
            for (uint32_t x = 0; x < b->w; x++) { uint8_t px[3] = { row[x * 4 + 2], row[x * 4 + 1], row[x * 4] }; fwrite(px, 1, 3, f); }
        }
        fclose(f);
        LOG("dumped window %u (%ux%u%s) to %s", w->id, b->w, b->h, w->popup ? ", popup" : "", path);
    }
    return 0;
}

static struct wl_event_source *dump_timer;
static int on_dump_timer(void *data)
{
    on_dump(0, data);
    wl_event_source_timer_update(dump_timer, 1000);
    return 0;
}

/* ---- main ---------------------------------------------------------------------------------------- */

static int load_keymap(const char *path)
{
    int in = open(path, O_RDONLY | O_CLOEXEC);
    if (in < 0) { LOG("keymap %s: %s", path, strerror(errno)); return -1; }
    struct stat st;
    if (fstat(in, &st) < 0 || st.st_size <= 0 || st.st_size > (1 << 20)) { close(in); return -1; }
    keymap_size = (uint32_t)st.st_size + 1;
    keymap_fd = memfd_create("wlwsd-keymap", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    if (keymap_fd < 0 || ftruncate(keymap_fd, keymap_size) < 0) { close(in); return -1; }
    char *m = mmap(NULL, keymap_size, PROT_READ | PROT_WRITE, MAP_SHARED, keymap_fd, 0);
    if (m == MAP_FAILED) { close(in); return -1; }
    ssize_t got = 0;
    while (got < st.st_size) {
        ssize_t r = read(in, m + got, (size_t)(st.st_size - got));
        if (r <= 0) break;
        got += r;
    }
    m[keymap_size - 1] = 0;
    munmap(m, keymap_size);
    close(in);
    return got == st.st_size ? 0 : -1;
}

int main(int argc, char **argv)
{
    const char *sock = NULL;
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--socket") && i + 1 < argc) sock = argv[++i];
    signal(SIGPIPE, SIG_IGN);
    const char *wsdp = getenv("WINE_OBELISK_SOCKET");
    if (!wsdp || !*wsdp) wsdp = getenv("WSD_SOCKET");
    if (!wsdp || !*wsdp) wsdp = "/run/obelisk/wsd.sock";
    wsd_fd = wsd_connect(wsdp);
    if (wsd_fd < 0) { LOG("cannot reach wsd at %s: %s", wsdp, strerror(errno)); return 3; }
    struct wsd_hello hm = { WSD_PROTOCOL_VERSION, (uint32_t)getpid() };
    WSD(WSD_HELLO, hm);
    for (;;) {
        struct wsd_hdr h;
        if (read_exact(wsd_fd, &h, sizeof h) < 0 || h.len > WSD_MAX_PAYLOAD) { LOG("wsd: no hello"); return 3; }
        _Alignas(8) char p[WSD_MAX_PAYLOAD];
        if (read_exact(wsd_fd, p, h.len) < 0) return 3;
        if (h.type == WSD_EV_HELLO) { memcpy(&hello, p, h.len < sizeof hello ? h.len : sizeof hello); break; }
    }
    S = (int)((hello.backing_scale_x1000 + 500) / 1000);
    if (S < 1) S = 1;
    LOG("wsd screen %ux%u px, scale %d, work area %d,%d %ux%u", hello.display_width_px, hello.display_height_px, S,
        hello.work_x, hello.work_y, hello.work_width, hello.work_height);

    const char *km = getenv("WLWSD_KEYMAP");
    if (km && load_keymap(km) < 0) LOG("no keymap: the keyboard is off");

    wl_list_init(&surfaces);
    wl_list_init(&windows);
    wl_list_init(&seats);
    wl_list_init(&pointers);
    wl_list_init(&keyboards);
    wl_list_init(&outputs);
    wl_list_init(&data_devices);
    dpy = wl_display_create();
    const char *name = sock;
    if (name) { if (wl_display_add_socket(dpy, name) < 0) { LOG("cannot listen on %s", name); return 1; } }
    else if (!(name = wl_display_add_socket_auto(dpy))) { LOG("cannot listen (XDG_RUNTIME_DIR?)"); return 1; }
    wl_display_init_shm(dpy);
    wl_global_create(dpy, &wl_compositor_interface, 4, NULL, bind_comp);
    wl_global_create(dpy, &wl_subcompositor_interface, 1, NULL, bind_subc);
    wl_global_create(dpy, &wl_output_interface, 3, NULL, bind_output);
    wl_global_create(dpy, &wl_seat_interface, 5, NULL, bind_seat);
    wl_global_create(dpy, &xdg_wm_base_interface, 2, NULL, bind_wm);
    wl_global_create(dpy, &wl_data_device_manager_interface, 3, NULL, bind_ddm);
    wl_event_loop_add_fd(wl_display_get_event_loop(dpy), wsd_fd, WL_EVENT_READABLE, on_wsd_readable, NULL);
    if (getenv("WLWSD_DUMP")) {
        dump_timer = wl_event_loop_add_timer(wl_display_get_event_loop(dpy), on_dump_timer, NULL);
        wl_event_source_timer_update(dump_timer, 1000);
    }
    LOG("listening on %s", name);
    fflush(stderr);
    wl_display_run(dpy);
    wl_display_destroy_clients(dpy);
    wl_display_destroy(dpy);
    return 0;
}
