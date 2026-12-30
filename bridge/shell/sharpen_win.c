/* The window side of the upscale pass (sharpen.h): a window whose app asked for the filter (`apklayer settings` render-filter sgsr1 / neural: DMABUF_FRAME's
 * flags word) and renders at a size other than the window's pixels is shown through sharpen.c's output ring instead of the app's own buffer. The app's
 * buffers are still imported as wl_buffers (dmabuf.c): anything failing here shows them, as without the filter.
 *
 * The pass is prepared on a worker thread (sharpen_ahead.c; EGL, shaders: ~100 ms): an app sends a burst of frames when it starts and the display sink, which holds
 * six acquired buffers at most, wedges for good if the shell does not hand buffers back during it ("max acquired buffer count reached"). So the first
 * frames take the normal path and the app's dmabufs are kept (dups) until the helper is done, which imports them too; sharpen_win_poll (the main loop) then
 * shows the current frame through the pass (with frame generation and an empty shader cache another process filters the window until then: sharpen_stand.c). With frame generation the helper makes and warms up its part too (framegen_prepare), or takes the instance made
 * ahead when the app was launched (sharpen_ahead). A closed window's instance is torn down on that thread as well.
 *
 * A window on the neural pass renders on its own thread (apklayer patch): the pass takes milliseconds and the shell's main thread serves every window and
 * the input, so sharpen_win_show only posts the frame (the newest waiting one replaces an older waiting one, which goes back to the app) and
 * sharpen_win_poll commits the finished output. The app's buffer goes back to the app only when its frame is done. */
#include <pthread.h>
#include <string.h>
#include <poll.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include "shell.h"

#ifdef HAVE_SHARPEN
#include "sharpen.h"
#include "sharpen_stand.h"

#define OUT_SLOTS 16  /* SLOTS in sharpen.c (apklayer patch: 8 before frame generation, 12 before it drew ahead) */
#define DRM_FORMAT_XRGB8888 0x34325258u
enum { S_NONE, S_PREPARING, S_READY, S_OFF };

struct kept {  /* one app buffer's dmabuf, until the pass can import it */
    int valid, n, w, h;
    int fd[4];
    uint32_t fourcc, stride[4], offset[4];
    uint64_t modifier;
    unsigned serial;                /* counts what this index was (an import, a drop) */
};

struct swin {
    struct sharpen *s;
    struct wl_buffer *wl[OUT_SLOTS];
    struct kept kept[DBUF_MAX];
    int w[DBUF_MAX], h[DBUF_MAX];  /* the app's buffers' sizes, once imported */
    int state;
    int thread_done, thread_rc;     /* done: 0 the helper runs, 1 it is done, 2 the window closed first (the helper frees this) */
    pthread_mutex_t km;             /* kept, written by the main thread while the helper copies from it */
    unsigned ahead[DBUF_MAX];       /* the serial of the buffer the helper imported (0: none) */
    int p_behind;                   /* the helper has an instance made ahead before it: frames are shown as they are until then */
    int p_mods;
    uint64_t p_mod[DMABUF_MODS_MAX];
    struct kept sample;             /* the first buffer, for the helper (its own dups) */
    int p_fg, p_neural, p_feather, p_ow, p_oh; /* the helper prepares frame generation too, for this window's way and size */
    enum framegen_how p_how;
    float p_sh;
    int said_ok, said_fail, said_skip, ok_n, fail_n;
    long long pending_ms;           /* when the waiting frame started to wait (the watchdog in sharpen_win_poll) */
    int pending;                    /* an app buffer waiting for a free output buffer (-1: none; held back until it is drawn) */
    int keep;                       /* the buffer being shown again is the compositor's already: not given back here */
    struct window *win;
    /* the neural window's render thread: one job at a time (wstate: 0 idle, 1 posted, 2 running, 3 done) */
    pthread_t wthread;
    pthread_mutex_t wm;
    pthread_cond_t wc;
    int wstarted, wquit, wstate;
    int jbuf, jnocap, jow, joh, jrc, jslot, jfresh, jdead, jkeep, jcaptured, jgave;  /* jnocap: draw the snapshot already taken (no app buffer); jcaptured: the GPU has copied the app's buffer, jgave: it went back to the app */
    int snap_wait, snap_retry, swow, swoh;  /* a captured frame waits for a free output buffer (all are with the compositor); retry: a slot was freed while a job ran */
    float jsh;
    int queued;                     /* the newest frame that arrived while a job ran or a frame was in flight (-1: none) */
    /* the filtered frame in flight (apklayer patch): submitted on the main thread, committed when its fence signals (sharpen_win_poll), never waited for */
    int fence_fd, f_buf, f_slot, f_fresh, f_ow, f_oh, f_keep, f_dead;
    long long f_ms;
    /* the GPU was reset (gpu_lost): how often, the last time, when a new instance may be made; the picture on screen, whose wl_buffer lives until it is replaced */
    int lost_n;
    long long lost_ms, again_ms;
    int on_slot;                    /* the output slot the compositor shows (-1: none, or it let go of it) */
    struct wl_buffer *old;
    /* while the helper prepares frame generation for seconds: SGSR 1 by another process (sharpen_stand.c) */
    struct stand *st;
    int st_state;                   /* S_NONE not needed yet, or (st gone) not again; else ST_* */
    int st_buf, st_keep, st_queued, st_skip, st_on;  /* the buffer it draws from, as f_buf and f_keep; the newest frame behind it (-1: none); skip: its picture is not wanted any more; its slot on screen (-1) */
    int st_ow, st_oh, st_n;
    long long st_ms;                /* asked then; before that: the helper's start */
    struct wl_buffer *st_wl[OUT_SLOTS];
    int last;                       /* the app buffer that came last */
};
enum { ST_NONE, ST_STARTS, ST_READY, ST_DRAWS, ST_OVER };
#define STAND_AFTER_MS 400   /* with a full shader cache the pass is there sooner */
#define STAND_START_MS 5000  /* it may compile too */

/* The render thread wakes the main loop through this eventfd when the GPU has copied the app's buffer and when a job is done (apklayer patch): the loop
 * polled every 2 ms while a job ran, which added 0-2 ms to each filtered commit and to each buffer going back to the app (140-410 wakeups/s on mp100).
 * APKLAYER_SHARPEN_WAKEFD=0: the 2 ms poll as before. */
static int wake_fd = -1;

/* What the main loop polls (sharpen_win_fd): an epoll set of the eventfd and the fences of the frames in flight, so main.c polls one fd. */
static int ep = -1;

static void ep_ctl(int op, int fd)
{
    if (ep < 0 && op == EPOLL_CTL_ADD) ep = epoll_create1(EPOLL_CLOEXEC);
    struct epoll_event e = { .events = EPOLLIN, .data.fd = fd };
    if (ep >= 0 && fd >= 0) epoll_ctl(ep, op, fd, &e);
}

static void wake_main(void)
{
    if (wake_fd >= 0) { uint64_t one = 1; if (write(wake_fd, &one, sizeof one) < 0) { /* full (never in practice): the loop is awake anyway */ } }
}

/* the environment's debug knobs, read once (this runs per frame) */
static int debug_on(void) { static int v = -1; if (v < 0) v = getenv("APKLAYER_RUNTIME_DEBUG") != NULL; return v; }
static int dump_on(void) { static int v = -1; if (v < 0) v = getenv("APKLAYER_SHARPEN_DUMP") && !getenv("APKLAYER_SHARPEN_DUMP_SEQ"); return v; }

