/* Frame generation (apklayer patch): the present scheduler of the GLES pass (sharpen.c's framegen_render; the picture moves the content along the
 * pair's motion, sharpen_flow.c). With a multiplier N (2..4, or max: every refresh; the per-app setting or APKLAYER_FRAMEGEN) every refresh of the
 * window shows the picture at t between prev and cur, t being where that refresh's display time falls between the arrival of
 * cur and one app frame later. The motion is spaced by time, not by a step count: a 30 fps app on 180 Hz gets six evenly spaced pictures, 50 fps on 180 Hz
 * (3.6 refreshes a frame) as well, and nothing is held for a leftover refresh or cut off when the next frame comes early (the stutter of the first,
 * step-count scheduler: 30 fps x4 on 180 Hz showed 1, 1, 1, 3 refreshes). Cost: one app frame of latency, as with every interpolating generator.
 *
 * N is a floor on the multiplier, met with even spacing: a new picture every `stride` refreshes, stride = floor(refreshes per app frame / N + 0.1) (a divisor of
 * it where that is whole: pick_stride), at least
 * 1, counted on the refresh grid. 30 fps on 180 Hz: x4 shows 6 pictures a frame (every refresh), x3 3 (every 2nd), x2 2 (every 3rd); an exact x4 (120 of
 * 180 Hz: 1, 2, 1, 2 refreshes) would judder. Refreshes between new pictures re-commit the one on screen (a damage-only commit, no draw), which keeps the
 * compositor's frame callback coming.
 *
 * A frame that comes a little late must not hold the picture for a refresh (and then jump): the timeline runs a margin L behind the arrivals (4 x the
 * measured arrival jitter + 1 ms, at most two refreshes, followed smoothly: margin_us), and while the newest frame is not due yet the pair before it (pp, p) goes on. So three app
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
    int slots;                /* 0: the pictures are app buffers (no filter on them), 1: output slots the render filter drew (fgwin_picture) */
    int pp, prev, cur;        /* pictures retained for the blend, oldest first (-1 none) */
    long long seq, seqof[16]; /* arrival numbers (seqof[id]: the arrival of the picture in buffer/slot id): a pair's motion is estimated once (sharpen_flow.c) */
    int rel[16], nrel;        /* pictures to give back once the draw in flight is done (it may still read them) */
    int ow, oh;
    long long last_us;        /* the app's clock: raw arrival of the last frame */
    long long ia[FG_WIN];
    int ia_n, ia_head;
    double app_us;            /* median inter-arrival */
    double arr_us;            /* smoothed arrival of cur */
    double jit_us;            /* mean |arrival - prediction| (the margin) */
    double margin_s;          /* the margin in use (margin_us) */
    int whole_r;              /* the whole number of refreshes per app frame the stride divides (0: none), with hysteresis: locks within 0.1, lets go past 0.3 */
    int gpu_none, gpu_fence_only;  /* fences without a timer result; 1: the driver gives none, the guard uses the fence time */
    int starve;               /* fences in a row whose GPU time left no room for an in-between picture: at FG_STARVE framegen pauses */
    long long pause_until_ms, resumed_ms;  /* paused (the app's frames shown plainly) until then; the last resume */
    int pause_s;              /* the pause's length: 5 s, doubled up to 60 s while it keeps happening, 5 again after a minute without one */
    int per_cnt;              /* refresh callbacks in a row that disagree with the rate in use (the switch waits for 64) */
    int stride_k, stride_new; /* the stride in use, and how many steps in a row another one was asked for (it changes after two app frames of that) */
    double vs_us;             /* the display's clock: a refresh on the grid (0 = unknown) */
    long long vs_n;           /* its number, counted from the grid's start (the stride phase) */
    long long cb_last;        /* the last frame callback (us), for the measured refresh */
    double cb_iv[32]; int cb_n, cb_head;
    double per_meas;          /* the measured refresh period (0 = not yet); it wins over the output's figure when they differ (virtual displays, streaming) */
    int per_said;
    long long f_us;           /* the draw in flight was submitted (us) */
    double gpu_us;            /* EWMA of a picture's GPU time (submit to fence; includes queueing behind the game) */
    int gpu_stride, gpu_said; /* refreshes per new picture the GPU budget asks for (1 = every refresh) */
    int plain;                /* the motion pass samples bilinear: the budget had no room for the sharp samples (until a resume) */
    int shown_a, shown_b, shown; double shown_t;  /* the committed picture (shown = 0: none of ours) */
    int f_a, f_b; double f_t;                     /* the draw in flight */
    struct wl_callback *cb;   /* our frame callback (NULL = idle) */
    int fence_fd, f_slot, f_fresh;
    long long f_ms, cycle_ms; /* draw submitted / last step (the watchdog; 0 = idle) */
    int dead, slot_misses;
    long long st_t0, st_last; /* statistics (APKLAYER_FRAMEGEN_DEBUG) */
    long st_app, st_draw, st_repeat, st_hold;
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

