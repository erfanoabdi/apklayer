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
#include <stdlib.h>
#include <time.h>
#include <poll.h>
#include <unistd.h>
#include <stdint.h>
#include "shell.h"

#ifdef HAVE_SHARPEN
#include "sharpen.h"

/* anti-jitter: an odd median window of inter-arrival samples, the minimum before a multiplier is chosen, and the hysteresis half-band (in refresh periods) */
#define FG_WIN 11
#define FG_MIN_SAMPLES 5
#define FG_HYST 0.20
/* the jitter detector: mute interpolation above FG_JIT_HI for FG_JIT_RUN steps, retry after FG_UNMUTE cycles, latch off after FG_MUTE_MAX mute episodes without recovery */
#define FG_JIT_HI 0.35
#define FG_JIT_LO 0.15
#define FG_JIT_RUN 4
#define FG_UNMUTE 60
#define FG_MUTE_MAX 10
/* blast radius: give up a window after this many consecutive all-slots-held cycles, and the per-cycle wedge watchdog (ms) */
#define FG_SLOT_MISS_MAX 3
#define FG_CYCLE_MS 1000

static int fg_global_off;     /* a draw failure anywhere kills framegen for every window (main thread only, no atomics) */

struct fgwin {
    struct window *w;
    struct sharpen *s;        /* the window's sharpen instance (set each cycle from sharpen_win_ready) */
    int n;                    /* target multiplier from the env (2..4) */
    int prev, cur;            /* app-buffer indices retained in s->in[] (-1 = none); never given back until the scheduler is done with them */
    int a, b;                 /* this cycle's blend operands (prev, cur) */
    int m, k;                 /* this cycle's multiplier and the step being presented (k = 1..m; k = m presents cur, t = 1.0) */
    int ow, oh;               /* this cycle's output size (the same-geometry check across cycles) */
    long long last_us;        /* the last frame's arrival (CLOCK_MONOTONIC us) */
    double app_us;            /* the MEDIAN of the app's inter-arrival over the ring (robust to a single late/early frame) */
    long long ia[FG_WIN];     /* ring of inter-arrival samples */
    int ia_n, ia_head;
    int m_cur;                /* the sticky adopted multiplier (0 = undecided); hysteresis keeps it from flapping on jitter */
    double jit;               /* EWMA of |tween-step spacing - refresh period| / period (a fraction of a period) */
    int jit_run;              /* consecutive noisy tween steps */
    int muted;                /* pacing too noisy: force m = 1 (cur on time, no tweens); reversible */
    int mute_cyc;             /* cycles spent muted, before a retry */
    int mute_hits;            /* times muted without a clean recovery (chronic noise latches off) */
    long long step_ms;        /* when the last tween step was shown (0 = cycle start; the jitter sampler) */
    int dead;                 /* sticky per-window latch: framegen gave up on this window for good */
    int slot_misses;          /* consecutive cycles that found every output slot held (-2) */
    long long cycle_ms;       /* now_ms when the active cycle began (0 = idle); the wedge watchdog */
    struct wl_callback *cb;   /* our own frame callback on the window surface (NULL = idle) */
    int fence_fd;             /* the async tween in flight: its fence (-1 = none) */
    int f_slot, f_fresh;
    long long f_ms;           /* when it was submitted (the hung-GPU watchdog) */
};

static void present_step(struct fgwin *fg);
static void commit_step(struct fgwin *fg);
static void abort_to_plain(struct fgwin *fg, int show_cur);
static void latch_off(struct fgwin *fg, int global);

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
    fg->cycle_ms = 0;                                       /* the cycle is torn down: the wedge watchdog disarms */
}