static void kept_close(struct kept *k)
{
    unsigned serial = k->serial;
    for (int i = 0; i < k->n && i < 4; i++) if (k->fd[i] >= 0) close(k->fd[i]);
    memset(k, 0, sizeof *k);
    k->serial = serial;
}

static struct kept kept_dup(const struct kept *k)
{
    struct kept d = *k;
    for (int i = 0; i < d.n; i++) d.fd[i] = dup(k->fd[i]);
    return d;
}

static void give_back(struct window *w, int buf, const char *why)
{
    if (debug_on()) fprintf(stderr, "[shell] render filter: release buffer %d (%s)\n", buf, why);
    window_dmabuf_release(w, buf);
}

static void job_post(struct swin *sw, int buf, int nocap, int ow, int oh, float sh);

/* 1: a bw x bh buffer is the window's own picture, nothing to resample (ow x oh: the window's pixels). The app sizes its buffers as content size x scale
 * percent, truncated (vdisplay, AppHost); the compositor rounds content size x 120ths / 120: at 125, 150, 175 or 225 % an odd size is a pixel apart, which
 * sent every frame of such a window through the whole pass for a 1 px stretch (850x391 @225%: 1912x879 -> 1913x880). A rounded percent (117 %) is more. */
int sharpen_win_own_pixels(const struct window *w, int bw, int bh, int ow, int oh)
{
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, s = window_scale(w);
    return (abs(bw - ow) <= 1 && abs(bh - oh) <= 1) || (bw == lw * s / 100 && bh == lh * s / 100);
}

static void slot_released(void *data, struct wl_buffer *b)
{
    struct swin *sw = data;
    static int n_rel;
    for (int i = 0; i < OUT_SLOTS; i++) if (sw->st_wl[i] == b) { if (sw->st_on == i) sw->st_on = -1; stand_release(sw->st, i); return; }
    if (b == sw->old) { wl_buffer_destroy(b); sw->old = NULL; return; }  /* the last picture of an instance that went with a GPU reset */
    for (int i = 0; i < OUT_SLOTS; i++)
        if (sw->wl[i] == b) { sharpen_slot_release(sw->s, i); if (sw->on_slot == i) sw->on_slot = -1; if (debug_on()) fprintf(stderr, "[shell] %s: render filter: compositor released slot %d (%d)\n", sw->win->title, i, ++n_rel); }
    if (sw->snap_wait && sw->wstarted) {  /* a captured frame waits for an output buffer */
        if (sw->wstate == 0) { sw->snap_wait = 0; job_post(sw, -1, 1, sw->swow, sw->swoh, 0); }
        else sw->snap_retry = 1;
    }
    if (sw->pending >= 0) {  /* the newest frame waited for a free output buffer: draw it now (as the app's own if the pass cannot) */
        int buf = sw->pending;
        sw->pending = -1;
        static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
        if (debug_on()) fprintf(stderr, "[shell] %s: render filter: the waiting frame (buffer %d) is drawn\n", sw->win->title, buf);
        window_dmabuf_show(sw->win, buf, whole);
    }
}
static const struct wl_buffer_listener slot_listener = { slot_released };

/* no stand-in any more: the pass is there, or the window goes. What it has on screen stays until the next picture */
static void stand_over(struct swin *sw, int hung)
{
    if (!sw->st) return;
    ep_ctl(EPOLL_CTL_DEL, stand_fd(sw->st));
    stand_end(sw->st, hung);
    sw->st = NULL;
    sw->st_state = ST_OVER;
    for (int i = 0; i < OUT_SLOTS; i++) {
        if (!sw->st_wl[i]) continue;
        if (i == sw->st_on) { if (sw->old) wl_buffer_destroy(sw->old); sw->old = sw->st_wl[i]; }
        else wl_buffer_destroy(sw->st_wl[i]);
        sw->st_wl[i] = NULL;
    }
    sw->st_on = -1;
}

static void swin_free(struct swin *sw)
{
    for (int i = 0; i < DBUF_MAX; i++) kept_close(&sw->kept[i]);
    for (int i = 0; i < OUT_SLOTS; i++) if (sw->wl[i]) wl_buffer_destroy(sw->wl[i]);
    if (sw->old) wl_buffer_destroy(sw->old);
    stand_over(sw, 0);
    sharpen_close_later(sw->s);
    pthread_mutex_destroy(&sw->km);
    free(sw);
}

/* the instance made ahead instead of this window's own, still empty one, if it takes the app's buffers */
static void adopt(struct swin *sw)
{
    struct kept *k = &sw->sample;
    struct sharpen *s = sharpen_ahead_take();
    if (!s) return;
    int ok = sharpen_import(s, 0, k->fourcc, k->w, k->h, k->n, k->fd, k->stride, k->offset, k->modifier) == 0;
    sharpen_forget(s, 0);
    if (!ok || sharpen_lost(s)) { sharpen_close(s); return; }  /* another GPU's, or the GPU was reset since */
    sharpen_accept(s, sw->p_mod, sw->p_mods);
    sharpen_close(sw->s);
    sw->s = s;
}

/* the app's buffers that are here already, imported and drawn from once: what is left for the main thread is the commit */
static void import_ahead(struct swin *sw)
{
    int bufs[DBUF_MAX], n = 0;
    for (int b = 0; b < DBUF_MAX; b++) {
        pthread_mutex_lock(&sw->km);
        struct kept k = sw->kept[b].valid ? kept_dup(&sw->kept[b]) : (struct kept){ 0 };
        pthread_mutex_unlock(&sw->km);
        if (!k.valid) continue;
        if (sharpen_import(sw->s, b, k.fourcc, k.w, k.h, k.n, k.fd, k.stride, k.offset, k.modifier) == 0) {
            sw->ahead[b] = k.serial;
            if (k.w == sw->sample.w && k.h == sw->sample.h) bufs[n++] = b;
        }
        kept_close(&k);
    }
    if (sw->p_fg) framegen_warm(sw->s, bufs, n, sw->p_how, sw->p_ow, sw->p_oh, sw->p_sh);
}

static void prepare(void *arg)
{
    struct swin *sw = arg;
    struct kept *k = &sw->sample;
    if (__atomic_load_n(&sw->thread_done, __ATOMIC_ACQUIRE) == 2) { kept_close(k); swin_free(sw); return; }  /* closed while it waited for its turn */
    if (sw->p_fg && stand_knob(2, 0) > 0) usleep((unsigned)stand_knob(2, 0) * 1000);
    if (sw->p_fg) adopt(sw);
    sharpen_set_feather(sw->s, sw->p_feather);
    sw->thread_rc = sharpen_prepare(sw->s, k->fourcc, k->w, k->h, k->n, k->fd, k->stride, k->offset, k->modifier);
    if (sw->thread_rc == 0 && sw->p_fg && __atomic_load_n(&sw->thread_done, __ATOMIC_ACQUIRE) == 0) {
        sharpen_set_neural(sw->s, sw->p_neural);
        framegen_prepare(sw->s, k->fourcc, k->w, k->h, k->n, k->fd, k->stride, k->offset, k->modifier, sw->p_how, sw->p_ow, sw->p_oh, sw->p_sh);
    }
    if (sw->thread_rc == 0 && __atomic_load_n(&sw->thread_done, __ATOMIC_ACQUIRE) == 0) import_ahead(sw);
    if (__atomic_exchange_n(&sw->thread_done, 1, __ATOMIC_ACQ_REL) == 2) { kept_close(&sw->sample); swin_free(sw); }  /* the window is gone; none of its output slots had a wl_buffer yet */
    wake_main();
}

