/* Frame generation (apklayer patch): the present scheduler of the GLES blend pass (sharpen.c's framegen_render). With a multiplier N (2..4; the per-app
 * setting or APKLAYER_FRAMEGEN) every refresh of the window shows mix(prev, cur, t), t being where that refresh's display time falls between the arrival of
 * cur and one app frame later. The motion is spaced by time, not by a step count: a 30 fps app on 180 Hz gets six evenly spaced pictures, 50 fps on 180 Hz
 * (3.6 refreshes a frame) as well, and nothing is held for a leftover refresh or cut off when the next frame comes early (the stutter of the first,
 * step-count scheduler: 30 fps x4 on 180 Hz showed 1, 1, 1, 3 refreshes). Cost: one app frame of latency, as with every interpolating generator.
 *
 * N is a floor on the multiplier, met with even spacing: a new picture every `stride` refreshes, stride = floor(refreshes per app frame / N + 0.1), at least
 * 1, counted on the refresh grid. 30 fps on 180 Hz: x4 shows 6 pictures a frame (every refresh), x3 3 (every 2nd), x2 2 (every 3rd); an exact x4 (120 of
 * 180 Hz: 1, 2, 1, 2 refreshes) would judder. Refreshes between new pictures re-commit the one on screen (a damage-only commit, no draw), which keeps the
 * compositor's frame callback coming.
 *
 * A frame that comes a little late must not hold the picture for a refresh (and then jump): the timeline runs a margin L behind the arrivals (4 x the
 * measured arrival jitter + 1 ms, at most one refresh), and while the newest frame is not due yet the pair before it (pp, p) goes on. So three app
 * buffers are held at most. Simulated against the first scheduler (30 fps x4 on 180 Hz, +-1.5 ms arrival jitter): picture interval sd 1.59 -> 0.00 ms,
 * longest 33.3 -> 5.6 ms, for ~2 ms more latency.
 *
 * Clocks (us, CLOCK_MONOTONIC): the refresh grid is locked to the compositor's frame callbacks (a skipped refresh is recognised; an error moves the grid by
 * an eighth), cur's arrival is smoothed onto the app's median frame interval (an error moves it by a quarter), so jitter in either barely moves t.
 *
 * GLES only: it rides the sharpen stage (sharpen_win.c), on a window whose render filter is ready and whose buffers are imported (sharpen_win_ready); the
 * Vulkan backend declines (framegen_render returns -1). The blend reads the app buffers directly: the FSR / neural filter does not run while it is on.
 * It never attaches an app dmabuf (always an output slot) and never waits on the GPU in the normal path: each picture is drawn with the async native fence
 * and committed from fgwin_poll when the fence signals; app buffers it no longer blends go back once the draw that read them is done. It falls back to the
 * plain present on every edge: off, not ready, resize, suspended/turned window, all output slots held (-2), a draw failure (-1, off everywhere), a
 * forgotten buffer, or no frame callback for a second (the watchdog). Pacing statistics go to shell.log every 10 s (APKLAYER_FRAMEGEN_DEBUG=0: none). */
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <poll.h>
#include <unistd.h>
#include <stdint.h>
#include "shell.h"

#ifdef HAVE_SHARPEN
#include "sharpen.h"

#define FG_WIN 9              /* median window of app inter-arrival samples (odd) */
#define FG_MIN_SAMPLES 3      /* before that: cur is shown as it is */
#define FG_SLOT_MISS_MAX 3    /* consecutive all-slots-held draws before the window gives up for good */
#define FG_CYCLE_MS 1000      /* no frame callback for this long: back to the plain present */
#define FG_DRAIN_MS 50        /* a cancelled draw: wait at most this for the GPU before its app buffers go back */

static int fg_global_off;     /* a draw failure anywhere stops framegen for every window (main thread only) */

