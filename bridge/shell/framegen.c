/* Frame generation (apklayer patch): the present scheduler of the GLES blend pass (sharpen.c's framegen_render). APKLAYER_FRAMEGEN=N inserts N-1
 * interpolated tweens mix(prev, cur, k/N) between the app's frames and paces them onto the compositor's real frame callbacks, so an app that renders
 * below the refresh rate is shown at a multiple of its frame rate. Off by default (N=1 / unset): fgwin_frame returns 0 and the window takes the normal
 * zero-copy / FSR present. N=2..4 is the target multiplier; the multiplier actually used is min(N, floor(refresh / app_fps)) per cycle.
 *
 * GLES only: it rides the sharpen stage (sharpen_win.c), so it engages only on a window whose render filter is ready and whose two latest buffers are
 * imported (sharpen_win_ready); the Vulkan backend declines (framegen_render returns -1). It never attaches an app dmabuf (always an output slot), so the
 * app buffers it still needs (prev + cur) are released on its own schedule, and it never blocks the main thread: each tween is drawn with the async native
 * fence and committed from sharpen_win_poll when the fence signals. It falls straight back to the plain present on every edge: off, not ready, no prev,
 * resize, suspended/turned window, all output slots held (-2), a draw failure (-1), a forgotten buffer, or a hung GPU (the 1 s watchdog). */
#include <string.h>
#include <time.h>
#include <poll.h>
#include <unistd.h>
#include <stdint.h>
#include "shell.h"

#ifdef HAVE_SHARPEN
#include "sharpen.h"

struct fgwin {
    struct window *w;
    struct sharpen *s;        /* the window's sharpen instance (set each cycle from sharpen_win_ready) */
    int n;                    /* target multiplier from the env (2..4) */
    int prev, cur;            /* app-buffer indices retained in s->in[] (-1 = none); never given back until the scheduler is done with them */
    int a, b;                 /* this cycle's blend operands (prev, cur) */
    int m, k;                 /* this cycle's multiplier and the step being presented (k = 1..m; k = m presents cur, t = 1.0) */
    int ow, oh;               /* this cycle's output size (the same-geometry check across cycles) */
    long long last_us;        /* the last frame's arrival (CLOCK_MONOTONIC us) */
    double app_us;            /* EWMA of the app's inter-arrival time */
    int samples;
    struct wl_callback *cb;   /* our own frame callback on the window surface (NULL = idle) */
    int fence_fd;             /* the async tween in flight: its fence (-1 = none) */
    int f_slot, f_fresh;
    long long f_ms;           /* when it was submitted (the hung-GPU watchdog) */
};

static void present_step(struct fgwin *fg);
static void commit_step(struct fgwin *fg);
static void abort_to_plain(struct fgwin *fg, int show_cur);

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* the env multiplier, read once: 0 = off (unset, "1", non-numeric, < 2); else 2..4 */
static int framegen_n(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("APKLAYER_FRAMEGEN");
        int n = e ? atoi(e) : 0;
        v = n < 2 ? 0 : n > 4 ? 4 : n;
    }
    return v;
}

static void give_back_app(struct window *w, int buf)
{
    if (buf >= 0) send_msg(w->client, MSG_DMABUF_RELEASE, (int32_t[]){ w->id, buf }, 2);
}

/* cancel the tween in flight (fence + its still-uncommitted slot) and any armed frame callback; leaves prev/cur alone */
static void cancel_flight(struct fgwin *fg)
{
    if (fg->cb) { wl_callback_destroy(fg->cb); fg->cb = NULL; }
    if (fg->fence_fd >= 0) {
        sharpen_win_ep_del(fg->fence_fd);
        close(fg->fence_fd);
        fg->fence_fd = -1;
        if (fg->s) { sharpen_slot_release(fg->s, fg->f_slot); sharpen_render_done(fg->s); }  /* the slot was never shown; hand it back */
    }
    fg->f_slot = -1;
}