static int import_kept(struct swin *sw, int buf)
{
    struct kept *k = &sw->kept[buf];
    if (!k->valid) return -1;
    int rc = sharpen_import(sw->s, buf, k->fourcc, k->w, k->h, k->n, k->fd, k->stride, k->offset, k->modifier);
    if (rc == 0) { sw->w[buf] = k->w; sw->h[buf] = k->h; }  /* its dmabuf stays: the app sends it once, and a GPU reset makes another import of it necessary */
    else kept_close(k);
    return rc;
}

static void *render_thread(void *arg)
{
    struct swin *sw = arg;
    pthread_mutex_lock(&sw->wm);
    for (;;) {
        while (!sw->wquit && sw->wstate != 1) pthread_cond_wait(&sw->wc, &sw->wm);
        if (sw->wquit) break;
        sw->wstate = 2;
        int buf = sw->jbuf, nocap = sw->jnocap, ow = sw->jow, oh = sw->joh;
        float sh = sw->jsh;
        pthread_mutex_unlock(&sw->wm);
        int slot = -1, fresh = 0, rc;
        if (nocap) rc = sharpen_render_snapshot(sw->s, 0, ow, oh, sh, &slot, &fresh);
        else if (sharpen_neural_capture(sw->s, buf, ow, oh, 0) == 0) {  /* the app's buffer is copied: the main loop gives it back before the network runs */
            __atomic_store_n(&sw->jcaptured, 1, __ATOMIC_RELEASE);
            wake_main();  /* the main loop gives the app's buffer back now */
            rc = sharpen_render_snapshot(sw->s, 0, ow, oh, sh, &slot, &fresh);
        } else rc = sharpen_render(sw->s, buf, ow, oh, sh, &slot, &fresh);  /* the neural pass cannot take this frame: the usual pass, with the buffer held */
        pthread_mutex_lock(&sw->wm);
        sw->jrc = rc; sw->jslot = slot; sw->jfresh = fresh;
        sw->wstate = 3;
        wake_main();
    }
    pthread_mutex_unlock(&sw->wm);
    return NULL;
}

static void wake_open(void)
{
    const char *wenv = getenv("APKLAYER_SHARPEN_WAKEFD");
    if (wake_fd < 0 && !(wenv && !strcmp(wenv, "0"))) { wake_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK); ep_ctl(EPOLL_CTL_ADD, wake_fd); }
    if (wake_fd >= 0) sharpen_main_wake(wake_main);
}

static int worker_start(struct swin *sw)
{
    if (sw->wstarted) return 0;
    wake_open();
    pthread_mutex_init(&sw->wm, NULL);
    pthread_cond_init(&sw->wc, NULL);
    if (pthread_create(&sw->wthread, NULL, render_thread, sw) != 0) return -1;
    sw->wstarted = 1;
    return 0;
}

static void worker_stop(struct swin *sw)
{
    if (!sw->wstarted) return;
    pthread_mutex_lock(&sw->wm);
    sw->wquit = 1;
    pthread_cond_signal(&sw->wc);
    pthread_mutex_unlock(&sw->wm);
    pthread_join(sw->wthread, NULL);
    sw->wstarted = 0;
}

static void job_post(struct swin *sw, int buf, int nocap, int ow, int oh, float sh)
{
    pthread_mutex_lock(&sw->wm);
    sw->jbuf = buf; sw->jnocap = nocap; sw->jow = ow; sw->joh = oh; sw->jsh = sh; sw->jdead = 0; sw->jkeep = nocap ? 1 : sw->keep; sw->jcaptured = 0; sw->jgave = 0; sw->snap_wait = 0; sw->wstate = 1;  /* keep: the buffer shown again is the compositor's already, never given back */
    pthread_cond_signal(&sw->wc);
    pthread_mutex_unlock(&sw->wm);
}

/* *b becomes the wl_buffer of o, whose fd is closed */
static void out_buffer(struct swin *sw, struct wl_buffer **b, const struct sharpen_out *o)
{
    if (*b) wl_buffer_destroy(*b);
    struct zwp_linux_buffer_params_v1 *p = zwp_linux_dmabuf_v1_create_params(dmabuf_mgr);
    uint64_t modifier = o->modifier;
    if (modifier == 0) {  /* as dmabuf.c: an explicit LINEAR the compositor did not list fails the import */
        int ok = 0;
        for (int i = 0; i < dmabuf_linear_n; i++) ok |= dmabuf_linear[i] == DRM_FORMAT_XRGB8888;
        if (!ok) modifier = 0x00ffffffffffffffull;
    }
    zwp_linux_buffer_params_v1_add(p, o->fd, 0, o->offset, o->stride, (uint32_t)(modifier >> 32), (uint32_t)modifier);
    *b = zwp_linux_buffer_params_v1_create_immed(p, o->w, o->h, DRM_FORMAT_XRGB8888, 0);
    zwp_linux_buffer_params_v1_destroy(p);
    close(o->fd);
    wl_buffer_add_listener(*b, &slot_listener, sw);
}

/* attach output slot `slot` to the window surface and commit (no app-buffer give-back): its wl_buffer is built and cached on the first use of the slot.
 * Returns 0, -1 when the slot has no dmabuf (the slot is released). Shared by the filter's present (commit_slot) and the frame-generation present. */
static int attach_slot(struct window *w, struct swin *sw, int slot, int fresh, int ow, int oh)
{
    sharpen_win_trim(w);  /* first: a slot made again for a picture that was dropped (a resize) still has the old buffer's wl_buffer */
    if (fresh || !sw->wl[slot]) {
        struct sharpen_out o;
        if (sharpen_slot_info(sw->s, slot, &o) < 0) { sharpen_slot_release(sw->s, slot); return -1; }
        out_buffer(sw, &sw->wl[slot], &o);
    }
    w->framed = 1;
    vsync_buffer_commit(w);
    wl_surface_attach(w->surface, sw->wl[slot], 0, 0);
    sw->on_slot = slot;
    surface_damage(w->surface, 0, 0, ow, oh);
    wl_surface_commit(w->surface);
    return 0;
}

/* the wl_buffers of slots whose buffer was given back or made again (the compositor's import holds its memory until then) */
void sharpen_win_trim(struct window *w)
{
    struct swin *sw = w->sharp;
    uint32_t m = sw ? sharpen_trimmed(sw->s) : 0;
    for (int i = 0; m && i < OUT_SLOTS; i++) if (m & (1u << i)) sharpen_win_slot_unbind(w, i);
}

/* the output slot `slot` holds the filtered frame of app buffer `buf`: its wl_buffer is made (a new slot) and shown, then the app's buffer goes back */
static void commit_slot(struct window *w, struct swin *sw, int buf, int slot, int fresh, int ow, int oh, int keep)
{
    if (fgwin_picture(w, slot, fresh, ow, oh)) {  /* frame generation takes the filtered picture (it blends filtered pictures): the app's buffer goes back as usual */
        if (sw->pending == buf) sw->pending = -1;
        if (!keep) give_back(w, buf, "drawn (frame generation)");
        return;
    }
    if (attach_slot(w, sw, slot, fresh, ow, oh) < 0) {  /* keep: on screen already, or (a neural snapshot) back with the app: not attached again */
        fprintf(stderr, "[shell] %s: render filter: no output dmabuf\n", w->title);
        static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
        if (!keep) window_dmabuf_attach(w, buf, whole);
        return;
    }
    if (sw->pending == buf) sw->pending = -1;
    static int n_commit;
    if (debug_on()) fprintf(stderr, "[shell] %s: render filter: commit %d (buffer %d, slot %d, %s)\n", w->title, ++n_commit, buf, slot, keep ? "kept" : "given back");
    if (dump_on() && (n_commit <= 3 || n_commit % 25 == 0)) {  /* a test aid: what the compositor was given (PPM) */
        char path[300];
        unsigned char *px = malloc((size_t)ow * oh * 4);
        snprintf(path, sizeof path, "%s/commit-%04d.ppm", getenv("APKLAYER_SHARPEN_DUMP"), n_commit);
        FILE *f = px && sharpen_readback(sw->s, slot, px) == 0 ? fopen(path, "wb") : NULL;
        if (f) {
            fprintf(f, "P6\n%d %d\n255\n", ow, oh);
            for (int y = 0; y < oh; y++) for (int x = 0; x < ow; x++) fwrite(px + ((size_t)y * ow + x) * 4, 1, 3, f);
            fclose(f);
        }
        free(px);
    }
    if (!keep) give_back(w, buf, "drawn");  /* the pass is done: it no longer reads the app's buffer (the sink holds six acquired buffers at most) */
}