struct fgwin {
    struct window *w;
    struct sharpen *s;        /* the window's sharpen instance (sharpen_win_ready) */
    int n;                    /* the multiplier floor (2..4) */
    int pp, prev, cur;        /* app buffers retained for the blend, oldest first (-1 none) */
    int rel[DBUF_MAX], nrel;  /* app buffers to give back once the draw in flight is done (it may still read them) */
    int ow, oh;
    long long last_us;        /* the app's clock: raw arrival of the last frame */
    long long ia[FG_WIN];
    int ia_n, ia_head;
    double app_us;            /* median inter-arrival */
    double arr_us;            /* smoothed arrival of cur */
    double jit_us;            /* mean |arrival - prediction| (the margin) */
    double vs_us;             /* the display's clock: a refresh on the grid (0 = unknown) */
    long long vs_n;           /* its number, counted from the grid's start (the stride phase) */
    int shown_a, shown_b, shown; double shown_t;  /* the committed picture (shown = 0: none of ours) */
    int f_a, f_b; double f_t;                     /* the draw in flight */
    struct wl_callback *cb;   /* our frame callback (NULL = idle) */
    int fence_fd, f_slot, f_fresh;
    long long f_ms, cycle_ms; /* draw submitted / last step (the watchdog; 0 = idle) */
    int dead, slot_misses;
    long long st_t0, st_last; /* statistics (APKLAYER_FRAMEGEN_DEBUG) */
    long st_app, st_draw, st_repeat;
    double st_sum, st_sum2, st_max;
};

/* the pacing statistics: on unless APKLAYER_FRAMEGEN_DEBUG=0 (one shell.log line every 10 s while frame generation runs) */
static int fg_debug(void)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_DEBUG"); v = !(e && !strcmp(e, "0")); }
    return v;
}

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* the env multiplier, read once: 0 = not set (unset, "1", non-numeric, < 2); else 2..4 */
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

static double period_us(struct fgwin *fg)
{
    int mhz = window_refresh_mhz(fg->w);
    return 1e9 / (mhz > 0 ? mhz : 60000);
}

static void give_back_app(struct window *w, int buf)
{
    if (buf >= 0) send_msg(w->client, MSG_DMABUF_RELEASE, (int32_t[]){ w->id, buf }, 2);
}

static void flush_rel(struct fgwin *fg)
{
    for (int i = 0; i < fg->nrel; i++) give_back_app(fg->w, fg->rel[i]);
    fg->nrel = 0;
}

/* an app buffer leaves the blend: back to the app now, or after the draw in flight (which may read it) */
static void drop_app(struct fgwin *fg, int buf)
{
    if (buf < 0) return;
    if (fg->fence_fd >= 0 && fg->nrel < DBUF_MAX) fg->rel[fg->nrel++] = buf;
    else give_back_app(fg->w, buf);
}

/* cancel the draw in flight (its slot was never shown: back to the ring) and the frame callback; queued app buffers go back after a bounded GPU wait */
static void cancel_flight(struct fgwin *fg)
{
    if (fg->cb) { wl_callback_destroy(fg->cb); fg->cb = NULL; }
    if (fg->fence_fd >= 0) {
        struct pollfd pf = { fg->fence_fd, POLLIN, 0 };
        (void)poll(&pf, 1, FG_DRAIN_MS);  /* rare (resize, shutdown, a fault): the app must not draw into a buffer the GPU still reads */
        sharpen_win_ep_del(fg->fence_fd);
        close(fg->fence_fd);
        fg->fence_fd = -1;
        if (fg->s) { sharpen_slot_release(fg->s, fg->f_slot); sharpen_render_done(fg->s); }
    }
    flush_rel(fg);
    fg->f_slot = -1;
    fg->cycle_ms = 0;
}

/* back to the plain present: show cur as it is (the compositor releases it), give prev back; the next app frame engages again */
static void abort_to_plain(struct fgwin *fg, int show_cur)
{
    struct window *w = fg->w;
    cancel_flight(fg);
    if (fg->pp >= 0) { give_back_app(w, fg->pp); fg->pp = -1; }
    if (fg->prev >= 0) { give_back_app(w, fg->prev); fg->prev = -1; }
    int cur = fg->cur;
    fg->cur = -1;
    fg->shown = 0;
    if (cur >= 0) {
        if (show_cur && w->configured) {
            static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
            window_dmabuf_attach(w, cur, whole);
        } else give_back_app(w, cur);
    }
}

static void latch_off(struct fgwin *fg, int global)
{
    abort_to_plain(fg, 1);
    fg->dead = 1;
    if (global) fg_global_off = 1;
    fprintf(stderr, "[shell] %s: frame generation off%s\n", fg->w->title, global ? " (a draw failed: every window)" : "");
}