/* the frame callback: the step we committed is on screen. Present the next step, or, when the cycle is done, release the prev buffer and idle. */
static void frame_done(void *data, struct wl_callback *cb, uint32_t ms)
{
    (void)ms;
    struct fgwin *fg = data;
    if (fg->cb == cb) fg->cb = NULL;
    wl_callback_destroy(cb);
    if (fg->k >= fg->m) {                                   /* cur was shown: the cycle is complete */
        if (fg->prev >= 0) { give_back_app(fg->w, fg->prev); fg->prev = -1; }  /* prev is no longer blended; the app may draw into it again */
        return;
    }
    fg->k++;
    present_step(fg);                                       /* the next tween, drawn async, committed when its fence signals (sharpen_win_poll) */
}
static const struct wl_callback_listener frame_listener = { frame_done };

/* give up this cycle and show cur through the plain path (output slots exhausted or a draw failure); the next app frame re-engages */
static void abort_to_plain(struct fgwin *fg, int show_cur)
{
    struct window *w = fg->w;
    cancel_flight(fg);
    if (fg->prev >= 0) { give_back_app(w, fg->prev); fg->prev = -1; }
    int cur = fg->cur;
    fg->cur = -1;
    if (show_cur && cur >= 0 && w->configured) {
        static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
        window_dmabuf_attach(w, cur, whole);                /* the compositor releases it on its own: our retention of it ends here */
    }
}

/* commit the tween now drawn in fg->f_slot and arm the frame callback that paces the next step */
static void commit_step(struct fgwin *fg)
{
    struct window *w = fg->w;
    fg->cb = wl_surface_frame(w->surface);                  /* requested before the commit so it reports when this step is shown */
    wl_callback_add_listener(fg->cb, &frame_listener, fg);
    if (sharpen_win_commit_blend(w, fg->f_slot, fg->f_fresh, fg->ow, fg->oh) < 0) {  /* the slot lost its dmabuf */
        wl_callback_destroy(fg->cb); fg->cb = NULL;
        abort_to_plain(fg, 1);
    }
}

static void present_step(struct fgwin *fg)
{
    struct window *w = fg->w;
    struct sharpen *s = sharpen_win_ready(w, fg->a, fg->b);
    if (!s) { abort_to_plain(fg, 1); return; }
    fg->s = s;
    float t = (float)fg->k / (float)fg->m;
    int slot = -1, fresh = 0, fence = -1;
    int rc = framegen_render_async(s, fg->a, fg->b, t, fg->ow, fg->oh, &slot, &fresh, &fence);
    if (rc != 0) { abort_to_plain(fg, 1); return; }         /* -2 all slots held, or -1 a draw failure: give up this cycle */
    fg->f_slot = slot; fg->f_fresh = fresh; fg->f_ms = now_ms();
    if (fence >= 0) { fg->fence_fd = fence; sharpen_win_ep_add(fence); }  /* committed by framegen_poll when it signals */
    else commit_step(fg);                                   /* already drawn */
}

/* 0.85 old + 0.15 new EWMA of the inter-arrival; a gap over a second (paused) restarts it */
static void track(struct fgwin *fg, long long now)
{
    if (fg->last_us) {
        long long d = now - fg->last_us;
        if (d > 0 && d < 1000000) {
            fg->app_us = fg->app_us <= 0 ? (double)d : 0.85 * fg->app_us + 0.15 * (double)d;
            if (fg->samples < 1000000) fg->samples++;
        } else { fg->app_us = 0; fg->samples = 0; }
    }
    fg->last_us = now;
}

/* min(N, floor(refresh / app_fps)); 1 (no interpolation) until a few samples are in */
static int cycle_mult(struct fgwin *fg)
{
    int mhz = window_refresh_mhz(fg->w);
    if (mhz <= 0) mhz = 60000;
    long long host_us = 1000000000LL / mhz;
    if (fg->samples < 3 || fg->app_us <= 0 || host_us <= 0) return 1;
    int fit = (int)(fg->app_us / (double)host_us + 0.1);    /* a small margin so a steady 2.0x does not flap to 1 on jitter */
    if (fit < 1) fit = 1;
    return fit < fg->n ? fit : fg->n;
}