#define LATE_MS 100  /* a frame that took so long is looked at (30 us) before it is shown: a reset has a hang before it. The others' loss is seen by the next draw */
/* the frame in flight is drawn (its fence signalled, main loop): shown, its app buffer given back, the newest frame that came meanwhile drawn next; hung: its
 * fence did not signal for a second, or the GPU was reset meanwhile: the app's own picture instead */
static void flight_done(struct window *w, struct swin *sw, int hung)
{
    static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
    ep_ctl(EPOLL_CTL_DEL, sw->fence_fd);
    close(sw->fence_fd);
    sw->fence_fd = -1;
    sharpen_render_done(sw->s);
    if (sw->f_dead) sharpen_slot_release(sw->s, sw->f_slot);  /* the app destroyed the buffer meanwhile: nothing to show or give back */
    else if (hung || (now_ms() - sw->f_ms > LATE_MS && sharpen_check(sw->s))) { sharpen_slot_release(sw->s, sw->f_slot); if (w->configured) window_dmabuf_attach(w, sw->f_buf, whole); }
    else commit_slot(w, sw, sw->f_buf, sw->f_slot, sw->f_fresh, sw->f_ow, sw->f_oh, sw->f_keep);
    if (sw->queued >= 0 && !(sw->wstarted && sw->wstate != 0) && !sharpen_lost(sw->s)) {
        int b = sw->queued;
        sw->queued = -1;
        if (!sharpen_win_show(w, b) && w->configured && !fgwin_frame(w, b)) window_dmabuf_attach(w, b, whole);  /* framegen may have come back meanwhile */
    }
}

/* a finished job of the render thread (main loop) */
static void job_done(struct window *w, struct swin *sw)
{
    static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
    pthread_mutex_lock(&sw->wm);
    int buf = sw->jbuf, ow = sw->jow, oh = sw->joh, rc = sw->jrc, slot = sw->jslot, fresh = sw->jfresh, dead = sw->jdead, keep = sw->jkeep, captured = sw->jcaptured, gave = sw->jgave;
    sw->wstate = 0;
    pthread_mutex_unlock(&sw->wm);
    if (dead) {  /* the app destroyed the buffer meanwhile: nothing to show or give back */
        if (rc == 0) sharpen_slot_release(sw->s, slot);
    } else if (rc == -2 && captured) {  /* the frame is a snapshot: it waits for a free output buffer, the app's buffer is not needed any more */
        if (!gave && !keep) give_back(w, buf, "captured");
        sw->snap_wait = 1; sw->swow = ow; sw->swoh = oh;
        if (sw->snap_retry) { sw->snap_retry = 0; sw->snap_wait = 0; job_post(sw, -1, 1, ow, oh, 0); return; }
    } else if (rc == -2) {  /* all output buffers are with the compositor: this frame is drawn at the next release */
        if (sw->pending != buf) sw->pending_ms = now_ms();
        sw->pending = buf;
    } else if (rc < 0) {
        sw->fail_n++;
        if (!sw->said_fail++) fprintf(stderr, "[shell] %s: render filter: the pass could not draw %dx%d -> %dx%d (shown as it is)\n", w->title, sw->w[buf], sw->h[buf], ow, oh);
        /* a captured buffer that already went back to the app is the app's again (it may be drawing into it): not shown, or the compositor would show a frame
         * being drawn and its release would hand the buffer back a second time */
        if (w->configured && !(captured && gave)) window_dmabuf_attach(w, buf, whole);
    } else {
        if (!sw->said_ok++) fprintf(stderr, "[shell] %s: render filter: %dx%d -> %dx%d\n", w->title, sw->w[buf], sw->h[buf], ow, oh);
        sw->ok_n++;
        if (debug_on() && (sw->ok_n + sw->fail_n) % 50 == 0) fprintf(stderr, "[shell] %s: render filter: %d frames filtered, %d shown as they are\n", w->title, sw->ok_n, sw->fail_n);
        commit_slot(w, sw, buf, slot, fresh, ow, oh, keep || (captured && gave));
        if (captured && !gave && !keep) { /* given back by commit_slot: keep == 0 here */ }
    }
    if (sw->queued >= 0 && !sharpen_lost(sw->s)) {  /* the newest frame that came in meanwhile (after a GPU reset: gpu_lost shows it) */
        int b = sw->queued;
        sw->queued = -1;
        if (!sharpen_win_show(w, b) && w->configured) window_dmabuf_attach(w, b, whole);
    }
}

void sharpen_win_import(struct window *w, int buf, const int32_t *m, const int *fds, int nfds)
{
    if (!(w->filter || fgwin_set(w)) || !dmabuf_mgr || nfds < 1 || buf < 0 || buf >= DBUF_MAX) return;  /* frame generation needs the import too, also while it is off after a failure: buffers come once (apklayer patch) */
    struct swin *sw = w->sharp;
    if (!sw) {
        sw = w->sharp = calloc(1, sizeof *sw);
        if (!sw) return;
        sw->win = w;
        sw->pending = -1;
        sw->queued = -1;
        sw->fence_fd = sw->on_slot = sw->st_on = sw->st_queued = sw->last = -1;
        pthread_mutex_init(&sw->km, NULL);
        sw->s = sharpen_open();
        if (!sw->s) { sw->state = S_OFF; return; }
        sharpen_accept(sw->s, dmabuf_xrgb_mods, dmabuf_xrgb_n);
    }
    if (sw->state == S_OFF) return;
    if (sw->pending == buf) sw->pending = -1;  /* the app made a new buffer of this index (a resize): the waiting frame is gone */
    struct kept *k = &sw->kept[buf];
    pthread_mutex_lock(&sw->km);
    kept_close(k);
    k->serial++;
    k->valid = 1; k->n = nfds > 4 ? 4 : nfds; k->w = m[3]; k->h = m[4]; k->fourcc = (uint32_t)m[2];
    k->modifier = ((uint64_t)(uint32_t)m[7] << 32) | (uint32_t)m[6];
    for (int i = 0; i < k->n; i++) { k->fd[i] = dup(fds[i]); k->stride[i] = (uint32_t)m[8 + i]; k->offset[i] = (uint32_t)m[12 + i]; }
    pthread_mutex_unlock(&sw->km);
    if (sw->st) { if (sw->st_queued == buf) sw->st_queued = -1; stand_import(sw->st, buf, k->fourcc, k->w, k->h, k->n, k->fd, k->stride, k->offset, k->modifier); }
    if (sw->state == S_READY && import_kept(sw, buf) < 0) {
        fprintf(stderr, "[shell] %s: render filter: the GPU could not import a buffer of the app (shown as it is)\n", w->title);
        sw->w[buf] = 0;
    }
}

