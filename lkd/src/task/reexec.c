/* reexec.c: a guest execve as a host re-execution of the runtime (docs/CONVENTIONS.md, 7. exec).
 *
 * Why: loading the new image in the same host process keeps everything of the old one at host level. A guest
 * process is then a host fork() of the engine that never exec'd, and macOS refuses some services to such a
 * process: XPC (Metal's shader compiler, MTLCompilerService) answers "No such process", and the Objective-C
 * runtime stops a fork child that initializes a class. An engine that re-executes itself at the guest's
 * execve gives every guest program a fresh host process, as Linux gives it a fresh image.
 *
 * What Linux keeps across execve and the host exec would lose travels in one handoff file, an unlinked
 * temporary file inherited by the new image and named by LKD_REEXEC_FD:
 *   - the identity: pid, tid, the old tid (PTRACE_EVENT_EXEC reports it), personality, no_new_privs; the rest
 *     (ppid, pgid, sid, credentials, rlimits, dumpable) is in the family registry, which lkd_task_create_main
 *     adopts for a pid whose record has this host pid (execve keeps it);
 *   - cwd, root and umask;
 *   - the blocked mask, ignored dispositions and pending signals (lkd_sig_exec_export);
 *   - every descriptor left after close-on-exec, carried as SCM_RIGHTS carries it to another process
 *     (net_scm_export: by its host descriptor, a host twin, or a record), the host descriptors made inheritable;
 *   - the new image: its guest path, AT_EXECFN, argv and envp.
 * The family registry, the ptrace table and the family service socket already survive through their own
 * inherited descriptors (LKD_FAMILY_FD, LKD_PTRACE_FD, LKD_FAMSVC_FD). Every other host descriptor of the old
 * image is made close-on-exec first: the host descriptor of a guest pipe end left open in the new image beside
 * its re-imported copy would keep the pipe from ever reaching end of file.
 *
 * Documented gaps (as for SCM_RIGHTS): epoll, timerfd and inotify descriptors cannot cross host processes and
 * are closed (programs open them close-on-exec); SysV shared memory and memfd seals are not carried (mm-3,
 * fs/memfd.c). */
#include <fcntl.h>
#include <libproc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <unistd.h>

#include "fd.h"
#include "ptrace.h"
#include "sig.h"
#include "task_priv.h"
#include "vfs.h"
#include "../net/net_priv.h"

#define REEXEC_MAGIC 0x4c4b5258u /* "LKRX" */
#define REEXEC_VERSION 1
#define MAX_HOST_PER_FD 8

int32_t lkd_exec_old_tid(void);
int lkd_fsctx_snapshot(lkd_task *t, char **cwd, char **root, uint32_t *umask);
int lkd_fsctx_restore(lkd_task *t, const char *cwd, const char *root, uint32_t umask);
void lkd_ptrace_reexec_adopt(lkd_task *t);

/* ---- the handoff's encoding: little-endian integers and length-prefixed strings ---------------------- */

struct wbuf { char *p; size_t n, cap; int err; };

static void w_bytes(struct wbuf *w, const void *d, size_t n)
{
    if (w->err) return;
    if (w->n + n > w->cap) {
        size_t cap = w->cap ? w->cap : 65536;
        while (cap < w->n + n) cap *= 2;
        char *p = realloc(w->p, cap);
        if (!p) { w->err = 1; return; }
        w->p = p;
        w->cap = cap;
    }
    memcpy(w->p + w->n, d, n);
    w->n += n;
}
static void w_u32(struct wbuf *w, uint32_t v) { w_bytes(w, &v, 4); }
static void w_u64(struct wbuf *w, uint64_t v) { w_bytes(w, &v, 8); }
static void w_str(struct wbuf *w, const char *s)
{
    uint32_t n = s ? (uint32_t)strlen(s) : 0xffffffffu;
    w_u32(w, n);
    if (s) w_bytes(w, s, n);
}
static void w_vec(struct wbuf *w, char *const *v)
{
    uint32_t n = 0;
    while (v && v[n]) n++;
    w_u32(w, n);
    for (uint32_t i = 0; i < n; i++) w_str(w, v[i]);
}