/* the time between new pictures on screen (repeats excluded), logged every 10 s */
static void stats_picture(struct fgwin *fg, long long now)
{
    if (!fg_debug()) return;
    fg->st_draw++;
    if (fg->st_last) {
        double d = (double)(now - fg->st_last) / 1000.0;
        fg->st_sum += d; fg->st_sum2 += d * d;
        if (d > fg->st_max) fg->st_max = d;
    }
    fg->st_last = now;
    if (!fg->st_t0) fg->st_t0 = now;
    if (now - fg->st_t0 < 10000000) return;
    double secs = (double)(now - fg->st_t0) / 1e6, n = fg->st_draw > 1 ? fg->st_draw - 1 : 1, avg = fg->st_sum / n;
    double sd = sqrt(fmax(0, fg->st_sum2 / n - avg * avg));
    fprintf(stderr, "[shell] %s: framegen: app %.1f fps (median %.2f ms), %.1f pictures/s, %ld repeats, picture interval avg %.2f ms sd %.2f max %.2f, refresh %.2f ms, x%d\n",
            fg->w->title, fg->st_app / secs, fg->app_us / 1000.0, fg->st_draw / secs, fg->st_repeat, avg, sd, fg->st_max, period_us(fg) / 1000.0, fg->n);
    fg->st_t0 = now; fg->st_app = fg->st_draw = fg->st_repeat = 0; fg->st_sum = fg->st_sum2 = fg->st_max = 0;
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t ms);
static const struct wl_callback_listener frame_listener = { frame_done };

static void arm(struct fgwin *fg)
{
    fg->cb = wl_surface_frame(fg->w->surface);
    wl_callback_add_listener(fg->cb, &frame_listener, fg);
}

/* the drawn picture goes on screen at the next refresh; the app buffers queued behind its draw go back */
static void commit_step(struct fgwin *fg)
{
    arm(fg);
    if (sharpen_win_commit_blend(fg->w, fg->f_slot, fg->f_fresh, fg->ow, fg->oh) < 0) {  /* the slot lost its dmabuf: latch this window off */
        wl_callback_destroy(fg->cb); fg->cb = NULL;
        latch_off(fg, 0);
        return;
    }
    fg->f_slot = -1;
    flush_rel(fg);
    fg->shown = 1; fg->shown_a = fg->f_a; fg->shown_b = fg->f_b; fg->shown_t = fg->f_t;
    stats_picture(fg, mono_us());
}

/* the display time of a commit made now: the next refresh on the grid (1 ms margin for the draw), and its number */
static double next_display(struct fgwin *fg, long long now, long long *idx)
{
    double per = period_us(fg);
    if (fg->vs_us <= 0) { *idx = 0; return (double)now + per; }
    double k = ceil(((double)now + 1000.0 - fg->vs_us) / per);
    if (k < 1) k = 1;
    *idx = fg->vs_n + (long long)k;
    return fg->vs_us + k * per;
}

/* the picture for the next refresh: draw a new blend, re-commit the one on screen, or (cur on screen, nothing newer) go idle */
static void step(struct fgwin *fg, long long now)
{
    struct window *w = fg->w;
    if (fg->cur < 0) { fg->cycle_ms = 0; return; }
    int a = fg->cur, b = fg->cur;
    double t = 1.0, per = period_us(fg);
    long long idx = 0;
    double disp = next_display(fg, now, &idx);
    int stride = 1;
    if (fg->prev >= 0 && fg->ia_n >= FG_MIN_SAMPLES && fg->app_us > 0) {
        double margin = fmin(per, fmax(500.0, 4.0 * fg->jit_us + 1000.0));
        double u = (disp - margin - fg->arr_us) / fg->app_us;  /* where the refresh falls: 0..1 between prev and cur, < 0 still between pp and prev */
        if (u >= 0) { a = fg->prev; t = fmin(1.0, u); }
        else { a = fg->pp >= 0 ? fg->pp : fg->prev; b = fg->prev; t = fmax(0.0, 1.0 + u); }
        stride = (int)floor(fg->app_us / per / fg->n + 0.1);  /* refreshes per new picture (the tolerance: a median of 33.2 ms is still 6 refreshes) */
        if (stride < 1) stride = 1;
        if (u >= 0 && fg->pp >= 0) { drop_app(fg, fg->pp); fg->pp = -1; }  /* the timeline has passed pp */
    }
    if (t >= 1.0) a = b;                                   /* one picture alone: no blend */
    else if (t <= 0.0) { b = a; t = 1.0; }
    fg->cycle_ms = now_ms();
    if (fg->shown && ((fg->shown_a == a && fg->shown_b == b && fabs(fg->shown_t - t) < 1e-4) || (stride > 1 && idx % stride != 0))) {
        if (a == b && b == fg->cur && fg->shown_a == a && fg->shown_b == b) {  /* cur is on screen: idle until the next app frame */
            fg->cycle_ms = 0;
            return;
        }
        arm(fg);                                           /* the same picture this refresh: keep the callback coming without a draw */
        surface_damage(w->surface, 0, 0, 1, 1);
        wl_surface_commit(w->surface);
        if (fg_debug()) fg->st_repeat++;
        return;
    }
    struct sharpen *s = sharpen_win_ready(w, a, b);
    if (!s) { abort_to_plain(fg, 1); return; }
    fg->s = s;
    int slot = -1, fresh = 0, fence = -1;
    int rc = framegen_render_async(s, a, b, a == b ? 1.0f : (float)t, fg->ow, fg->oh, &slot, &fresh, &fence);
    if (rc != 0) {
        if (rc == -2) {
            if (++fg->slot_misses >= FG_SLOT_MISS_MAX) latch_off(fg, 0);
            else abort_to_plain(fg, 1);
        } else latch_off(fg, 1);
        return;
    }
    fg->slot_misses = 0;
    fg->f_slot = slot; fg->f_fresh = fresh; fg->f_ms = now_ms(); fg->f_a = a; fg->f_b = b; fg->f_t = t;
    if (fence >= 0) { fg->fence_fd = fence; sharpen_win_ep_add(fence); }
    else commit_step(fg);
}