/* The first frame that needs a resample starts the helper, which prepares the pass from that buffer while frames go the normal way. A window shown at its
 * own pixels never builds it (an EGL context, the shaders: ~100 ms and tens of MB in the shell for each window). */
static void prepare_start(struct window *w, struct swin *sw, int buf, int ow, int oh)
{
    struct kept *k = &sw->kept[buf], *s = &sw->sample;
    int fits = k->w <= ow && k->h <= oh, own = !w->filter || sharpen_win_own_pixels(w, k->w, k->h, ow, oh);
    sw->p_fg = fgwin_want(w); sw->p_neural = w->neural; sw->p_feather = w->feather; sw->p_sh = sharpen_win_sharpness(w);
    sw->p_how = own ? FRAMEGEN_RAW : fits && fgwin_upscales(w) ? FRAMEGEN_UP : FRAMEGEN_SLOTS;  /* as sharpen_win_show and fgwin_frame will */
    sw->p_ow = own && fits ? k->w : ow; sw->p_oh = own && fits ? k->h : oh;
    *s = kept_dup(k);
    sw->p_mods = dmabuf_xrgb_n;
    memcpy(sw->p_mod, dmabuf_xrgb_mods, sizeof sw->p_mod);
    sw->p_behind = sharpen_ahead_busy();
    sw->thread_done = 0;
    sw->state = S_PREPARING;
    sw->st_state = ST_NONE;
    sw->st_ms = now_ms();
    wake_open();
    sharpen_job(prepare, sw);
}

/* the size the stand-in draws app buffer buf at: 1, or 0: such a frame is shown as it is */
static int stand_takes(const struct window *w, const struct swin *sw, int buf, int *ow, int *oh)
{
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h;
    if (!w->filter || w->turn || buf < 0 || buf >= DBUF_MAX || !sw->kept[buf].valid) return 0;
    window_output_px(w, lw, lh, ow, oh);
    return *ow > 0 && *oh > 0 && !sharpen_win_own_pixels(w, sw->kept[buf].w, sw->kept[buf].h, *ow, *oh);
}

/* the frame goes to the stand-in: 0, or -1: shown as it is */
static int stand_show(struct swin *sw, int buf, int keep, int ow, int oh)
{
    if (stand_draw(sw->st, buf, ow, oh, sharpen_win_sharpness(sw->win)) < 0) return -1;
    sw->st_state = ST_DRAWS; sw->st_buf = buf; sw->st_keep = keep; sw->st_skip = 0; sw->st_ow = ow; sw->st_oh = oh; sw->st_ms = now_ms();
    return 0;
}

/* the main loop, while the helper prepares the pass: the stand-in starts when that takes long; its picture is shown, the newest frame that came meanwhile drawn next */
static void stand_poll(struct window *w, struct swin *sw)
{
    static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
    struct stand_picture p;
    int ow, oh;
    if (!sw->st) {
        if (sw->st_state != ST_NONE || !sw->p_fg || now_ms() - sw->st_ms < stand_knob(1, STAND_AFTER_MS) || !stand_takes(w, sw, sw->last, &ow, &oh)) return;
        sw->st_state = ST_OVER;  /* one try a pass */
        if (!stand_wanted(dmabuf_have_main_device ? &dmabuf_main_device : NULL) || !(sw->st = stand_start(dmabuf_xrgb_mods, dmabuf_xrgb_n))) return;
        ep_ctl(EPOLL_CTL_ADD, stand_fd(sw->st));
        for (int b = 0; b < DBUF_MAX; b++) { const struct kept *k = &sw->kept[b]; if (k->valid) stand_import(sw->st, b, k->fourcc, k->w, k->h, k->n, k->fd, k->stride, k->offset, k->modifier); }
        stand_ready(sw->st, sw->last, ow, oh, sharpen_win_sharpness(w));  /* (a buffer dropped before it is drawn from: -1, no stand-in) */
        sw->st_state = ST_STARTS; sw->st_ms = now_ms(); sw->st_n = 0;
        return;
    }
    if (sw->st_state == ST_READY) { stand_take(sw->st, &p) < 0 ? stand_over(sw, 0) : (void)0; return; }
    int was = sw->st_state, buf = sw->st_buf, r = stand_take(sw->st, &p);
    if (r == 0) {
        if (now_ms() - sw->st_ms < (was == ST_STARTS ? STAND_START_MS : 1000)) return;
        fprintf(stderr, "[shell] %s: render filter: the stand-in does not answer\n", w->title);
    }
    sw->st_state = ST_READY;
    if (was == ST_STARTS) {
        if (r <= 0 || p.rc < 0) { stand_over(sw, r == 0); return; }
        if (w->plain_buf >= 0 && w->configured && stand_takes(w, sw, w->plain_buf, &ow, &oh)) stand_show(sw, w->plain_buf, 1, ow, oh);  /* the picture on screen */
        return;
    }
    if (r > 0 && p.rc == 0) {
        if (p.fresh) out_buffer(sw, &sw->st_wl[p.slot], &p.out);
        if (sw->st_skip || !w->configured || !sw->st_wl[p.slot]) stand_release(sw->st, p.slot);
        else {
            if (!sw->st_n++) fprintf(stderr, "[shell] %s: render filter: %dx%d by another process until frame generation is ready\n", w->title, sw->st_ow, sw->st_oh);
            w->framed = 1;
            vsync_buffer_commit(w);
            wl_surface_attach(w->surface, sw->st_wl[p.slot], 0, 0);
            sw->st_on = p.slot;
            surface_damage(w->surface, 0, 0, sw->st_ow, sw->st_oh);
            wl_surface_commit(w->surface);
            if (debug_on()) fprintf(stderr, "[shell] %s: render filter: stand-in commit %d (buffer %d, slot %d)\n", w->title, sw->st_n, buf, p.slot);
        }
    }
    int next = sw->st_queued, plain = r <= 0 || p.rc == -1;  /* -2: no output buffer is free, the picture on screen stays */
    sw->st_queued = -1;
    if (sw->st_skip == 2) {}                                 /* the app's buffer is gone */
    else if (plain && next < 0 && !sw->st_keep && !sw->st_skip && w->configured) window_dmabuf_attach(w, buf, whole);
    else if (!sw->st_keep) give_back(w, buf, "drawn (stand-in)");
    if (r <= 0) stand_over(sw, r == 0);
    if (next < 0 || !w->configured) return;
    if (sw->st && !__atomic_load_n(&sw->thread_done, __ATOMIC_ACQUIRE) && stand_takes(w, sw, next, &ow, &oh) && stand_show(sw, next, 0, ow, oh) == 0) return;
    if (sw->st && __atomic_load_n(&sw->thread_done, __ATOMIC_ACQUIRE)) sw->pending = next;  /* the pass itself takes it now */
    else window_dmabuf_attach(w, next, whole);
}

/* 1: the instance in use is lost, and no job of the render thread uses it (one that runs ends at once) */
static int lost_ready(const struct swin *sw) { return sw->state == S_READY && !(sw->wstarted && sw->wstate != 0) && sharpen_lost(sw->s); }

/* The GPU was reset: the pass and all it drew are gone. The newest frame is shown as the app's own at once, and the next one starts a new instance as a window's first
 * does, not at once: the driver needs a moment. Ever later when it happens again (perhaps by our own work), and after LOST_MAX in ten minutes the window stays unfiltered */