struct rbuf { const char *p; size_t n, at; int err; };

static void r_bytes(struct rbuf *r, void *d, size_t n)
{
    if (r->err || r->at + n > r->n) { r->err = 1; memset(d, 0, n); return; }
    memcpy(d, r->p + r->at, n);
    r->at += n;
}
static uint32_t r_u32(struct rbuf *r) { uint32_t v; r_bytes(r, &v, 4); return v; }
static uint64_t r_u64(struct rbuf *r) { uint64_t v; r_bytes(r, &v, 8); return v; }
static char *r_str(struct rbuf *r)
{
    uint32_t n = r_u32(r);
    if (r->err || n == 0xffffffffu) return NULL;
    if (r->at + n > r->n) { r->err = 1; return NULL; }
    char *s = malloc((size_t)n + 1);
    if (!s) { r->err = 1; return NULL; }
    memcpy(s, r->p + r->at, n);
    s[n] = 0;
    r->at += n;
    return s;
}
static char **r_vec(struct rbuf *r)
{
    uint32_t n = r_u32(r);
    if (r->err || n > (1u << 20)) { r->err = 1; return NULL; }
    char **v = calloc((size_t)n + 1, sizeof *v);
    if (!v) { r->err = 1; return NULL; }
    for (uint32_t i = 0; i < n && !r->err; i++) v[i] = r_str(r);
    return v;
}

static void free_vec(char **v)
{
    for (size_t i = 0; v && v[i]; i++) free(v[i]);
    free(v);
}

/* ---- export -------------------------------------------------------------------------------------- */

static int env_fd(const char *name)
{
    const char *v = getenv(name);
    return v && *v ? atoi(v) : -1; /* "<fd>" or "<fd>:<host pid>" */
}

static int in_list(const int *list, int n, int fd)
{
    for (int i = 0; i < n; i++)
        if (list[i] == fd) return 1;
    return 0;
}

/* Every host descriptor but stdio and those in keep[] becomes close-on-exec. */
static void close_others_on_exec(const int *keep, int nkeep)
{
    int size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, NULL, 0);
    if (size <= 0) return;
    struct proc_fdinfo *fds = malloc((size_t)size + 64 * sizeof *fds);
    if (!fds) return;
    size = proc_pidinfo(getpid(), PROC_PIDLISTFDS, 0, fds, size + 64 * (int)sizeof *fds);
    for (int i = 0; size > 0 && i < size / (int)sizeof *fds; i++) {
        int fd = fds[i].proc_fd;
        if (fd > 2 && !in_list(keep, nkeep, fd)) fcntl(fd, F_SETFD, FD_CLOEXEC);
    }
    free(fds);
}