/* the frame callback: the step we committed is on screen. Present the next step, or, when the cycle is done, release the prev buffer and idle. */
static void frame_done(void *data, struct wl_callback *cb, uint32_t ms)
{
    (void)ms;
    struct fgwin *fg = data;
    if (fg->cb == cb) fg->cb = NULL;
    wl_callback_destroy(cb);
    if (fg->dead) return;

    /* jitter detector (anti-jitter): only within an interpolating cycle, where consecutive steps are meant to be one refresh period apart */
    long long nowm = now_ms();
    if (fg->m > 1 && fg->step_ms) {
        int mhz = window_refresh_mhz(fg->w);
        if (mhz <= 0) mhz = 60000;
        double period = 1000000.0 / (double)mhz;            /* the refresh period in ms (mhz is refresh x 1000) */
        double dev = (double)(nowm - fg->step_ms) - period;
        if (dev < 0) dev = -dev;
        double f = period > 0 ? dev / period : 0;
        fg->jit = fg->jit <= 0 ? f : 0.8 * fg->jit + 0.2 * f;
        if (fg->jit > FG_JIT_HI) {
            if (++fg->jit_run >= FG_JIT_RUN && !fg->muted) {    /* sustained noise: mute (m = 1), count the episode, latch off if chronic */
                fg->muted = 1; fg->mute_cyc = 0;
                if (++fg->mute_hits >= FG_MUTE_MAX) { latch_off(fg, 0); return; }
            }
        } else {
            fg->jit_run = 0;
            if (fg->jit < FG_JIT_LO) fg->mute_hits = 0;      /* a clean stretch forgives earlier mute episodes */
        }
    }
    fg->step_ms = nowm;

    if (fg->k >= fg->m) {                                   /* cur was shown: the cycle is complete */
        fg->cycle_ms = 0;                                   /* the wedge watchdog disarms */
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

/* the permanent latch (blast radius): show cur once through the plain path, give back the app buffers, and never re-engage this window again.
 * global = 1 also stops framegen for every other window (a GPU-pipeline fault is not window-specific). One blip, never a repeating glitch or a wedge. */
static void latch_off(struct fgwin *fg, int global)
{
    abort_to_plain(fg, 1);                                  /* reuses the tested give-back + plain-present path (clears the flight and cycle_ms) */
    fg->dead = 1;
    if (global) fg_global_off = 1;
}

/* commit the tween now drawn in fg->f_slot and arm the frame callback that paces the next step */
static void commit_step(struct fgwin *fg)
{
    struct window *w = fg->w;
    fg->cb = wl_surface_frame(w->surface);                  /* requested before the commit so it reports when this step is shown */
    wl_callback_add_listener(fg->cb, &frame_listener, fg);
    if (sharpen_win_commit_blend(w, fg->f_slot, fg->f_fresh, fg->ow, fg->oh) < 0) {  /* the slot lost its dmabuf: a real fault, latch this window off for good */
        wl_callback_destroy(fg->cb); fg->cb = NULL;
        latch_off(fg, 0);
    }
}

static void present_step(struct fgwin *fg)
{
    struct window *w = fg->w;
    struct sharpen *s = sharpen_win_ready(w, fg->a, fg->b);
    if (!s) { abort_to_plain(fg, 1); return; }
    fg->s = s;
    float t = (float)fg->k / (float)fg->m;                  /* linear tween: evenly-displayed in-between frames want linear position (easing adds judder); k = m gives t = 1 (cur) */
    int slot = -1, fresh = 0, fence = -1;
    int rc = framegen_render_async(s, fg->a, fg->b, t, fg->ow, fg->oh, &slot, &fresh, &fence);
    if (rc != 0) {                                          /* blast radius */
        if (rc == -2) {                                     /* every output slot is held by the compositor */
            if (++fg->slot_misses >= FG_SLOT_MISS_MAX) latch_off(fg, 0);  /* persistent contention: yield to the FSR filter for good, never starve it */
            else abort_to_plain(fg, 1);
        } else latch_off(fg, 1);                            /* -1 a draw failure (or any fault): kill framegen everywhere */
        return;
    }
    fg->slot_misses = 0;                                    /* a slot was had: reset the contention counter */
    fg->f_slot = slot; fg->f_fresh = fresh; fg->f_ms = now_ms();
    if (fence >= 0) { fg->fence_fd = fence; sharpen_win_ep_add(fence); }  /* committed by framegen_poll when it signals */
    else commit_step(fg);                                   /* already drawn */
}

static int cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}

/* push the inter-arrival into the ring and recompute the median (robust to a single late/early frame); a gap over a second (paused) restarts the estimate and the adopted multiplier */
static void track(struct fgwin *fg, long long now)
{
    if (fg->last_us) {
        long long d = now - fg->last_us;
        if (d > 0 && d < 1000000) {
            fg->ia[fg->ia_head] = d;
            fg->ia_head = (fg->ia_head + 1) % FG_WIN;
            if (fg->ia_n < FG_WIN) fg->ia_n++;
            long long tmp[FG_WIN];
            memcpy(tmp, fg->ia, sizeof(long long) * (size_t)fg->ia_n);
            qsort(tmp, (size_t)fg->ia_n, sizeof(long long), cmp_ll);
            fg->app_us = (double)tmp[fg->ia_n / 2];
        } else { fg->ia_n = 0; fg->ia_head = 0; fg->app_us = 0; fg->m_cur = 0; }
    }
    fg->last_us = now;
}

/* the sticky multiplier: adopt round(refresh / app_fps) once, then move it only well past an integer boundary (hysteresis), so it stops flapping on jitter;
 * 1 (no interpolation) until a few samples are in, and while muted (pacing too noisy) */
static int cycle_mult(struct fgwin *fg)
{
    int mhz = window_refresh_mhz(fg->w);
    if (mhz <= 0) mhz = 60000;
    long long host_us = 1000000000LL / mhz;
    if (fg->ia_n < FG_MIN_SAMPLES || fg->app_us <= 0 || host_us <= 0) return 1;
    if (fg->muted) {                                        /* present cur on time (no tweens); retry interpolation after a while */
        if (++fg->mute_cyc >= FG_UNMUTE) { fg->muted = 0; fg->mute_cyc = 0; fg->jit = 0; fg->jit_run = 0; }
        return 1;
    }
    double r = fg->app_us / (double)host_us;                /* how many refresh periods one app frame lasts */
    if (fg->m_cur == 0) {                                   /* the first decision: round to the nearest multiplier */
        int adopt = (int)(r + 0.5);
        fg->m_cur = adopt < 1 ? 1 : adopt;
    } else if (r >= fg->m_cur + 1 - FG_HYST) fg->m_cur++;   /* raise only well past the next integer */
    else if (r <= fg->m_cur - FG_HYST) fg->m_cur--;         /* lower only well below the current one */
    if (fg->m_cur < 1) fg->m_cur = 1;
    if (fg->m_cur > fg->n) fg->m_cur = fg->n;
    return fg->m_cur;
}

/* window_dmabuf_show calls this first: 1 = framegen owns this frame (the caller presents nothing more), 0 = fall back to the plain present. */
int fgwin_frame(struct window *w, int buf)
{
    int n = framegen_n();                                  /* APKLAYER_FRAMEGEN wins when set */
    if (n < 2) n = w->framegen;                             /* else the per-app manager setting (DMABUF_FRAME flags bits 14-16) */
    if (n < 2) return 0;                                    /* off: never allocate, never engage */
    if (n > 4) n = 4;
    struct fgwin *fg = w->fg;
    if (fg_global_off || (fg && fg->dead)) {                /* latched off: revert to the plain present for the window's life */
        if (fg) {
            cancel_flight(fg);
            if (fg->prev >= 0) give_back_app(w, fg->prev);
            if (fg->cur >= 0) give_back_app(w, fg->cur);
            fg->prev = fg->cur = -1;
        }
        return 0;
    }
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
    fg->cycle_ms = now_ms();                                /* the wedge watchdog arms for this cycle */
    fg->step_ms = 0;                                        /* the jitter sampler starts fresh */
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
    if (!fg) return;
    if (fg->cycle_ms && now_ms() - fg->cycle_ms > FG_CYCLE_MS) { abort_to_plain(fg, 1); return; }  /* the cycle stalled >1s (our frame callback stopped firing, e.g. the window was occluded, and the app may be buffer-starved): RECOVER — give the app buffers back and show cur through the plain path; framegen re-engages on the next app frame (a transient occlusion must not disable the window for life) */
    if (fg->fence_fd < 0) return;
    struct pollfd pf = { fg->fence_fd, POLLIN, 0 };
    if (poll(&pf, 1, 0) > 0 || now_ms() - fg->f_ms > 1000) {
        sharpen_win_ep_del(fg->fence_fd);
        close(fg->fence_fd);
        fg->fence_fd = -1;
        if (fg->s) sharpen_render_done(fg->s);
        commit_step(fg);
    }
}

/* a tween fence is in flight OR a cycle is active: either way the main loop must keep waking (sharpen_win_timeout returns 1000) so the fence and the wedge watchdog in fgwin_poll fire */
int fgwin_busy(struct window *w) { return w->fg && (w->fg->fence_fd >= 0 || w->fg->cycle_ms != 0); }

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