#define LOST_MAX 4
static void gpu_lost(struct window *w, struct swin *sw)
{
    static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
    long long t = now_ms();
    int show = -1;
    fgwin_reset(w);
    if (sw->fence_fd >= 0) {  /* the frame in flight; one kept (shown again) is the compositor's already */
        ep_ctl(EPOLL_CTL_DEL, sw->fence_fd);
        close(sw->fence_fd);
        sw->fence_fd = -1;
        if (!sw->f_dead) { if (sw->queued < 0) show = sw->f_buf; else if (!sw->f_keep) give_back(w, sw->f_buf, "the GPU was reset"); }
    }
    for (int i = 0; i < 2; i++) {
        int *b = i ? &sw->pending : &sw->queued;
        if (*b >= 0 && show >= 0 && show != *b) give_back(w, show, "the GPU was reset");
        if (*b >= 0) show = *b;
        *b = -1;
    }
    sw->snap_wait = sw->snap_retry = 0;
    for (int i = 0; i < OUT_SLOTS; i++) {
        if (!sw->wl[i]) continue;
        if (i == sw->on_slot) { if (sw->old) wl_buffer_destroy(sw->old); sw->old = sw->wl[i]; }  /* on screen until the next frame */
        else wl_buffer_destroy(sw->wl[i]);
        sw->wl[i] = NULL;
    }
    sw->on_slot = -1;
    sharpen_close_later(sw->s);
    sw->s = sharpen_open();
    if (sw->s) sharpen_accept(sw->s, dmabuf_xrgb_mods, dmabuf_xrgb_n);
    memset(sw->w, 0, sizeof sw->w); memset(sw->h, 0, sizeof sw->h); memset(sw->ahead, 0, sizeof sw->ahead);
    sw->lost_n = sw->lost_n && t - sw->lost_ms < 600000 ? sw->lost_n + 1 : 1;
    sw->lost_ms = t;
    sw->again_ms = t + (1000LL << 2 * (sw->lost_n - 1));  /* 1, 4, 16 s */
    sw->state = sw->s && sw->lost_n < LOST_MAX ? S_NONE : S_OFF;
    if (sw->state == S_OFF) fprintf(stderr, "[shell] %s: the GPU was reset %d times: the window stays unfiltered\n", w->title, sw->lost_n);
    else fprintf(stderr, "[shell] %s: the GPU was reset: shown unfiltered, a new render filter in %lld s\n", w->title, (sw->again_ms - t) / 1000);
    if (show >= 0 && w->configured) window_dmabuf_attach(w, show, whole);
}

/* the main loop: the helper may be done; then the kept buffers are imported and the frame on screen is shown again through the pass */
void sharpen_win_poll(void)
{
    stand_reap();
    if (wake_fd >= 0) { uint64_t v; if (read(wake_fd, &v, sizeof v) < 0) { /* nothing new (EAGAIN) */ } }  /* drained before the states are read: a later job wakes the next poll */
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct window *w = &windows[i];
        struct swin *sw = w->client ? w->sharp : NULL;
        if (w->client) fgwin_poll(w);  /* framegen's tween in flight: commit it when its fence signals */
        if (sw && sw->wstarted && !sw->jgave && !sw->jkeep && __atomic_load_n(&sw->jcaptured, __ATOMIC_ACQUIRE) && __atomic_load_n(&sw->wstate, __ATOMIC_ACQUIRE) >= 2 && !sw->jdead) { give_back(w, sw->jbuf, "captured"); sw->jgave = 1; }
        if (sw && sw->wstarted && __atomic_load_n(&sw->wstate, __ATOMIC_ACQUIRE) == 3) job_done(w, sw);
        if (sw && sw->fence_fd >= 0) {  /* the frame in flight: drawn (or the GPU hung for a second: shown as it is then) */
            struct pollfd pf = { sw->fence_fd, POLLIN, 0 };
            int done = poll(&pf, 1, 0) > 0;
            if (done || now_ms() - sw->f_ms > 1000) flight_done(w, sw, !done);
        }
        if (sw && lost_ready(sw)) { gpu_lost(w, sw); continue; }
        /* watchdog: a frame waiting for a free output buffer for over 100 ms (the compositor releases late or not at all) is shown as the app's own, so the app never stalls */
        if (sw && sw->state == S_READY && sw->pending >= 0 && w->configured && now_ms() - sw->pending_ms > 100) {
            static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
            int b = sw->pending;
            sw->pending = -1;
            if (debug_on()) fprintf(stderr, "[shell] %s: render filter: no output buffer for 100 ms, buffer %d shown as it is\n", w->title, b);
            window_dmabuf_attach(w, b, whole);
            continue;
        }
        if (!sw || sw->state != S_PREPARING) continue;
        stand_poll(w, sw);
        if (!__atomic_load_n(&sw->thread_done, __ATOMIC_ACQUIRE) || sw->st_state == ST_DRAWS) continue;
        stand_over(sw, 0);
        kept_close(&sw->sample);
        if (sharpen_lost(sw->s) || (sw->thread_rc < 0 && sw->lost_n)) { gpu_lost(w, sw); continue; }  /* reset while it was prepared, or no context yet after one: later */
        if (sw->thread_rc < 0) {
            fprintf(stderr, "[shell] %s: render filter off: no GPU takes the app's buffers\n", w->title);
            sw->state = S_OFF;
            if (sw->pending >= 0 && w->configured) { static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX }; int b = sw->pending; sw->pending = -1; window_dmabuf_attach(w, b, whole); }
            continue;
        }
        sw->state = S_READY;
        int ok = 0;
        for (int b = 0; b < DBUF_MAX; b++) {
            struct kept *k = &sw->kept[b];
            if (sw->ahead[b] && sw->ahead[b] == k->serial && k->valid) { sw->w[b] = k->w; sw->h[b] = k->h; ok++; }  /* the helper's import */
            else {
                if (sw->ahead[b]) sharpen_forget(sw->s, b);  /* gone or another one since */
                if (k->valid && import_kept(sw, b) == 0) ok++;
            }
        }
        if (debug_on()) fprintf(stderr, "[shell] %s: render filter ready: %d buffers imported\n", w->title, ok);
        if (ok && sw->pending >= 0 && w->configured) {  /* the newest frame that waited for the pass */
            static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
            int b = sw->pending;
            sw->pending = -1;
            window_dmabuf_show(w, b, whole);
        } else if (ok && w->plain_buf >= 0 && w->configured) {  /* the picture on screen is the app's own buffer: it goes through the pass now */
            static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
            sw->keep = 1;
            window_dmabuf_show(w, w->plain_buf, whole);
            sw->keep = 0;
        }
        if (sw->pending >= 0 && w->configured) {  /* no buffer could be imported: the waiting frame is shown as it is */
            static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
            int b = sw->pending;
            sw->pending = -1;
            window_dmabuf_attach(w, b, whole);
        }
    }
}

/* the poll timeout the main loop needs while a helper runs (ms, -1: none) */
int sharpen_win_timeout(void)
{
    int ms = -1, t = sharpen_ahead_tick();
    for (int i = 0; i < MAX_WINDOWS; i++) if (windows[i].client && windows[i].sharp && lost_ready(windows[i].sharp)) return 0;  /* seen after the last poll */
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].client && windows[i].sharp && ((struct swin *)windows[i].sharp)->wstate != 0 && wake_fd < 0) return 2;  /* a render thread job is in flight: look again soon (with the eventfd it wakes the loop itself) */
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].client) {  /* the fence wakes the loop; 1000 is the hung-GPU watchdog (the filter and framegen), less: framegen's next picture */
            int f = windows[i].sharp && ((struct swin *)windows[i].sharp)->fence_fd >= 0 ? 1000 : -1, g = fgwin_timeout(&windows[i]);
            if (f < 0 || (g >= 0 && g < f)) f = g;
            if (f >= 0 && (ms < 0 || f < ms)) ms = f;
        }
    if (ms >= 0) return ms;
    for (int i = 0; i < MAX_WINDOWS; i++)
        if (windows[i].client && windows[i].sharp && (((struct swin *)windows[i].sharp)->state == S_PREPARING || ((struct swin *)windows[i].sharp)->pending >= 0)) return 25;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        int k = windows[i].client ? fgwin_idle_ms(&windows[i]) : -1;
        if (k >= 0 && (t < 0 || k < t)) t = k;
    }
    return t;
}