int lkd_reexec_export(lkd_task *t, const lkd_exec_image *img)
{
    struct lkd_proc *p = t->proc;
    struct wbuf w = {0};
    int *keep = NULL, nkeep = 0, cap_keep = 0;
    char *cwd = NULL, *root = NULL;
    uint32_t umask = 022;

    w_u32(&w, REEXEC_MAGIC);
    w_u32(&w, REEXEC_VERSION);
    w_u32(&w, (uint32_t)p->pid);
    w_u32(&w, (uint32_t)t->tid);
    w_u32(&w, (uint32_t)lkd_exec_old_tid());
    pthread_mutex_lock(&p->lock);
    w_u32(&w, p->personality);
    w_u32(&w, p->no_new_privs);
    pthread_mutex_unlock(&p->lock);
    lkd_fsctx_snapshot(t, &cwd, &root, &umask);
    w_str(&w, cwd);
    w_str(&w, root);
    w_u32(&w, umask);
    free(cwd);
    free(root);
    w_str(&w, img->guest_path);
    w_str(&w, img->original_path);
    w_vec(&w, img->argv);
    w_vec(&w, img->envp);

    size_t sl = lkd_sig_exec_export(t, NULL, 0);
    void *sb = malloc(sl);
    if (sb) sl = lkd_sig_exec_export(t, sb, sl);
    w_u64(&w, sb ? sl : 0);
    if (sb) w_bytes(&w, sb, sl);
    free(sb);

    int fds[4096];
    int nfd = lkd_fd_list(t, fds, 4096), carried = 0;
    struct wbuf list = {0};
    for (int i = 0; i < nfd; i++) {
        int cloexec = 0, h[MAX_HOST_PER_FD];
        lkd_fdobj *o = lkd_fd_get(t, fds[i], &cloexec);
        if (!o) continue;
        int k = cloexec ? 0 : net_scm_export(o, h, MAX_HOST_PER_FD, 1);
        lkd_fdobj_put(o);
        if (k <= 0) {
            if (!cloexec) lkd_log("reexec: fd %d of pid %d cannot cross the host exec (%d): closed", fds[i], p->pid, k);
            continue;
        }
        w_u32(&list, (uint32_t)fds[i]);
        w_u32(&list, (uint32_t)k);
        for (int j = 0; j < k; j++) {
            fcntl(h[j], F_SETFD, 0); /* inherited by the new image */
            w_u32(&list, (uint32_t)h[j]);
            if (nkeep == cap_keep) {
                cap_keep = cap_keep ? cap_keep * 2 : 256;
                int *nk = realloc(keep, (size_t)cap_keep * sizeof *keep);
                if (!nk) { w.err = 1; break; }
                keep = nk;
            }
            keep[nkeep++] = h[j];
        }
        carried++;
    }
    w_u32(&w, (uint32_t)carried);
    if (list.n) w_bytes(&w, list.p, list.n);
    w.err |= list.err;
    free(list.p);
    if (w.err) { free(w.p); free(keep); return -LX_ENOMEM; }

    const char *tmp = getenv("TMPDIR");
    char path[1024];
    snprintf(path, sizeof path, "%s/lkdrx.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    int fd = mkstemp(path);
    if (fd < 0) { free(w.p); free(keep); return (int)LKD_HOST_ERR(); }
    unlink(path);
    size_t off = 0;
    while (off < w.n) {
        ssize_t n = write(fd, w.p + off, w.n - off);
        if (n <= 0) { close(fd); free(w.p); free(keep); return -LX_EIO; }
        off += (size_t)n;
    }
    free(w.p);
    lseek(fd, 0, SEEK_SET);
    char v[16];
    snprintf(v, sizeof v, "%d", fd);
    setenv("LKD_REEXEC_FD", v, 1);

    int fam = lkd_family_export();
    int survivors[4] = {fd, fam, env_fd("LKD_PTRACE_FD"), env_fd("LKD_FAMSVC_FD")};
    for (int i = 0; i < 4; i++) {
        if (survivors[i] < 0) continue;
        if (nkeep == cap_keep) {
            int *nk = realloc(keep, (size_t)(cap_keep + 4) * sizeof *keep);
            if (!nk) break;
            keep = nk;
            cap_keep += 4;
        }
        keep[nkeep++] = survivors[i];
    }
    close_others_on_exec(keep, nkeep);
    free(keep);
    return fd;
}

/* ---- import -------------------------------------------------------------------------------------- */

int lkd_reexec_pending(void)
{
    return env_fd("LKD_REEXEC_FD") >= 0;
}

lkd_task *lkd_reexec_import(lkd_reexec_info *info)
{
    int fd = env_fd("LKD_REEXEC_FD");
    memset(info, 0, sizeof *info);
    unsetenv("LKD_REEXEC_FD");
    if (fd < 0) { errno = ENOENT; return NULL; }
    off_t size = lseek(fd, 0, SEEK_END);
    char *data = size > 0 ? malloc((size_t)size) : NULL;
    if (!data) { close(fd); errno = ENOMEM; return NULL; }
    lseek(fd, 0, SEEK_SET);
    size_t got = 0;
    while (got < (size_t)size) {
        ssize_t n = read(fd, data + got, (size_t)size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(fd);
    struct rbuf r = {data, got, 0, 0};
    if (r_u32(&r) != REEXEC_MAGIC || r_u32(&r) != REEXEC_VERSION) { free(data); errno = EINVAL; return NULL; }
    int32_t pid = (int32_t)r_u32(&r);
    (void)r_u32(&r); /* tid: de_thread made it the pid */
    info->old_tid = (int32_t)r_u32(&r);
    uint32_t personality = r_u32(&r), nnp = r_u32(&r);
    char *cwd = r_str(&r), *root = r_str(&r);
    uint32_t umask = r_u32(&r);
    info->guest_path = r_str(&r);
    info->original_path = r_str(&r);
    info->argv = r_vec(&r);
    info->envp = r_vec(&r);
    uint64_t sl = r_u64(&r);
    const void *sb = r.err || r.at + sl > r.n ? NULL : r.p + r.at;
    r.at += sb ? sl : 0;
    if (r.err || !info->guest_path || !info->argv || !info->envp) {
        free(cwd);
        free(root);
        free(data);
        lkd_reexec_info_free(info);
        errno = EINVAL;
        return NULL;
    }
    info->cwd = cwd ? strdup(cwd) : strdup("/");

    lkd_main_spec spec;
    memset(&spec, 0, sizeof spec);
    spec.size = sizeof spec;
    spec.exe_path = info->guest_path;
    spec.argv = (const char *const *)info->argv;
    spec.envp = (const char *const *)info->envp;
    spec.cwd = info->cwd;
    spec.pid = pid;
    lkd_task *t = lkd_task_create_main(&spec);
    if (!t) { free(cwd); free(root); free(data); return NULL; }
    lkd_set_current(t);
    pthread_mutex_lock(&t->proc->lock);
    t->proc->personality = personality;
    t->proc->no_new_privs = (uint8_t)nnp;
    pthread_mutex_unlock(&t->proc->lock);
    lkd_fsctx_restore(t, cwd ? cwd : "/", root ? root : "/", umask);
    free(cwd);
    free(root);
    if (sb && sl) lkd_sig_exec_import(t, sb, (size_t)sl);

    uint32_t carried = r_u32(&r);
    for (uint32_t i = 0; i < carried && !r.err; i++) {
        int guest_fd = (int)r_u32(&r);
        uint32_t k = r_u32(&r);
        int h[MAX_HOST_PER_FD];
        if (k == 0 || k > MAX_HOST_PER_FD) { r.err = 1; break; }
        for (uint32_t j = 0; j < k; j++) h[j] = (int)r_u32(&r);
        if (r.err) break;
        lkd_fdobj *objs[MAX_HOST_PER_FD] = {0};
        int n = net_scm_import(t, h, (int)k, objs, MAX_HOST_PER_FD);
        if (n >= 1) {
            int e = lkd_fd_install_at(t, guest_fd, objs[0], 0);
            if (e < 0) lkd_log("reexec: fd %d of pid %d not restored (%d)", guest_fd, pid, e);
        } else {
            lkd_log("reexec: fd %d of pid %d not rebuilt", guest_fd, pid);
        }
        for (int j = 0; j < n; j++) lkd_fdobj_put(objs[j]);
    }
    free(data);
    lkd_ptrace_reexec_adopt(t);
    return t;
}

void lkd_reexec_info_free(lkd_reexec_info *info)
{
    free(info->guest_path);
    free(info->original_path);
    free(info->cwd);
    free_vec(info->argv);
    free_vec(info->envp);
    memset(info, 0, sizeof *info);
}