/* a refresh: lock the grid onto it, then the next picture */
static void frame_done(void *data, struct wl_callback *cb, uint32_t ms)
{
    (void)ms;
    struct fgwin *fg = data;
    if (fg->cb == cb) fg->cb = NULL;
    wl_callback_destroy(cb);
    if (fg->dead) return;
    long long now = mono_us();
    double per = period_us(fg);
    if (fg->vs_us > 0) {
        double k = floor(((double)now - fg->vs_us) / per + 0.5);  /* refreshes since the last grid point (more than one when one was skipped) */
        double err = (double)now - (fg->vs_us + k * per);
        if (k >= 1 && fabs(err) < per / 3) { fg->vs_us += k * per + err / 8; fg->vs_n += (long long)k; }
        else { fg->vs_us = (double)now; fg->vs_n = 0; }
    } else { fg->vs_us = (double)now; fg->vs_n = 0; }
    if (fg->fence_fd >= 0) return;                        /* a draw is still in flight: its commit arms the next callback */
    step(fg, now);
}

static int cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}

/* the app's clock: median inter-arrival over the ring, and cur's arrival smoothed onto it (a gap over half a second restarts both) */
static void track(struct fgwin *fg, long long now)
{
    if (fg->last_us) {
        long long d = now - fg->last_us;
        if (d > 0 && d < 500000) {
            fg->ia[fg->ia_head] = d;
            fg->ia_head = (fg->ia_head + 1) % FG_WIN;
            if (fg->ia_n < FG_WIN) fg->ia_n++;
            long long tmp[FG_WIN];
            memcpy(tmp, fg->ia, sizeof(long long) * (size_t)fg->ia_n);
            qsort(tmp, (size_t)fg->ia_n, sizeof(long long), cmp_ll);
            fg->app_us = (double)tmp[fg->ia_n / 2];
        } else { fg->ia_n = 0; fg->ia_head = 0; fg->app_us = 0; }
    }
    fg->last_us = now;
    double pred = fg->arr_us + fg->app_us, err = (double)now - pred;
    if (fg->app_us > 0 && fg->arr_us > 0 && fabs(err) < fg->app_us / 2) { fg->arr_us = pred + err / 4; fg->jit_us = 0.9 * fg->jit_us + 0.1 * fabs(err); }
    else fg->arr_us = (double)now;
    if (fg->arr_us > (double)now) fg->arr_us = (double)now;  /* never after the real arrival */
}

/* drop every retained buffer and the flight (the plain path shows buf, which is not ours) */
static void release_all(struct fgwin *fg, int buf)
{
    cancel_flight(fg);
    if (fg->pp >= 0 && fg->pp != buf) give_back_app(fg->w, fg->pp);
    if (fg->prev >= 0 && fg->prev != buf) give_back_app(fg->w, fg->prev);
    if (fg->cur >= 0 && fg->cur != buf) give_back_app(fg->w, fg->cur);
    fg->pp = fg->prev = fg->cur = -1;
    fg->shown = 0;
}