int sharpen_win_fd(void) { return ep; }

/* the size of the app's buffer buf once imported: 0, or -1 */
int sharpen_win_buf_size(struct window *w, int buf, int *bw, int *bh)
{
    struct swin *sw = w->sharp;
    if (!sw || buf < 0 || buf >= DBUF_MAX || sw->w[buf] <= 0) return -1;
    *bw = sw->w[buf]; *bh = sw->h[buf];
    return 0;
}

/* the app's render-sharpness as RCAS's constant exp2(-stops): off 0 (no sharpening), low 1 stop (0.5), medium 0.2 stops (0.87), high 0 stops (1); SGSR 1 maps it to its own (sh_sgsr_sharpness) */
float sharpen_win_sharpness(const struct window *w)
{
    static const float lvl[5] = { 0.8706f, 0.0f, 0.5f, 0.8706f, 1.0f };
    return lvl[w->sharpl >= 0 && w->sharpl <= 4 ? w->sharpl : 0];
}

/* frame generation (framegen.c) rides this same sharpen instance, output-slot ring and epoll */
struct sharpen *sharpen_win_ready(struct window *w, int a, int b)
{
    struct swin *sw = w->sharp;
    if (!sw || sw->state != S_READY || !sw->s) return NULL;
    if (a < 0 || a >= DBUF_MAX || b < 0 || b >= DBUF_MAX) return NULL;
    if (sw->w[a] <= 0 || sw->w[b] <= 0) return NULL;  /* both imported into s->in[] */
    return sw->s;
}

int sharpen_win_commit_blend(struct window *w, int slot, int fresh, int ow, int oh)
{
    struct swin *sw = w->sharp;
    if (!sw || !sw->s || slot < 0 || slot >= OUT_SLOTS) return -1;
    return attach_slot(w, sw, slot, fresh, ow, oh);  /* a framegen blend never gives an app buffer back: framegen owns their lifetime */
}

/* the window's GLES sharpen instance while the pass is ready (frame generation over filtered pictures), else NULL */
struct sharpen *sharpen_win_sharpen(struct window *w)
{
    struct swin *sw = w->sharp;
    return sw && sw->state == S_READY ? sw->s : NULL;
}

/* output slot `slot` has a new buffer that was never attached: drop the wl_buffer of the old one, so the next attach makes it anew (frame generation keeps
 * fresh slots as blend sources instead of showing them) */
void sharpen_win_slot_unbind(struct window *w, int slot)
{
    struct swin *sw = w->sharp;
    if (sw && slot >= 0 && slot < OUT_SLOTS && sw->wl[slot]) { wl_buffer_destroy(sw->wl[slot]); sw->wl[slot] = NULL; }
}

/* the pass draws a frame that is not shown yet */
int sharpen_win_busy(const struct window *w) { const struct swin *sw = w->sharp; return sw && sw->fence_fd >= 0; }

void sharpen_win_ep_add(int fd) { ep_ctl(EPOLL_CTL_ADD, fd); }
void sharpen_win_ep_del(int fd) { ep_ctl(EPOLL_CTL_DEL, fd); }

/* 1: the buffer was shown through the pass (the app's own goes back at once: the compositor never holds it) */
int sharpen_win_show(struct window *w, int buf)
{
    struct swin *sw = w->sharp;
    if (sw && buf >= 0 && buf < DBUF_MAX) sw->last = buf;
    if (sw && sw->state == S_PREPARING && sw->st_state >= ST_READY && sw->st) {
        int ow, oh, takes = stand_takes(w, sw, buf, &ow, &oh);
        if (takes && sw->st_state == ST_READY && stand_show(sw, buf, sw->keep, ow, oh) == 0) return 1;
        if (sw->st_state == ST_DRAWS) {  /* only the newest frame waits */
            if (sw->st_queued >= 0 && sw->st_queued != buf) give_back(w, sw->st_queued, "replaced while the stand-in draws");
            sw->st_queued = takes ? buf : -1;
            if (takes) return 1;
            if (!sw->st_skip) sw->st_skip = 1;  /* this one is shown as it is, at once */
        }
    }
    if (sw && sw->pending >= 0 && sw->pending != buf) {  /* a newer frame arrived: the waiting one must not be drawn over it later, whichever way the new one is shown (review finding) */
        give_back(w, sw->pending, "replaced by a newer frame");
        sw->pending = -1;
    }
    if (sw && sw->fence_fd >= 0 && buf >= 0 && buf < DBUF_MAX) {  /* a frame is in flight: only the newest one waits, drawn when that one is shown (frames stay in order) */
        if (sw->queued >= 0 && sw->queued != buf) give_back(w, sw->queued, "replaced while the pass runs");
        sw->queued = buf;
        return 1;
    }
    if ((w->filter || fgwin_want(w)) && sw && sw->state == S_NONE && now_ms() >= sw->again_ms && !w->turn && buf >= 0 && buf < DBUF_MAX && sw->kept[buf].valid) {
        int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow, oh;
        window_output_px(w, lw, lh, &ow, &oh);
        /* frame generation needs the pass's GLES instance also where nothing is resampled (the app's own pixels, or the filter off; apklayer patch) */
        if (ow > 0 && oh > 0 && (!sharpen_win_own_pixels(w, sw->kept[buf].w, sw->kept[buf].h, ow, oh) || fgwin_want(w))) prepare_start(w, sw, buf, ow, oh);
    }
    if (w->filter && !fgwin_want(w) && sw && sw->state == S_PREPARING && !sw->p_behind && !w->turn && w->plain_buf >= 0 && buf >= 0 && buf < DBUF_MAX && sw->kept[buf].valid) {
        /* the helper is still starting the pass and the window already shows something: only the newest frame waits (the others go back at once), so the
         * compositor never holds a pile of the app's buffers (the sink wedges at seven acquired). It is drawn through the pass when that is ready. Not with frame
         * generation: its setup takes 0.5 s, up to 5 the first time (NVIDIA, no shader cache yet), and the window must not stand still for it: the app's frames are
         * shown as they are until then. Nor behind an instance being made ahead for another app */
        int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow, oh;
        window_output_px(w, lw, lh, &ow, &oh);
        if (ow > 0 && oh > 0 && !sharpen_win_own_pixels(w, sw->kept[buf].w, sw->kept[buf].h, ow, oh)) {
            if (sw->pending >= 0 && sw->pending != buf) give_back(w, sw->pending, "replaced while the pass starts");
            sw->pending = buf;
            return 1;
        }
    }
    if (!w->filter || !sw || sw->state != S_READY || w->turn || buf < 0 || buf >= DBUF_MAX || sw->w[buf] <= 0) {
        if (w->filter && sw && sw->state == S_READY && !sw->said_skip++)
            fprintf(stderr, "[shell] %s: render filter skipped: %s\n", w->title, w->turn ? "turned window" : "buffer not imported");
        return 0;
    }
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow, oh;
    window_output_px(w, lw, lh, &ow, &oh);
    if (ow <= 0 || oh <= 0 || sharpen_win_own_pixels(w, sw->w[buf], sw->h[buf], ow, oh)) return 0;  /* the window's own pixels: nothing to resample */
    if (fgwin_upscales(w) && sw->w[buf] <= ow && sw->h[buf] <= oh) return 0;  /* frame generation at the game's size, the filter after it on each picture (framegen.c) */
    if (sharpen_gave_up(sw->s, ow, oh) && !(sw->wstarted && sw->wstate != 0)) return 0;  /* no output buffer at this size or over the time budget: shown as it is, no job, no capture */
    int slot = -1, fresh = 0;
    if (sw->pending >= 0 && sw->pending != buf) {  /* a newer frame replaces the waiting one */
        give_back(w, sw->pending, "replaced before it was drawn");
        sw->pending = -1;
    }
    float sh = sharpen_win_sharpness(w);
    sharpen_set_feather(sw->s, w->feather);
    if (w->neural && worker_start(sw) == 0) {  /* the neural pass: off the main thread. The pass itself falls back to SGSR 1 where the network is unavailable. */
        sharpen_set_neural(sw->s, 1);
        if (sw->wstate != 0) {  /* a job is running: only the newest frame waits */
            if (sw->queued >= 0 && sw->queued != buf) give_back(w, sw->queued, "replaced while the pass runs");
            sw->queued = buf;
        } else job_post(sw, buf, 0, ow, oh, sh);
        return 1;
    }
    sharpen_set_neural(sw->s, w->neural);
    static int async = -1;  /* APKLAYER_SHARPEN_ASYNC=0: wait for the GPU on this thread as before (a test knob) */
    if (async < 0) { const char *e = getenv("APKLAYER_SHARPEN_ASYNC"); async = !(e && !strcmp(e, "0")); }
    int fence = -1;
    double pt0 = perf_now();
    int rc = async ? sharpen_render_async(sw->s, buf, ow, oh, sh, &slot, &fresh, &fence) : sharpen_render(sw->s, buf, ow, oh, sh, &slot, &fresh);
    perf_filter(pt0);
    if (rc == -2) { if (sw->pending != buf) sw->pending_ms = now_ms(); sw->pending = buf; return 1; }  /* all output buffers are with the compositor: this frame is drawn at the next release */
    if (rc < 0) {
        sw->fail_n++;
        if (!sw->said_fail++) fprintf(stderr, "[shell] %s: render filter: the pass could not draw %dx%d -> %dx%d (shown as it is)\n", w->title, sw->w[buf], sw->h[buf], ow, oh);
        return 0;
    }
    if (!sw->said_ok++) fprintf(stderr, "[shell] %s: render filter: %dx%d -> %dx%d\n", w->title, sw->w[buf], sw->h[buf], ow, oh);
    sw->ok_n++;
    if (debug_on() && (sw->ok_n + sw->fail_n) % 50 == 0) fprintf(stderr, "[shell] %s: render filter: %d frames filtered, %d shown as they are\n", w->title, sw->ok_n, sw->fail_n);
    if (fence >= 0) {  /* submitted: committed by sharpen_win_poll when the GPU is done, the thread goes back to input and the other windows */
        sw->fence_fd = fence; sw->f_buf = buf; sw->f_slot = slot; sw->f_fresh = fresh; sw->f_ow = ow; sw->f_oh = oh; sw->f_keep = sw->keep; sw->f_dead = 0; sw->f_ms = now_ms();
        ep_ctl(EPOLL_CTL_ADD, fence);
        return 1;
    }
    commit_slot(w, sw, buf, slot, fresh, ow, oh, sw->keep);
    return 1;
}