/* window_dmabuf_show calls this first: 1 = framegen owns this frame (the caller presents nothing more), 0 = fall back to the plain present. */
int fgwin_frame(struct window *w, int buf)
{
    int n = framegen_n();
    if (n < 2) return 0;                                    /* off: never allocate, never engage */
    struct fgwin *fg = w->fg;
    if (!fg) {
        fg = w->fg = calloc(1, sizeof *fg);
        if (!fg) return 0;
        fg->w = w; fg->n = n; fg->prev = fg->cur = -1; fg->fence_fd = -1; fg->f_slot = -1;
    }

    /* engage only on a ready GLES render filter with cur imported, a window that is shown and upright */
    struct sharpen *s = sharpen_win_ready(w, buf, buf);
    if (!s || w->turn || (w->suspended && !w->activated) || buf < 0 || buf >= DBUF_MAX) {
        cancel_flight(fg);
        if (fg->prev >= 0 && fg->prev != buf) give_back_app(w, fg->prev);
        if (fg->cur >= 0 && fg->cur != buf) give_back_app(w, fg->cur);
        fg->prev = fg->cur = -1;
        return 0;                                           /* the plain path shows buf */
    }
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow = 0, oh = 0;
    window_output_px(w, lw, lh, &ow, &oh);
    if (ow <= 0 || oh <= 0) {
        cancel_flight(fg);
        if (fg->prev >= 0 && fg->prev != buf) give_back_app(w, fg->prev);
        if (fg->cur >= 0 && fg->cur != buf) give_back_app(w, fg->cur);
        fg->prev = fg->cur = -1;
        return 0;
    }

    /* finish the previous cycle: cancel any step still in flight and drop its prev (the next app frame has arrived) */
    if (fg->cb || fg->fence_fd >= 0) {
        cancel_flight(fg);
        if (fg->prev >= 0) { give_back_app(w, fg->prev); fg->prev = -1; }
    }

    track(fg, mono_us());

    /* fg->cur is the last presented buffer, still retained: it is this cycle's prev when the geometry held and it is imported */
    int usable = fg->cur >= 0 && fg->cur != buf && fg->ow == ow && fg->oh == oh && sharpen_win_ready(w, fg->cur, buf);
    int prev = usable ? fg->cur : buf;
    int m = usable ? cycle_mult(fg) : 1;
    if (!usable && fg->cur >= 0 && fg->cur != buf) give_back_app(w, fg->cur);  /* the retained last frame is not reused (resize / dropped import): release it, never leak it */

    fg->s = s;
    fg->prev = prev != buf ? prev : -1;                     /* -1 when prev == cur (first owned frame): nothing extra to release */
    fg->cur = buf;                                          /* retained: framegen owns it now, the plain path will not give it back */
    fg->a = prev; fg->b = buf;
    fg->m = m; fg->k = 1; fg->ow = ow; fg->oh = oh;
    present_step(fg);                                       /* k = 1: the first tween (or cur when m = 1), drawn async */
    return 1;
}

/* an app buffer the shell dropped (resize / rejected modifier): the caller releases it, so only clear our retention and abort a cycle that used it */
void fgwin_forget(struct window *w, int buf)
{
    struct fgwin *fg = w->fg;
    if (!fg || buf < 0) return;
    if (fg->prev == buf || fg->cur == buf) cancel_flight(fg);
    if (fg->prev == buf) fg->prev = -1;
    if (fg->cur == buf) fg->cur = -1;
}

/* sharpen_win_poll (main loop): the tween in flight is drawn (fence signalled) or the GPU hung for a second: commit it and the frame callback paces on */
void fgwin_poll(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg || fg->fence_fd < 0) return;
    struct pollfd pf = { fg->fence_fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) > 0 || now_ms() - fg->f_ms > 1000) {
        sharpen_win_ep_del(fg->fence_fd);
        close(fg->fence_fd);
        fg->fence_fd = -1;
        if (fg->s) sharpen_render_done(fg->s);
        commit_step(fg);
    }
}

int fgwin_busy(struct window *w) { return w->fg && w->fg->fence_fd >= 0; }

void fgwin_destroy(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg) return;
    cancel_flight(fg);                                      /* release the uncommitted slot before the sharpen instance is closed */
    free(fg);
    w->fg = NULL;
}

#else  /* built without EGL/GBM/GLES: no frame generation */
int fgwin_frame(struct window *w, int buf) { (void)w; (void)buf; return 0; }
void fgwin_forget(struct window *w, int buf) { (void)w; (void)buf; }
void fgwin_poll(struct window *w) { (void)w; }
int fgwin_busy(struct window *w) { (void)w; return 0; }
void fgwin_destroy(struct window *w) { (void)w; }
#endif