/* window_dmabuf_show calls this first: 1 = framegen owns this frame (the caller presents nothing more), 0 = the plain present */
int fgwin_frame(struct window *w, int buf)
{
    int n = framegen_n();
    if (n < 2) n = w->framegen;                             /* the per-app setting (DMABUF_FRAME flags bits 14-16) */
    if (n < 2) return 0;
    if (n > 4) n = 4;
    struct fgwin *fg = w->fg;
    if (fg_global_off || (fg && fg->dead)) {
        if (fg) release_all(fg, buf);
        return 0;
    }
    if (!fg) {
        fg = w->fg = calloc(1, sizeof *fg);
        if (!fg) return 0;
        fg->w = w; fg->pp = fg->prev = fg->cur = -1; fg->fence_fd = -1; fg->f_slot = -1;
        fprintf(stderr, "[shell] %s: frame generation on (at least x%d, evenly paced)\n", w->title, n);
    }
    fg->n = n;

    struct sharpen *s = sharpen_win_ready(w, buf, buf);
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow = 0, oh = 0;
    if (s) window_output_px(w, lw, lh, &ow, &oh);
    if (!s || w->turn || (w->suspended && !w->activated) || buf < 0 || buf >= DBUF_MAX || ow <= 0 || oh <= 0) {
        release_all(fg, buf);
        return 0;                                           /* the plain path shows buf */
    }
    if (ow != fg->ow || oh != fg->oh) { release_all(fg, buf); fg->ow = ow; fg->oh = oh; }  /* a new size: no blend across it */
    fg->s = s;
    long long now = mono_us();
    track(fg, now);
    if (fg_debug()) fg->st_app++;

    /* shift the three: pp leaves the blend (after the draw in flight, which may read it), prev becomes pp, cur becomes prev */
    if (fg->pp >= 0 && fg->pp != buf) drop_app(fg, fg->pp);
    fg->pp = -1;
    if (fg->cur >= 0 && fg->cur != buf && sharpen_win_ready(w, fg->cur, buf)) {
        if (fg->prev >= 0 && fg->prev != buf) fg->pp = fg->prev;
        fg->prev = fg->cur;
    } else {
        if (fg->prev >= 0 && fg->prev != buf) drop_app(fg, fg->prev);
        if (fg->cur >= 0 && fg->cur != buf) drop_app(fg, fg->cur);
        fg->prev = -1;
    }
    fg->cur = buf;
    if (!fg->cb && fg->fence_fd < 0) step(fg, now);        /* idle: start now; otherwise the next refresh takes the new pair */
    return 1;
}

/* an app buffer the shell dropped (resize / rejected modifier): the caller releases it, so only clear our retention */
void fgwin_forget(struct window *w, int buf)
{
    struct fgwin *fg = w->fg;
    if (!fg || buf < 0) return;
    if (fg->fence_fd >= 0 && (fg->f_a == buf || fg->f_b == buf)) cancel_flight(fg);
    if (fg->pp == buf || fg->prev == buf || fg->cur == buf) fg->shown = 0;
    for (int i = 0; i < fg->nrel; i++) if (fg->rel[i] == buf) fg->rel[i--] = fg->rel[--fg->nrel];
    if (fg->pp == buf) fg->pp = -1;
    if (fg->prev == buf) fg->prev = -1;
    if (fg->cur == buf) fg->cur = -1;
}

/* main loop: commit the draw whose fence signalled (or after a hung GPU second); the watchdog */
void fgwin_poll(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg) return;
    if (fg->cycle_ms && now_ms() - fg->cycle_ms > FG_CYCLE_MS) { abort_to_plain(fg, 1); return; }  /* no callback for a second (occluded): plain until the next frame */
    if (fg->fence_fd < 0) return;
    struct pollfd pf = { fg->fence_fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) > 0 || now_ms() - fg->f_ms > 1000) {
        sharpen_win_ep_del(fg->fence_fd);
        close(fg->fence_fd);
        fg->fence_fd = -1;
        if (fg->s) sharpen_render_done(fg->s);
        if (fg->cb) { wl_callback_destroy(fg->cb); fg->cb = NULL; }
        commit_step(fg);
    }
}

int fgwin_busy(struct window *w) { return w->fg && (w->fg->fence_fd >= 0 || w->fg->cycle_ms != 0); }

void fgwin_destroy(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg) return;
    cancel_flight(fg);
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