void sharpen_win_new_frame(struct window *w, int buf) { (void)w; (void)buf; }

/* MSG_PREPARE: an app that uses frame generation starts; its window comes in a second or more */
void sharpen_win_ahead(int what)
{
    if (!dmabuf_mgr) return;
    wake_open();
    sharpen_ahead(dmabuf_have_main_device ? &dmabuf_main_device : NULL, dmabuf_xrgb_mods, dmabuf_xrgb_n, what & 1, what >> 1 & (FEATHER_UP | FEATHER_FG));
}

void sharpen_win_forget(struct window *w, int buf)
{
    struct swin *sw = w->sharp;
    if (!sw || buf < 0 || buf >= DBUF_MAX) return;
    if (sw->pending == buf) sw->pending = -1;
    if (sw->queued == buf) sw->queued = -1;
    if (sw->wstarted && sw->wstate != 0 && sw->jbuf == buf) sw->jdead = 1;  /* its job is in flight: the result is dropped */
    if (sw->fence_fd >= 0 && sw->f_buf == buf) sw->f_dead = 1;
    if (sw->st_queued == buf) sw->st_queued = -1;
    if (sw->st_state == ST_DRAWS && sw->st_buf == buf) sw->st_skip = 2;
    if (sw->st) stand_forget(sw->st, buf);
    pthread_mutex_lock(&sw->km);
    kept_close(&sw->kept[buf]);
    sw->kept[buf].serial++;
    pthread_mutex_unlock(&sw->km);
    if (sw->state == S_READY) { sharpen_forget(sw->s, buf); sw->w[buf] = sw->h[buf] = 0; }
}

void sharpen_win_destroy(struct window *w)
{
    struct swin *sw = w->sharp;
    if (!sw) return;
    w->sharp = NULL;
    stand_over(sw, 0);
    if (sw->state == S_PREPARING) {
        if (__atomic_exchange_n(&sw->thread_done, 2, __ATOMIC_ACQ_REL) == 0) return;  /* not waited for: the other windows would stand still. The helper frees sw */
        kept_close(&sw->sample);
    }
    worker_stop(sw);
    if (sw->fence_fd >= 0) { ep_ctl(EPOLL_CTL_DEL, sw->fence_fd); close(sw->fence_fd); sw->fence_fd = -1; }
    swin_free(sw);
}

#else  /* built without EGL/GBM/GLES */
void sharpen_win_import(struct window *w, int buf, const int32_t *m, const int *fds, int nfds) { (void)w; (void)buf; (void)m; (void)fds; (void)nfds; }
void sharpen_win_poll(void) {}
int sharpen_win_timeout(void) { return -1; }
int sharpen_win_fd(void) { return -1; }
int sharpen_win_show(struct window *w, int buf) { (void)w; (void)buf; return 0; }
void sharpen_win_new_frame(struct window *w, int buf) { (void)w; (void)buf; }
void sharpen_win_ahead(int what) { (void)what; }
void sharpen_win_forget(struct window *w, int buf) { (void)w; (void)buf; }
void sharpen_win_destroy(struct window *w) { (void)w; }
struct sharpen *sharpen_win_ready(struct window *w, int a, int b) { (void)w; (void)a; (void)b; return 0; }
int sharpen_win_buf_size(struct window *w, int buf, int *bw, int *bh) { (void)w; (void)buf; (void)bw; (void)bh; return -1; }
int sharpen_win_commit_blend(struct window *w, int slot, int fresh, int ow, int oh) { (void)w; (void)slot; (void)fresh; (void)ow; (void)oh; return -1; }
struct sharpen *sharpen_win_sharpen(struct window *w) { (void)w; return 0; }
float sharpen_win_sharpness(const struct window *w) { (void)w; return 0; }
void sharpen_win_slot_unbind(struct window *w, int slot) { (void)w; (void)slot; }
void sharpen_win_trim(struct window *w) { (void)w; }
int sharpen_win_busy(const struct window *w) { (void)w; return 0; }
void sharpen_win_ep_add(int fd) { (void)fd; }
void sharpen_win_ep_del(int fd) { (void)fd; }
#endif