#define FG_MAX 7              /* the multiplier "max": a new picture every refresh (the GPU budget permitting) */

/* the env multiplier, read once: 0 = not set (unset, "1", non-numeric, < 2); else 2..4, or FG_MAX ("max") */
static int framegen_n(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("APKLAYER_FRAMEGEN");
        int n = e ? (!strcmp(e, "max") ? FG_MAX : atoi(e)) : 0;
        v = n < 2 ? 0 : n > 4 ? FG_MAX : n;
    }
    return v;
}

static double period_us(struct fgwin *fg)
{
    int mhz = window_refresh_mhz(fg->w);
    double out = 1e9 / (mhz > 0 ? mhz : 60000);
    if (fg->per_meas > 0 && fg->per_said) return fg->per_meas;  /* the measured rate only once measure_refresh switched to it (hysteresis, 64 callbacks) */
    return out;
}

static int cmp_d(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* the compositor's real repaint interval: the low quartile of the last 32 callback intervals (a skipped refresh only makes one longer). A virtual
 * display (Sunshine's, a dummy plug, a nested compositor) may report another rate than it is redrawn at; the pacing grid needs the real one */
static void measure_refresh(struct fgwin *fg, long long now)
{
    if (fg->cb_last) {
        double d = (double)(now - fg->cb_last);
        if (d > 2000 && d < 100000) {
            fg->cb_iv[fg->cb_head] = d;
            fg->cb_head = (fg->cb_head + 1) % 32;
            if (fg->cb_n < 32) fg->cb_n++;
            if (fg->cb_n >= 16) {
                double tmp[32];
                memcpy(tmp, fg->cb_iv, sizeof(double) * (size_t)fg->cb_n);
                qsort(tmp, (size_t)fg->cb_n, sizeof(double), cmp_d);
                fg->per_meas = tmp[fg->cb_n / 2];  /* the median: the low quartile read 9.2 ms on a loaded 100 Hz desktop (mp100, Endfield) */
                int mhz = window_refresh_mhz(fg->w);
                double out = 1e9 / (mhz > 0 ? mhz : 60000);
                int differs = fabs(fg->per_meas - out) > (fg->per_said ? 0.08 : 0.15) * out;  /* hysteresis: to the measured rate past 15%, back within 8% */
                fg->per_cnt = differs != fg->per_said ? fg->per_cnt + 1 : 0;  /* and only after 64 callbacks in a row (a loaded compositor skips refreshes now and then) */
                if (differs != fg->per_said && fg->per_cnt >= 64) {
                    fg->per_cnt = 0;
                    fprintf(stderr, "[shell] %s: framegen: the window is redrawn every %.2f ms (%.1f Hz), its output says %.1f Hz: pacing on the %s\n",
                            fg->w->title, fg->per_meas / 1000.0, 1e6 / fg->per_meas, mhz / 1000.0, differs ? "measured rate" : "output's rate");
                    fg->per_said = differs;
                }
            }
        }
    }
    fg->cb_last = now;
}

static void give_back_app(struct window *w, int buf)
{
    if (buf >= 0) send_msg(w->client, MSG_DMABUF_RELEASE, (int32_t[]){ w->id, buf }, 2);
}

/* a picture leaves framegen: an app buffer goes back to the app, an output slot back to the filter's ring */
static void release_pic(struct fgwin *fg, int id)
{
    if (id < 0) return;
    if (fg->slots) { if (fg->s) sharpen_slot_release(fg->s, id); }
    else give_back_app(fg->w, id);
}

static void flush_rel(struct fgwin *fg)
{
    for (int i = 0; i < fg->nrel; i++) release_pic(fg, fg->rel[i]);
    fg->nrel = 0;
}

/* a picture leaves the blend: now, or after the draw in flight (which may read it) */
static void drop_app(struct fgwin *fg, int buf)
{
    if (buf < 0) return;
    if (fg->fence_fd >= 0 && fg->nrel < (int)(sizeof fg->rel / sizeof fg->rel[0])) fg->rel[fg->nrel++] = buf;
    else release_pic(fg, buf);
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
    if (fg->pp >= 0) { release_pic(fg, fg->pp); fg->pp = -1; }
    if (fg->prev >= 0) { release_pic(fg, fg->prev); fg->prev = -1; }
    int cur = fg->cur;
    fg->cur = -1;
    fg->shown = 0;
    if (cur >= 0) {
        if (show_cur && w->configured && fg->slots) {       /* the filtered picture itself: the compositor's release gives the slot back */
            if (sharpen_win_commit_blend(w, cur, 0, fg->ow, fg->oh) < 0) release_pic(fg, cur);
        } else if (show_cur && w->configured) {
            static const int32_t whole[4] = { 0, 0, INT32_MAX, INT32_MAX };
            window_dmabuf_attach(w, cur, whole);
        } else release_pic(fg, cur);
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
    fprintf(stderr, "[shell] %s: framegen: app %.1f fps (median %.2f ms), %.1f pictures/s, %ld repeats, %ld holds (waiting for a late frame), picture interval avg %.2f ms sd %.2f max %.2f, refresh %.2f ms, margin %.2f ms, GPU %.2f ms a picture, %s%d\n",
            fg->w->title, fg->st_app / secs, fg->app_us / 1000.0, fg->st_draw / secs, fg->st_repeat, fg->st_hold, avg, sd, fg->st_max, period_us(fg) / 1000.0,
            fg->margin_s / 1000.0, fg->gpu_us / 1000.0, fg->n >= FG_MAX ? "max " : "x", fg->n >= FG_MAX ? 0 : fg->n);
    fg->st_t0 = now; fg->st_app = fg->st_draw = fg->st_repeat = fg->st_hold = 0; fg->st_sum = fg->st_sum2 = fg->st_max = 0;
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

/* how far the timeline runs behind the smoothed arrivals: 4 x the mean arrival jitter + 1 ms, at least 0.5 ms, at most two refreshes and 0.6 of an app
 * frame (three pictures are held), followed smoothly (30% of the way a refresh up, 3% down: a margin that moves shifts the timeline). One refresh was
 * the cap before: Endfield on mp100 (30 fps, CPU-bound, uneven frames) held the picture ~12 times a second. Simulated 30 fps on 100 Hz, +-5 / +-8 ms
 * jitter: holds 96 -> 18 / 144 -> 20, no 20 ms gaps, ~5-8 ms more latency there; steady sources (PGR) unchanged. A percentile of the lateness and a
 * peak hold were simulated and dropped (more gaps). Called once a refresh (step); the stats read fg->margin_s. */
static double margin_us(struct fgwin *fg, double per)
{
    double cap = fmin(2.0 * per, fg->app_us > 0 ? 0.6 * fg->app_us : per);
    double tgt = fmin(cap, fmax(500.0, 4.0 * fg->jit_us + 1000.0));
    fg->margin_s = fg->margin_s <= 0 ? tgt : fg->margin_s + (tgt - fg->margin_s) * (tgt > fg->margin_s ? 0.3 : 0.03);
    return fg->margin_s;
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

/* the GPU budget (a weak GPU: Vega 8 at 3440x1440 moves ~60 MB a picture through shared memory): a picture may take a third of a refresh on
 * average; over that the stride grows (fewer pictures, the game keeps the GPU), under a tenth of a refresh per step it shrinks again */
#define FG_GPU_SHARE 0.33
#define FG_STARVE 60          /* ~ 2-4 s of fences: the game holds the GPU (Endfield on mp100's Vega 8: ~80% busy alone, a picture 10-12 ms behind its work in
                               * heavy scenes, ~2 ms in light ones), so framegen pauses and tries again */
/* the guard (the budget's stride and the pause) is on unless the app's framegen-guard is off or the shell runs with APKLAYER_FRAMEGEN_GUARD=0/off */
static int guard_on(const struct fgwin *fg)
{
    static int env = -1;
    if (env < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_GUARD"); env = !(e && (!strcmp(e, "0") || !strcmp(e, "off"))); }
    return env && !fg->w->fg_noguard;
}

static void gpu_budget(struct fgwin *fg, double us)
{
    if (us <= 0 || us > 1e6) return;
    fg->gpu_us = fg->gpu_us <= 0 ? us : 0.9 * fg->gpu_us + 0.1 * us;
    if (!guard_on(fg)) {  /* measured for the pacing line only: every picture is drawn, the app shares the GPU with them */
        fg->gpu_stride = 1; fg->starve = 0;
        return;
    }
    double per = period_us(fg);
    int want = (int)ceil(fg->gpu_us / (FG_GPU_SHARE * per));  /* refreshes one picture's GPU time needs to stay within the share */
    if (want < 1) want = 1;
    if (want > 8) want = 8;
    if (want > 1 && !fg->plain) {  /* over the share: first the cheaper (bilinear) samples, ~0.85x a picture, then fewer pictures */
        fg->plain = 1; fg->gpu_us *= 0.85;
        fprintf(stderr, "[shell] %s: framegen: a picture takes %.2f ms of GPU time: bilinear samples\n", fg->w->title, fg->gpu_us / 0.85 / 1000.0);
        return;
    }
    if (want > fg->gpu_stride || (want < fg->gpu_stride && fg->gpu_us < 0.6 * FG_GPU_SHARE * per * (fg->gpu_stride - 1))) fg->gpu_stride = want;
    double r = fg->app_us > 0 ? fg->app_us / per : 0;
    if (r > 0 && r / fg->gpu_stride < 1.5) fg->starve++; else fg->starve = 0;  /* not even one in-between picture a frame fits */
    if (fg->gpu_stride != fg->gpu_said) {
        fprintf(stderr, "[shell] %s: framegen: a picture takes %.2f ms of GPU time: a new one every %d refresh%s\n", fg->w->title, fg->gpu_us / 1000.0,
                fg->gpu_stride, fg->gpu_stride == 1 ? "" : "es");
        fg->gpu_said = fg->gpu_stride;
    }
}

/* refreshes per new picture for r refreshes per app frame: at least the multiplier n of pictures a frame (FG_MAX: every refresh) and within the
 * GPU budget's stride. Where r is (nearly) whole the stride divides it, so every app frame gets the same number of evenly spaced pictures: 9
 * refreshes x4 -> stride 1 (9 pictures), not 2 (4.5: 2, 2, 2, 2, 1 refreshes). The median frame time jitters (+-0.3 refreshes at 20 fps), so the
 * whole number locks with hysteresis and a new stride waits two app frames: simulated at 20-60 fps on 120-180 Hz with +-1.5 ms arrival jitter,
 * the stride flipped every few frames before, now a few times a minute at most (30 fps on 144 Hz, r = 4.8, the worst case). */
static int pick_stride(struct fgwin *fg, double r)
{
    int R = (int)floor(r + 0.5);
    if (!(fg->whole_r && fabs(r - fg->whole_r) < 0.3)) fg->whole_r = R >= 1 && fabs(r - R) < 0.1 ? R : 0;
    int stride = fg->n >= FG_MAX ? 1 : (int)floor(r / fg->n + 0.1);  /* the largest stride that still gives n pictures a frame */
    if (stride < 1) stride = 1;
    if (fg->whole_r) while (stride > 1 && fg->whole_r % stride) stride--;  /* down to a divisor: never fewer than n pictures */
    if (fg->stride_k && stride != fg->stride_k) {
        if (++fg->stride_new <= 2 * r) stride = fg->stride_k;
        else { fg->stride_k = stride; fg->stride_new = 0; }
    } else { fg->stride_k = stride; fg->stride_new = 0; }
    if (fg->gpu_stride > stride) {                     /* the GPU budget: fewer pictures, up to a divisor (it has its own hysteresis) */
        stride = fg->gpu_stride;
        if (fg->whole_r) { while (stride < fg->whole_r && fg->whole_r % stride) stride++; if (stride > fg->whole_r) stride = fg->whole_r; }
    }
    return stride;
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
        double margin = margin_us(fg, per);
        double u = (disp - margin - fg->arr_us) / fg->app_us;  /* where the refresh falls: 0..1 between prev and cur, < 0 still between pp and prev */
        if (u >= 0) { a = fg->prev; t = fmin(1.0, u); if (u > 1.0 && fg_debug()) fg->st_hold++; }
        else { a = fg->pp >= 0 ? fg->pp : fg->prev; b = fg->prev; t = fmax(0.0, 1.0 + u); }
        stride = pick_stride(fg, fg->app_us / per);
        if (u >= 0 && fg->pp >= 0) { drop_app(fg, fg->pp); fg->pp = -1; }  /* the timeline has passed pp */
    }
    if (t >= 1.0) a = b;                                   /* one picture alone: no blend */
    else if (t <= 0.0) { b = a; t = 1.0; }
    fg->cycle_ms = now_ms();
    if (fg->shown && ((fg->shown_a == a && fg->shown_b == b && fabs(fg->shown_t - t) < 1e-4) || (stride > 1 && idx % stride != 0))) {
        if (a == b && b == fg->cur && fg->shown_a == a && fg->shown_b == b) {  /* cur is on screen: idle until the next app frame */
            fg->cycle_ms = 0;
            fg->cb_last = 0;                               /* the idle gap is no refresh interval */
            return;
        }
        arm(fg);                                           /* the same picture this refresh: keep the callback coming without a draw */
        surface_damage(w->surface, 0, 0, 1, 1);
        wl_surface_commit(w->surface);
        if (fg_debug()) fg->st_repeat++;
        return;
    }
    struct sharpen *s = fg->slots ? sharpen_win_sharpen(w) : sharpen_win_ready(w, a, b);
    if (!s) { abort_to_plain(fg, 1); return; }
    fg->s = s;
    int slot = -1, fresh = 0, fence = -1;
    if (!w->fg_nomotion && a != b && a >= 0 && a < 16 && b >= 0 && b < 16) framegen_set_pair(s, fg->seqof[a], fg->seqof[b]); else framegen_set_pair(s, -1, -1);
    framegen_set_sharp(s, !fg->plain);
    int rc = fg->slots ? framegen_slots_render_async(s, a, b, a == b ? 1.0f : (float)t, fg->ow, fg->oh, &slot, &fresh, &fence)
                       : framegen_render_async(s, a, b, a == b ? 1.0f : (float)t, fg->ow, fg->oh, &slot, &fresh, &fence);
    if (rc == -3) {                                        /* the neural pass holds the GPU context: the picture on screen once more, no wait */
        if (fg->shown) { arm(fg); surface_damage(w->surface, 0, 0, 1, 1); wl_surface_commit(w->surface); if (fg_debug()) fg->st_repeat++; }
        else fg->cycle_ms = 0;                             /* nothing of ours on screen yet: the next picture starts it */
        return;
    }
    if (rc != 0) {
        if (rc == -2) {
            if (++fg->slot_misses >= FG_SLOT_MISS_MAX) latch_off(fg, 0);
            else abort_to_plain(fg, 1);
        } else latch_off(fg, 1);
        return;
    }
    fg->slot_misses = 0;
    fg->f_slot = slot; fg->f_fresh = fresh; fg->f_ms = now_ms(); fg->f_us = mono_us(); fg->f_a = a; fg->f_b = b; fg->f_t = t;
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
    measure_refresh(fg, now);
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
    if (fg->app_us > 0 && fg->arr_us > 0 && fabs(err) < fg->app_us / 2) {
        fg->arr_us = pred + err / 4; fg->jit_us = 0.9 * fg->jit_us + 0.1 * fabs(err);
    }
    else fg->arr_us = (double)now;
    if (fg->arr_us > (double)now) fg->arr_us = (double)now;  /* never after the real arrival */
}

/* drop every retained buffer and the flight (the plain path shows buf, which is not ours) */
static void release_all(struct fgwin *fg, int buf)
{
    cancel_flight(fg);
    if (fg->pp >= 0 && fg->pp != buf) release_pic(fg, fg->pp);
    if (fg->prev >= 0 && fg->prev != buf) release_pic(fg, fg->prev);
    if (fg->cur >= 0 && fg->cur != buf) release_pic(fg, fg->cur);
    fg->pp = fg->prev = fg->cur = -1;
    fg->shown = 0;
}

static int want_n(const struct window *w)
{
    int n = framegen_n();
    if (n < 2) n = w->framegen;                             /* the per-app setting (DMABUF_FRAME flags bits 14-16) */
    return n < 2 ? 0 : n > 4 ? FG_MAX : n;
}

int fgwin_want(const struct window *w) { return want_n(w) >= 2 && !fg_global_off && !(w->fg && w->fg->dead); }
int fgwin_set(const struct window *w) { return want_n(w) >= 2; }  /* the setting alone (vsync.c: the app's vsync uncapped for the app's whole run) */

/* the window's scheduler in the given picture kind (made at first use; a change of kind gives the other kind's pictures back first), NULL when off */
static struct fgwin *get_fg(struct window *w, int slots, int keep)
{
    int n = want_n(w);
    if (n < 2) return NULL;
    struct fgwin *fg = w->fg;
    if (fg_global_off || (fg && fg->dead)) {
        if (fg) release_all(fg, fg->slots ? -1 : keep);
        return NULL;
    }
    if (fg && fg->pause_until_ms) {
        if (now_ms() < fg->pause_until_ms) { release_all(fg, fg->slots ? -1 : keep); return NULL; }  /* paused: the plain present */
        fg->pause_until_ms = 0; fg->resumed_ms = now_ms();
        fg->gpu_us = 0; fg->gpu_stride = fg->gpu_said = 1; fg->starve = 0; fg->plain = 0;
        fprintf(stderr, "[shell] %s: framegen: resumed\n", w->title);
    }
    if (!fg) {
        fg = w->fg = calloc(1, sizeof *fg);
        if (!fg) return NULL;
        fg->w = w; fg->pp = fg->prev = fg->cur = -1; fg->fence_fd = -1; fg->f_slot = -1; fg->slots = slots; fg->gpu_stride = fg->gpu_said = 1;
        if (n == FG_MAX) fprintf(stderr, "[shell] %s: frame generation on (every refresh, evenly paced)\n", w->title);
        else fprintf(stderr, "[shell] %s: frame generation on (at least x%d, evenly paced)\n", w->title, n);
        if (!guard_on(fg)) fprintf(stderr, "[shell] %s: framegen: GPU guard off (no budget, no pause: the app shares the GPU with every picture)\n", w->title);
    }
    if (fg->slots != slots) {
        release_all(fg, fg->slots ? -1 : keep);
        fg->slots = slots;
        fprintf(stderr, "[shell] %s: frame generation blends %s\n", w->title, slots ? "the render filter's pictures" : "the app's frames");
    }
    fg->n = n;
    return fg;
}

/* a new picture: shift the three (pp leaves the blend after the draw in flight, which may read it), and start at once when idle */
static void arrive(struct fgwin *fg, int id, int pair_ok)
{
    long long now = mono_us();
    track(fg, now);
    if (fg_debug()) fg->st_app++;
    if (fg->pp >= 0 && fg->pp != id) drop_app(fg, fg->pp);
    fg->pp = -1;
    if (fg->cur >= 0 && fg->cur != id && pair_ok) {
        if (fg->prev >= 0 && fg->prev != id) fg->pp = fg->prev;
        fg->prev = fg->cur;
    } else {
        if (fg->prev >= 0 && fg->prev != id) drop_app(fg, fg->prev);
        if (fg->cur >= 0 && fg->cur != id) drop_app(fg, fg->cur);
        fg->prev = -1;
    }
    fg->cur = id;
    if (id >= 0 && id < 16) fg->seqof[id] = ++fg->seq;
    if (!fg->cb && fg->fence_fd < 0) step(fg, now);        /* idle: start now; otherwise the next refresh takes the new pair */
}

/* the render filter drew a picture into output slot `slot` (sharpen_win.c commit_slot): 1 = framegen keeps it as a blend source and shows it in time */
int fgwin_picture(struct window *w, int slot, int fresh, int ow, int oh)
{
    struct fgwin *fg = get_fg(w, 1, -1);
    if (!fg) return 0;
    struct sharpen *s = sharpen_win_sharpen(w);
    if (!s || w->turn || (w->suspended && !w->activated) || ow <= 0 || oh <= 0) { release_all(fg, -1); return 0; }
    if (ow != fg->ow || oh != fg->oh) { release_all(fg, -1); fg->ow = ow; fg->oh = oh; }
    fg->s = s;
    if (fresh) sharpen_win_slot_unbind(w, slot);           /* a new buffer behind the slot: its wl_buffer is made when it is first shown */
    arrive(fg, slot, 1);
    return 1;
}

/* window_dmabuf_show, when the render filter did not take the frame: 1 = framegen owns it (the caller presents nothing more), 0 = the plain present */
int fgwin_frame(struct window *w, int buf)
{
    struct fgwin *fg = get_fg(w, 0, buf);
    if (!fg) return 0;

    struct sharpen *s = sharpen_win_ready(w, buf, buf);
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow = 0, oh = 0;
    if (s) window_output_px(w, lw, lh, &ow, &oh);
    int bw, bh;  /* an app that renders below the window's pixels (a render scale): the pictures at its size, the compositor stretches them as it does
                  * the plain present; 2236x936 instead of 3440x1440 is 2.4x fewer pixels to estimate and draw (Endfield at 65% on mp100's Vega 8) */
    if (s && sharpen_win_buf_size(w, buf, &bw, &bh) == 0 && bw <= ow && bh <= oh) { ow = bw; oh = bh; }
    if (!s || w->turn || (w->suspended && !w->activated) || buf < 0 || buf >= DBUF_MAX || ow <= 0 || oh <= 0) {
        release_all(fg, buf);
        return 0;                                           /* the plain path shows buf */
    }
    if (ow != fg->ow || oh != fg->oh) { release_all(fg, buf); fg->ow = ow; fg->oh = oh; }  /* a new size: no blend across it */
    fg->s = s;
    arrive(fg, buf, fg->cur >= 0 && sharpen_win_ready(w, fg->cur, buf) != NULL);
    return 1;
}

/* an app buffer the shell dropped (resize / rejected modifier): the caller releases it, so only clear our retention */
void fgwin_forget(struct window *w, int buf)
{
    struct fgwin *fg = w->fg;
    if (!fg || buf < 0 || fg->slots) return;              /* filtered pictures are slots, not app buffers */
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
        double cost = fg->s ? framegen_gpu_us(fg->s) : -1;  /* the pictures' own GPU time; the fence time includes the wait behind the app (Endfield on mp100:
                                                              * 0.5 ms of work read as 4-26 ms, and the guard paused framegen for nothing) */
        if (cost >= 0) { gpu_budget(fg, cost); fg->gpu_none = 0; }
        else if (!fg->s || fg->gpu_fence_only) gpu_budget(fg, (double)(mono_us() - fg->f_us));
        else if (++fg->gpu_none > 30) fg->gpu_fence_only = 1;  /* no timer results at all: the fence time it is */
        sharpen_win_ep_del(fg->fence_fd);
        close(fg->fence_fd);
        fg->fence_fd = -1;
        if (fg->s) sharpen_render_done(fg->s);
        if (fg->cb) { wl_callback_destroy(fg->cb); fg->cb = NULL; }
        commit_step(fg);
        if (fg->starve >= FG_STARVE) {
            long long t = now_ms();
            if (fg->resumed_ms && t - fg->resumed_ms > 60000) fg->pause_s = 0;
            fg->pause_s = fg->pause_s ? (fg->pause_s * 2 > 60 ? 60 : fg->pause_s * 2) : 5;
            fprintf(stderr, "[shell] %s: framegen: the GPU has no room for in-between pictures (%.2f ms a picture while the app takes the rest): paused for %d s, the app keeps the GPU\n",
                    w->title, fg->gpu_us / 1000.0, fg->pause_s);
            abort_to_plain(fg, 1);
            fg->pause_until_ms = t + fg->pause_s * 1000LL;
            fg->starve = 0;
        }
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
int fgwin_want(const struct window *w) { (void)w; return 0; }
int fgwin_set(const struct window *w) { (void)w; return 0; }
int fgwin_picture(struct window *w, int slot, int fresh, int ow, int oh) { (void)w; (void)slot; (void)fresh; (void)ow; (void)oh; return 0; }
int fgwin_frame(struct window *w, int buf) { (void)w; (void)buf; return 0; }
void fgwin_forget(struct window *w, int buf) { (void)w; (void)buf; }
void fgwin_poll(struct window *w) { (void)w; }
int fgwin_busy(struct window *w) { (void)w; return 0; }
void fgwin_destroy(struct window *w) { (void)w; }
#endif
