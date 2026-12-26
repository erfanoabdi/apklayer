/* Frame generation's clocks (apklayer patch; framegen_int.h): the app's (median inter-arrival, cur's arrival smoothed onto it), the display's (the refresh
 * grid locked to the frame callbacks, the measured rate for virtual displays), the margin the timeline runs behind the arrivals, the stride, and the
 * pacing line in shell.log. Split from framegen.c, which keeps the queue of pictures and their lifetimes. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include <sys/ioctl.h>
#if __has_include(<linux/sync_file.h>)
#include <linux/sync_file.h>
#else  /* Sailfish's kernel headers lack it: the kernel's interface (4.7), as in that header; a kernel without it fails the ioctl and the fence is watched */
struct sync_fence_info { char obj_name[32], driver_name[32]; int32_t status; uint32_t flags; uint64_t timestamp_ns; };
struct sync_file_info { char name[32]; int32_t status; uint32_t flags, num_fences, pad; uint64_t sync_fence_info; };
#define SYNC_IOC_FILE_INFO _IOWR('>', 4, struct sync_file_info)
#endif
#include "framegen_int.h"

#ifdef HAVE_SHARPEN
int fgc_debug(void)
{
    static int v = -1;
    if (v < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_DEBUG"); v = !(e && !strcmp(e, "0")); }
    return v;
}

/* APKLAYER_FRAMEGEN_TRACE=<file>: what happened to each picture, for tests/vm/framegen-load.py (times in us of CLOCK_MONOTONIC):
 *   A <now>            an app frame came
 *   C <now>            a frame callback: the compositor took the commit before it
 *   P <idx> <refresh> <submitted> <done> <seen> <committed> <GPU us> <place on the app's clock> <first of its pair> <due>
 *                      a picture was committed: drawn for refresh idx, committed for <refresh>, which is <due>; done: its fence signalled, seen: the main loop knew
 *   G <submitted> <ended>   GPU timestamps: when the GPU ended the pass submitted just before a picture's <submitted> (its own clock)
 *   D <idx> <submitted> <drawn already>   a picture left the queue unshown
 * Every picture has GPU timers then, not one in FG_TIMED; nothing else changes */
static FILE *trace_file(void)
{
    static FILE *f;
    static int tried;
    if (!tried) { const char *e = getenv("APKLAYER_FRAMEGEN_TRACE"); tried = 1; if (e && *e && (f = fopen(e, "we"))) setvbuf(f, NULL, _IOLBF, 0); }
    return f;
}
int fgc_tracing(void) { return trace_file() != NULL; }
void fgc_trace(const char *fmt, ...)
{
    FILE *f = trace_file();
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
}

long long fgc_mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* when a signalled fence signalled: the kernel keeps it, so the main loop need not wake at that moment to measure a draw */
long long fgc_fence_us(int fd)
{
    struct sync_fence_info fi[8];
    struct sync_file_info si = { .num_fences = 8, .sync_fence_info = (uint64_t)(uintptr_t)fi };
    memset(fi, 0, sizeof fi);
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &si) < 0 || si.status != 1) return 0;
    uint64_t t = 0;
    for (uint32_t i = 0; i < si.num_fences && i < 8; i++) if (fi[i].timestamp_ns > t) t = fi[i].timestamp_ns;
    return (long long)(t / 1000);
}

double fgc_period_us(struct fgwin *fg)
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

static int cmp_ll(const void *a, const void *b)
{
    long long x = *(const long long *)a, y = *(const long long *)b;
    return (x > y) - (x < y);
}

/* the compositor's real repaint interval, from the last 32 callback intervals. A virtual display (Sunshine's, a dummy plug, a nested
 * compositor) may report another rate than it is redrawn at; the pacing grid needs the real one. Only where the intervals agree (the middle half within
 * a fifth of the median): a compositor that waits for the GPU calls back unevenly, which is no other rate. Taken for one (until 2026-12-23), its running
 * median moved the refresh between 7 and 17 ms on a 144 Hz display, every move made the queue unfit, and its pictures, dropped while they were drawn, kept
 * the GPU busier still (Adreno 732, 30 fps at 3040x2029: 340-490 redrawn a 10 s, 30 pictures/s). A rate taken is held, and followed slowly. */
void fgc_measure_refresh(struct fgwin *fg, long long now)
{
    double d = fg->cb_last ? (double)(now - fg->cb_last) : 0;
    fg->cb_last = now;
    if (d <= 2000 || d >= 100000) return;
    fg->cb_iv[fg->cb_head] = d;
    fg->cb_head = (fg->cb_head + 1) % 32;
    if (fg->cb_n < 32) fg->cb_n++;
    if (fg->cb_n < 16) return;
    double tmp[32];
    memcpy(tmp, fg->cb_iv, sizeof(double) * (size_t)fg->cb_n);
    qsort(tmp, (size_t)fg->cb_n, sizeof(double), cmp_d);
    double med = tmp[fg->cb_n / 2];  /* the median: the low quartile read 9.2 ms on a loaded 100 Hz desktop (mp100, Endfield) */
    int mhz = window_refresh_mhz(fg->w), even = tmp[fg->cb_n * 3 / 4] - tmp[fg->cb_n / 4] < 0.2 * med;
    double out = 1e9 / (mhz > 0 ? mhz : 60000);
    /* a compositor that waits behind a full GPU as our pictures do calls back once a turn of it, evenly: no slower display. Taken for one, the margin (in refreshes)
     * and the grid grew with it (RTX 5060 Ti: 144 and 180 Hz read as 60, 60 Hz as 24 behind a GPU-bound game) */
    if (!fg->per_said && med > out && fg->first_us > out) { fg->per_cnt = 0; fg->per_meas = med; return; }
    int differs = even && fabs(med - out) > (fg->per_said ? 0.08 : 0.15) * out;  /* hysteresis: to the measured rate past 15%, back within 8% */
    fg->per_cnt = differs != fg->per_said ? fg->per_cnt + 1 : 0;  /* and only after 64 callbacks in a row (a loaded compositor skips refreshes now and then) */
    if (!fg->per_said) fg->per_meas = med;
    else if (differs) fg->per_meas += (med - fg->per_meas) / 32;
    if (differs != fg->per_said && fg->per_cnt >= 64) {
        fg->per_cnt = 0;
        fprintf(stderr, "[shell] %s: framegen: the window is redrawn every %.2f ms (%.1f Hz), its output says %.1f Hz: pacing on the %s\n",
                fg->w->title, med / 1000.0, 1e6 / med, mhz / 1000.0, differs ? "measured rate" : "output's rate");
        fg->per_said = differs;
    }
}

/* how long before its refresh a picture must be committed: half a refresh, at least FG_SLACK_US, at most a whole one. A compositor takes the commits made up to
 * about the next callback (KWin 6.3's virtual 60 Hz output: 94-100 % of those made up to 16 ms after one were on screen at the very next refresh) */
static double slack_long(double per) { return fmin(per, fmax(per / 2, FG_SLACK_US)); }

/* While nothing comes late, less: at 60 Hz half a refresh is 8 ms, all of it latency, and a commit 2 to 4 ms before the callback still made it (hidden KWin 6.3,
 * all of 36). Twice the unevenness of the game's frames, the draws and the callbacks on top, which the long slack covered unseen; so an uneven game or a shared GPU keeps the long one */
double fgc_slack_us(const struct fgwin *fg, double per)
{
    double l = slack_long(per);
    return fg->calm ? fmin(l, FG_CALM_US + 2 * (fg->jit_us + fg->lat_dev + fg->cb_err)) : l;
}

/* the short slack is taken after FG_CALM_S without a late picture, and given up at the first one, drawn too late or taken by the compositor a refresh later
 * (compositors differ in how long before the callback they stop taking commits, and that does not change: FG_CALM_MAX_S at once). Else the wait doubles: each change moves the picture's motion a little */
void fgc_calm(struct fgwin *fg, long long now, int late)
{
    if (!fg->calm_s) { fg->calm_s = FG_CALM_S; fg->calm_t = now; }
    if (late) {
        if (fg->calm) fg->calm_s = late == 2 ? FG_CALM_MAX_S : now - fg->calm_t >= FG_RETRY_OK_MS * 1000LL ? FG_CALM_S : (int)fmin(FG_CALM_MAX_S, 2 * fg->calm_s);
        fg->calm = 0; fg->calm_t = now;
    } else if (!fg->calm && now - fg->calm_t >= fg->calm_s * 1000000LL) { fg->calm = 1; fg->calm_t = now; }
}

/* the output's mode changed, the window went to another output, or the measured rate was taken: 1. The queued pictures lie on refreshes that now come at other
 * times (48 to 165 Hz, 25 fps: the picture went back by up to 39 ms), and the smoothed frame time counts refreshes */
int fgc_rate_changed(struct fgwin *fg)
{
    double per = fgc_period_us(fg), was = fg->per_was;
    if (was > 0 && fabs(per - was) < 0.1 * was) return 0;  /* the measured rate drifts a little */
    fg->per_was = per;
    if (was <= 0) return 0;
    fg->stride_r *= was / per;
    fg->phase_n = 0;
    fg->stride_b = fg->stride_new = fg->back = 0;
    return 1;
}

/* A compositor that had nothing to show at the last refresh draws at our commit and calls back right then (sway and labwc after 0.2 ms, KWin 0.5 to 2), a quarter
 * of a refresh after the last one (fgc_wake_us). Taken for a refresh, each such callback moved the grid later by a 32nd, and the next wake with it: at 30 fps x2 on
 * 144 Hz the pictures drifted over the real refreshes (fgsim SIM_PROMPT=0.2 SIM_MODE=steady: between new pictures sd 2.0 ms instead of 0) */
int fgc_prompt(const struct fgwin *fg, long long now)
{
    return fg->cm_idle && fg->vs_us > 0 && (double)(now - fg->cm_us) < fgc_period_us((struct fgwin *)fg) / 2;
}

/* a frame callback: the refresh grid follows it by an eighth of the error. One more than a third of a refresh off is a callback that came late or early (a busy
 * compositor), not another grid: that one goes on by itself, and starts anew only after FG_STRAY of them in a row (or after a second without one). Each new
 * start moved every coming refresh, so the queue was drawn again */
void fgc_lock_grid(struct fgwin *fg, long long now, int next)
{
    double per = fgc_period_us(fg);
    if (fg->vs_us > 0 && (double)now - fg->vs_us < 1e6) {
        /* refreshes since the last grid point (more than one when one was skipped). The callback of the refresh after the last one's (next) is one more, also when
         * it is up to 3/4 of a refresh off. Else one half a refresh off is a late one, not an early one of the next refresh: early by at most half the slack.
         * Counted wrong, a refresh went without a picture (KWin: a skip) */
        double d = ((double)now - fg->vs_us) / per, k = floor(d + fmin(0.5, slack_long(per) / 2 / per));
        if (next && d > 0.25 && d < 1.75) k = 1;
        double err = (double)now - (fg->vs_us + k * per);
        if (fgc_prompt(fg, now)) { k = fmax(0, floor(d)); fg->vs_us += k * per; fg->vs_n += (long long)k; return; }  /* the grid goes on by itself */
        int stray = fabs(err) >= per / 3;
        fg->cb_err += (fabs(err) - fg->cb_err) / 32;
        fg->stray = stray ? fg->stray + 1 : 0;
        if (fg->stray < FG_STRAY) {
            if (k >= 1) { fg->vs_us += k * per + (stray ? 0 : err / 8); fg->vs_n += (long long)k; }
            return;
        }
    }
    if (fg->vs_us > 0) {  /* the numbers go on: the queued pictures keep theirs. From 0 again they lay far ahead, and the newest frame waited for the watchdog */
        fg->vs_n += (long long)fmax(1, floor(((double)now - fg->vs_us) / per + 0.5));
        if (fg->c_idx > fg->vs_n) fg->c_idx = fg->vs_n;
    }
    fg->vs_us = (double)now; fg->stray = 0;
}

/* The timeline runs one app frame behind (pick_at). A game that goes from 60 to 30 fps moves that by 17 ms at once: the picture went back in time by 4 to 7 ms
 * at each such step, or forward by as much the other way (fgsim, SIM_STEPS). So a change is followed over time, the motion at 1 -+ FG_EASE of its speed meanwhile */
double fgc_ease(const struct fgwin *fg, double disp)
{
    double left = fabs(fg->ease_us) - FG_EASE * fmax(0, disp - fg->ease_t);
    return left > 0 ? copysign(left, fg->ease_us) : 0;
}

/* the app's clock: median inter-arrival over the ring, and cur's arrival smoothed onto it (a gap over half a second restarts both) */
void fgc_track(struct fgwin *fg, long long now)
{
    fg->frames++;
    double was = fg->app_us;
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
        } else { fg->ia_n = 0; fg->ia_head = 0; fg->app_us = 0; fg->phase_n = 0; }
    }
    fg->last_us = now;
    if (was <= 0 || fg->app_us <= 0) fg->ease_us = 0;
    else if (fabs(fg->app_us - was) > fgc_period_us(fg) / 2) {  /* a smaller one cannot turn the motion back. From the third refresh on: the next two keep their pictures (revalidate) */
        double t = (double)now + 2 * fgc_period_us(fg);
        fg->ease_us = fgc_ease(fg, t) + fg->app_us - was; fg->ease_t = t;
    }
    double pred = fg->arr_us + fg->app_us, err = (double)now - pred;
    if (fg->app_us > 0 && fg->arr_us > 0 && fabs(err) < fg->app_us / 2) {
        fg->arr_us = pred + err / 4; fg->jit_us = 0.9 * fg->jit_us + 0.1 * fabs(err);
    }
    else fg->arr_us = (double)now;
    if (fg->arr_us > (double)now) fg->arr_us = (double)now;  /* never after the real arrival */
    if (fg->vs_us > 0) {
        fg->phase[fg->phase_n % FG_PHASE_N] = (double)fg->vs_n + (fg->arr_us - fg->vs_us) / fgc_period_us(fg);
        if (++fg->phase_n == 2 * FG_PHASE_N) fg->phase_n = FG_PHASE_N;
    }
}

double fgc_draw_us(const struct fgwin *fg) { return fg->lat_us + 2.0 * fg->lat_dev + 500.0; }

/* how uneven a game's own frames are on screen, the newest at each refresh, at n frames a refresh: the mean error of a step in refreshes (n = 2.5: steps of 2 and 3
 * frames, 0.2). Nothing at a whole n; fgsim measures the same */
static double beat(double n) { double f = n - floor(n); return 2 * f * (1 - f) / n; }

/* A game steady at a whole multiple of the display's rate (120 or 180 fps on 60 Hz) has a new frame for every refresh, evenly spaced as it is: framegen adds no
 * picture there, only its frame and margin of latency (fgsim, 120 fps on 60 Hz: 26-33 ms against 9). So the game's own frames are shown. Not between two
 * multiples (150 fps on 60 Hz: 0.20 of a refresh uneven without framegen, 0.03-0.07 with), nor at the display's own rate (frames doubled and lost).
 * In after FG_FAST_MS without a frame longer than a refresh, out after 0.25 s or two such frames: a switch moves the picture by the latency's difference, once. */
int fgc_fast(struct fgwin *fg)
{
    double per = fgc_period_us(fg), mx = 0;
    if (!fg->ia_n) { fg->fast_r = 0; fg->fast_ms = 0; return 0; }  /* the first frame, or after a gap */
    double last = (double)fg->ia[(fg->ia_head + FG_WIN - 1) % FG_WIN], d = last / per;
    if (fg->fast_r > 0) d = fmin(d, 2 * fmax(fg->fast_r, fg->app_us / per));  /* one long frame counts as two: a hitch is no other rate. The median too: a mean begun with two frames 0.1 ms apart could not grow for 8 to 20 s */
    fg->fast_r = fg->fast_r > 0 ? fg->fast_r + (d - fg->fast_r) * fmin(1, d * per / (FG_FAST_AVG_MS * 1000.0)) : d;  /* the mean over time: the median of frames that come in pairs is no rate */
    for (int i = 0; i < fg->ia_n; i++) mx = fmax(mx, (double)fg->ia[i]);
    if (fg->fast == 1 && fg->ia_n > 1 && fmin(last, (double)fg->ia[(fg->ia_head + FG_WIN - 2) % FG_WIN]) > 0.9 * per) { fg->fast_ms = 0; return 0; }  /* two long frames in a row: refreshes go by without a new one */
    double n = 1 / fg->fast_r;
    int want = fg->fast == 1 ? n >= 1.8 && beat(n) <= FG_FAST_OUT : n >= 1.9 && beat(n) <= FG_FAST_IN && mx <= per && fg->jit_us <= FG_FAST_JIT * per;
    long long t = now_ms();
    if (want == (fg->fast == 1)) fg->fast_ms = 0;
    else if (!fg->fast_ms) fg->fast_ms = t;
    else if (t - fg->fast_ms >= (want ? FG_FAST_MS : FG_FAST_OUT_MS)) { fg->fast_ms = 0; return want; }
    return fg->fast == 1;
}

/* A pair's first picture is shown at a refresh, not at the moment the margin ends: 30 fps on 60 Hz, frames 1 ms after a refresh, a margin of 6 ms: it is on screen
 * 16 ms after the frame was due, whatever the margin says between 0 and 15. So the margin may be less by the way back to the refresh before, which it must not reach: every
 * picture keeps its refresh and its time to be drawn, and shows a later moment. Over the last FG_PHASE_N frames the least of that; none of it for an uneven game, or a rate that
 * meets the refreshes at other places each time. Before frames drift past a refresh it goes back to nothing (3 x as fast as they drift), else the motion would jump there */
static double fgc_phase_cut(const struct fgwin *fg, double per, double margin)
{
    if (fg->phase_n < FG_PHASE_N || fg->newest) return 0;
    const double k = fg->stride_k > 1 ? fg->stride_k : 1;
    double lo = k, hi = 0;
    for (int i = 0; i < FG_PHASE_N; i++) {
        double u = fmod(fg->phase[i] + (fg->app_us + margin) / per, k);
        lo = fmin(lo, u); hi = fmax(hi, u);
    }
    return fmax(0, fmin(lo * per - FG_PHASE_GUARD_US, 3 * (k - hi) * per));
}

/* how far the timeline runs behind the smoothed arrivals: 4 x the mean arrival jitter + 1 ms, at least 0.5 ms, at most three refreshes and 0.6 of an app
 * frame (three pictures are held), followed smoothly (30% of the way a refresh up, 3% down: a margin that moves shifts the timeline). One refresh was
 * the cap before: Endfield on mp100 (30 fps, CPU-bound, uneven frames) held the picture ~12 times a second. Simulated 30 fps on 100 Hz, +-5 / +-8 ms
 * jitter: holds 96 -> 18 / 144 -> 20, no 20 ms gaps, ~5-8 ms more latency there; steady sources (PGR) unchanged. A percentile of the lateness and a
 * peak hold were simulated and dropped (more gaps). Three refreshes since 2026-12-11 (fgsim, uneven 18-30 fps on 120 Hz: holds 61 -> 48, jumps 13 -> 8
 * / 10 s, ~7 ms more latency only while the jitter is that large). Called once a refresh; the stats and the planning read fg->margin_s. */
double fgc_margin_us(struct fgwin *fg, double per)
{
    double cap = fmin(3.0 * per, fg->app_us > 0 ? 0.6 * fg->app_us : per);
    double tgt = fmax(500.0, 4.0 * fg->jit_us + 1000.0);
    /* and long enough for a new pair's first picture to be drawn before its refresh (drawn when the frame arrives; it waits behind the app's GPU work:
     * Endfield on mp100 missed ~4 refreshes a second with the arrival margin alone). APKLAYER_FRAMEGEN_LATMARGIN=0: the arrivals alone */
    static int latm = -1;
    if (latm < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_LATMARGIN"); latm = !(e && !strcmp(e, "0")); }
    if (latm && fg->lat_us > 0) {
        /* the draw (submit to done) plus two deviations, and the slack its commit needs before the refresh: a frame may come, and its picture be done, after the
         * callback of the refresh before (step waits for it, its fence commits it). Until 2026-12-23 a whole refresh stood here for the slack: 30 fps on 60 Hz
         * 8 ms more latency (fgsim). It is a whole one again while draws end after their refresh (a GPU overloaded for long, an uneven game: fgsim, combat on 60 Hz
         * at 6 x the GPU time, holds 26.9 -> 20.9 a 10 s), as far as the margin stays within an app frame: past that the picture needs a frame older than the three held (40 fps on 90 Hz
         * at 4 x: holds 23 -> 30). The cap yields to it up to three refreshes */
        double lt = fgc_draw_us(fg) + fgc_slack_us(fg, per), more = fmin(per - fgc_slack_us(fg, per), fg->app_us - lt);
        fg->missed = fmax(0, fg->missed - FG_MISS_DOWN * per / 1e6);
        if (more > 0) lt += more * fmin(1, fmax(0, (fg->missed - FG_MISS_LO) / (FG_MISS_HI - FG_MISS_LO)));
        tgt = fmax(tgt, lt);
        cap = fmax(cap, fmin(3.0 * per, lt));
    }
    tgt = fmin(cap, tgt);
    fg->margin_f = fg->margin_f <= 0 ? tgt : fg->margin_f + (tgt - fg->margin_f) * (tgt > fg->margin_f ? 0.3 : 0.03);
    fg->cut += fmax(-FG_PHASE_DOWN * per, fmin(FG_PHASE_UP * per, fgc_phase_cut(fg, per, fg->margin_f) - fg->cut));
    return fg->margin_s = fg->margin_f - fg->cut;
}

/* the display time of a commit made now: the next refresh on the grid (1 ms margin for the commit), and its number */
double fgc_next_display(struct fgwin *fg, long long now, long long *idx)
{
    double per = fgc_period_us(fg);
    if (fg->vs_us <= 0) { *idx = 0; return (double)now + per; }
    double k = ceil(((double)now + 1000.0 - fg->vs_us) / per);
    if (k < 1) k = 1;
    *idx = fg->vs_n + (long long)k;
    return fg->vs_us + k * per;
}

/* the newest frame alone (fgc_newest), of a game slower than the display: one picture a turn of the GPU, none of them to be paced. A faster game's (80 fps on 60 Hz)
 * keep to the refreshes: shown as they were done, 5 ms uneven instead of 0.5 to 2.5 */
int fgc_one_turn(struct fgwin *fg) { return fg->newest && fg->app_us > 1.5 * fgc_period_us(fg); }

/* the refreshes without a new picture may go by without a commit: once the refresh is measured and is the output's own. After 1000 of them 48 refreshes are
 * committed again, whose callbacks measure it anew (measure_refresh needs one a refresh). Always behind a game that fills the GPU (fgc_newest): the compositor
 * paints once a turn there, and one busy with a repeat takes the next picture a turn later */
int fgc_may_sleep(struct fgwin *fg)
{
    if (fgc_one_turn(fg) && fg->vs_us > 0) return 1;
    if (fg->vs_us <= 0 || fg->cb_n < 16 || fg->per_cnt || fg->per_said) return 0;
    if (++fg->slept > 1048) fg->slept = 0;
    return fg->slept <= 1000;
}

/* asleep: when to commit the next queued picture: a quarter of a refresh after the one before its own (nothing queued: after wake_idx). Half a ms after it
 * (until 2026-12-23) lay where the compositor composes: a ms of jitter there put the picture on screen a refresh early or late (hidden KWin, x2 at 15 fps on
 * 60 Hz: 1 and 3 refreshes in turn instead of 2) */
long long fgc_wake_us(struct fgwin *fg)
{
    return (long long)(fg->vs_us + (double)((fg->nq ? fg->q[0].idx - 1 : fg->wake_idx) - fg->vs_n + 1.0 / 4) * fgc_period_us(fg));
}

/* a picture's GPU time, measured for the pacing line (every picture is drawn: the app shares the GPU with them) */
void fgc_lat_measure(struct fgwin *fg, double us)
{
    if (us <= 0 || us > 50000) return;  /* a hung GPU's second is no sample */
    if (fg->lat_us <= 0) { fg->lat_us = us; fg->lat_dev = us / 4; return; }
    fg->lat_dev = 0.9 * fg->lat_dev + 0.1 * fabs(us - fg->lat_us);
    fg->lat_us = 0.9 * fg->lat_us + 0.1 * us;
}

/* the cheap pictures, for 10 s at least; four times as long each time the full ones lasted less than the wait before them (a GPU they just do not fit on: 19 switches in 170 s, fgsim) */
static void light_on(struct fgwin *fg, long long t)
{
    if (!fg->light) fg->light_s = fg->light_try && t - fg->light_try < fg->light_s * 1000LL ? (int)fmin(fg->light_s * 4, FG_LIGHT_MAX_S) : 10;
    fg->light = 1;
    fg->light_until = t + fg->light_s * 1000LL;
}

/* A game that fills the GPU lets others in once a frame (RTX 5060 Ti: at its end, for whatever was queued by then; the desktop compositor too), so there is one
 * picture a game frame however many are drawn, and one between two frames is only older than the newest frame itself: 101 ms on screen, two turns and the frame
 * held back. So meanwhile that frame, filtered as ever, is the picture: one turn. No pause: the scheduler runs on, each picture's wait (us) says whether it still
 * holds, and the first ones that wait for less end it. Where the GPU lets our work pass (AMD, Intel, Adreno) it never begins. In: a pair's first picture waited
 * 1.5 game frames (our half alone, one turn: 0.9), FG_NEWEST_N pairs in a row (three times that), and in those
 * no more than one picture a game frame came on screen; or FG_NEWEST_FAR frames, FG_NEWEST_FAR_N in a row. APKLAYER_FRAMEGEN_NEWEST=0: never,
 * 2: also where long and short waits take turns (a test switch: see below) */
void fgc_newest(struct fgwin *fg, double us, int first)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_NEWEST"); on = e && *e ? atoi(e) : 1; }
    if (!on || fg->app_us <= 0) return;
    if (!fg->newest) {
        if (!first) return;
        const double frame = fmax(fg->app_us, fg->ia_n ? (double)fg->ia[(fg->ia_head + FG_WIN - 1) % FG_WIN] : 0);  /* or its last one: the median knows a slower game only some frames later (9 ms to 26 after a light scene: one turn read as three, and it stayed on) */
        fg->newest_n = us >= (fg->light_pair ? 0.9 : 1.5) * frame ? fg->newest_n + 1 : 0;
        fg->newest_far = us >= FG_NEWEST_FAR * frame ? fg->newest_far + 1 : 0;
        /* AMD's ring (Vega 8, a game of one 40 ms job a frame): the first pictures wait two game frames and next to nothing in turn, never so long six times in a row. Half of the last
         * FG_NEWEST_MIX pairs then, and no more pictures than frames. In the mode the Vega's pictures were 90 ms old, not 145, and evener; fgsim says less even. This way in has not run there */
        const unsigned m = fg->newest_seen++ % FG_NEWEST_MIX;
        const int more = fg->newest_seen > FG_NEWEST_MIX ? fg->commits - fg->frames - fg->newest_mc[m] : 1;
        fg->newest_mc[m] = fg->commits - fg->frames;
        fg->newest_mix = (fg->newest_mix << 1 | (us >= 1.5 * frame)) & ((1u << FG_NEWEST_MIX) - 1);
        const int mixed = on == 2 && !fg->light_pair && more <= 0 && __builtin_popcount(fg->newest_mix) * 2 >= FG_NEWEST_MIX;
        if (!fg->newest_n) return;
        const int n = (fg->light_pair ? 3 : 1) * FG_NEWEST_N, k = fg->newest_n - 1;  /* the last n pairs, not n from the first one on: what was queued before the GPU was full still comes on screen, and began the count anew (144 Hz: 1 s more) */
        fg->newest_c[k % 32] = fg->commits;
        if (!mixed && fg->newest_far < FG_NEWEST_FAR_N && (k < n || (fg->commits - fg->newest_c[(k - n) % 32]) * 12 > n * 13)) return;  /* more than one a frame does come through (fgsim: one queue for all, a game of one job a frame) */
        fg->newest = 1; fg->newest_n = fg->newest_far = 0; fg->newest_seen = 0; fg->newest_mix = 0; fg->newest_us = us;
    } else {
        fg->newest_us += (fmin(us, 2 * fg->app_us) - fg->newest_us) * 0.3;
        if (fg->newest_us >= FG_NEWEST_OUT * fg->app_us) return;
        fg->newest = 0;
        fg->ease_t = (double)fgc_mono_us(); fg->ease_us = fg->app_us + fg->margin_s;  /* from the newest frame back to the timeline, over time */
        fg->due_ms = 0; fg->first_us = fg->newest_us;
        fg->back = 0;  /* fewer pictures were for the full GPU: 72 a second instead of 144 for 10 s after a heavy scene */
        if (fg->can_light && fg->newest_us >= fmax(FG_LIGHT_FREE_US, fgc_period_us(fg) / 3)) {  /* another load still fills the GPU: one turn a picture is enough there, the hybrid's two brought us here */
            light_on(fg, now_ms());
        }
    }
    if (fgc_debug()) fprintf(stderr, "[shell] %s: framegen: a picture waits %.1f ms for the GPU, a game frame is %.1f: %s\n", fg->w->title, fg->newest_us / 1000, fg->app_us / 1000, fg->newest ? "the newest frame alone" : "generating pictures");
}

void fgc_gpu_measure(struct fgwin *fg, double us)
{
    if (us <= 0 || us > 1e6) return;
    fg->gpu_us = fg->gpu_us <= 0 ? us : 0.9 * fg->gpu_us + 0.1 * us;
}

/* refreshes per new picture for r refreshes per app frame: the largest that still gives the multiplier n of pictures a frame, r / n.
 * The pictures are on every stride-th refresh of the grid whatever r is, each at its own time, so they are evenly spaced also where r is no multiple
 * of the stride (30 fps on 144 Hz, r = 4.8: x2 is every 2nd refresh). Until 2026-12-23 a whole r pulled the stride down to a divisor of it: r = 4.8
 * jittering to 5 changed x2 between every refresh and every 2nd one all the time (fgsim: interval 9.1 ms, sd 3.2), at up to twice the GPU work.
 * With hysteresis (a quarter of a picture), a finer stride after two app frames, a coarser one after FG_COARSE_MS: each change is seen as a stutter.
 * The back-off (fgc_backoff) may ask for fewer pictures than n. */
int fgc_pick_stride(struct fgwin *fg, double r)
{
    double raw = r;
    fg->stride_far = r < fg->stride_r * (1 - FG_RATE_DIP) ? fg->stride_far + 1 : 0;
    fg->stride_slow = r > fg->stride_r * (1 + FG_RATE_SLOW) ? fg->stride_slow + 1 : 0;
    if (fg->stride_r <= 0 || fg->stride_far > 2 * r || fg->stride_slow * fgc_period_us(fg) > FG_RATE_SLOW_MS * 1000.0) { fg->stride_r = r; fg->stride_far = fg->stride_slow = 0; }  /* the first, or a game really faster for two frames, slower for longer */
    else fg->stride_r += (r - fg->stride_r) * fmin(1, fgc_period_us(fg) / (FG_RATE_MS * 1000.0));
    if (fg->n == 2) r = fg->stride_r;  /* x2 only (x4 and x6 hardly change stride, and lose pictures in 18-30 fps combat): the median of 9 of an uneven game (10 %) wanders over the limits below: 20 changes in 100 s at 30 fps, x2, 240 Hz (fgsim) */
    int stride = (int)floor(r / fg->n + 0.1);
    if (stride < 1) stride = 1;
    if (stride < fg->stride_b && r / fg->n + 0.25 >= fg->stride_b) stride = fg->stride_b;  /* a short dip of the median */
    double wait = stride > fg->stride_b ? fmax(2 * r, FG_COARSE_MS * 1000.0 / fgc_period_us(fg)) : 2 * r;
    if (!fg->stride_b || stride == fg->stride_b || ++fg->stride_new > wait) { fg->stride_b = stride; fg->stride_new = 0; }
    fg->stride_k = fg->stride_b;
    if (fg->back > fg->stride_b) fg->stride_k = (int)fmax(fg->stride_b, fmin(fg->back, floor(raw / 2 + 0.1)));  /* never under two pictures a frame */
    return fg->stride_k;
}

double fgc_room_us(struct fgwin *fg) { return fmax(FG_LIGHT_FREE_US, fgc_period_us(fg) / 3); }

/* Cheaper pictures before fewer: with the hybrid a picture is ZeroFG's on a Vulkan queue, our motion pass's by GL and a GL pass that waits for both; on a full GPU each wait lets
 * the game in for another turn (RTX 5060 Ti, passes of 8 ms: 34 to 65 ms a picture for 0.7 ms of work). Our half alone is one GL submission (16 ms, 0.6 of the work; a little less right, a little sharper).
 * On once more than FG_LIGHT_LATE % of a second's pictures were late and a pair's first one waits (not for an uneven game or a compositor that skips: fgsim, 17 switches
 * a run at 40 uneven fps on 60 Hz with GPU to spare), but not for two game frames: then the game fills the GPU itself, there is one picture a frame of it either way, and the
 * switch left a gap of 82 ms (RTX 5060 Ti); off after 10 s without or longer (light_on), and only while the
 * light pictures wait for next to nothing: on a GPU still full the hybrid's would be late again. 1: it was switched on just now. APKLAYER_FRAMEGEN_LIGHT=0: never, 1: always */
static int fgc_light(struct fgwin *fg, long long t, int n, int late, int miss)
{
    static int env = -2;
    if (env == -2) { const char *e = getenv("APKLAYER_FRAMEGEN_LIGHT"); env = e && *e ? atoi(e) != 0 : -1; }
    double room = fgc_room_us(fg);
    int over = late * 100 > n * FG_LIGHT_LATE;
    /* behind other work, or refreshes are lost, or there are fewer pictures already. Else its own work alone passes room: a slow GPU's pictures end in the slack, and make their refresh */
    int waits = fg->first_us >= FG_LIGHT_OWN * fg->own_us || (over && miss) || fg->back;
    fg->busy = waits && fg->first_us >= (fg->busy ? room * 0.7 : room);  /* the search for small objects is left out meanwhile */
    int was = fg->light, bad = (over || fg->first_us > 0.9 * fg->app_us) && waits && fg->first_us >= room && (was || fg->first_us < FG_LIGHT_BOUND * fg->app_us);
    if (env >= 0 || !fg->can_light) fg->light = env == 1;
    else if (bad) {
        light_on(fg, t);
    } else if (was && t >= fg->light_until && fg->first_us < room + fmax(0, fg->own_us > 0 ? fg->own_us : fg->gpu_us)) { fg->light = 0; fg->light_try = t; }  /* its own GPU time is no wait: a slow GPU never came back. That of a pair's first, which finds the motion: the mean of all pictures is less */
    if (fg->light != was && fgc_debug())
        fprintf(stderr, "[shell] %s: framegen: %d of %d pictures late or missed, a pair's first done in %.1f ms (its own work %.1f): %s pictures\n", fg->w->title, late, n, fg->first_us / 1000, fg->own_us / 1000, fg->light ? "cheaper" : "full");
    return fg->light > was;
}

/* the GPU cannot draw the pictures in time (over 30 % of a second's were late or never came): drawing them all anyway kept it full, the game waited behind them and every
 * picture came late (fgsim, 30 fps on 180 Hz, 10 ms a pair's first picture and 5.5 the others: 207 holds a 10 s, 42 ms more latency). So a picture every refresh more,
 * evenly spaced, down to two a frame. Tried finer again after 10 s, twice as long each time that fails within 3 s (at most 60 s). It goes by the refreshes
 * missed, not by GPU times (those of a fence hold the wait behind the game), and it neither pauses nor changes the pictures. */
void fgc_backoff(struct fgwin *fg, double r)
{
    long long t = now_ms();
    if (!fg->due_ms || t - fg->due_ms > 3 * FG_LATE_WIN_MS) { fg->due_ms = t; fg->due = fg->due_late = fg->due_miss = 0; return; }  /* the first, or after a gap */
    if (t - fg->due_ms < FG_LATE_WIN_MS) return;
    int n = fg->due, late = fg->due_late, miss = fg->due_miss;
    fg->due_ms = t; fg->due = fg->due_late = fg->due_miss = 0;
    if (n < 15 || fgc_light(fg, t, n, late, miss)) return;
    int was = fg->back;
    /* the first second has the start in it: a game of 40 ms a frame that fills the GPU (144 Hz x4) had 27 to 32 % late then, 15 to 25 % later: one start in three gave 72 pictures/s, not 117 */
    const int most = fg->due_wins++ ? 30 : FG_LATE_START;
    if (late * 100 > n * most) {
        if (fg->stride_k + 1 > r / 2 + 0.1) { if (fg->back) fg->back_until = t + fg->back_s * 1000LL; return; }  /* two pictures a frame already */
        fg->back_s = fg->back_try && t - fg->back_try < 3000 ? (fg->back_s * 2 > 60 ? 60 : fg->back_s * 2) : fg->back_s && fg->back > 1 ? fg->back_s : 10;
        fg->back = fg->stride_k + 1;
        fg->back_until = t + fg->back_s * 1000LL;
    } else if (fg->back > 1 && t >= fg->back_until && late * 10 < n) {
        fg->back = fg->stride_k - 1;
        if (fg->back <= fg->stride_b) fg->back = 0;
        fg->back_try = t; fg->back_until = t + fg->back_s * 1000LL;
    }
    if (fg->back != was && fgc_debug())
        fprintf(stderr, "[shell] %s: framegen: %d of %d pictures late or missed: a new one every %d refreshes at least\n", fg->w->title, late, n, fg->back > 1 ? fg->back : 1);
}

/* where the committed picture sits on the app's clock (its pair's arrivals), against where it should (one refresh further a refresh): a still moved
 * less than a quarter of that (a frame not here yet, a picture shown twice), a skip more than 1.75 (a refresh lost) */
void fgc_stats_motion(struct fgwin *fg, double pos, long long idx)
{
    if (!fgc_debug()) return;
    if (fg->st_pos > 0 && idx > fg->st_idx && idx - fg->st_idx < 8) {
        double r = (pos - fg->st_pos) / ((double)(idx - fg->st_idx) * fgc_period_us(fg));
        if (r < 0.25) fg->st_still++;
        else if (r > 1.75) fg->st_skip++;
    }
    fg->st_pos = pos; fg->st_idx = idx;
}

/* the time between new pictures on screen (repeats excluded), logged every 10 s; misses: refreshes whose picture was not drawn in time */
void fgc_stats_picture(struct fgwin *fg, long long now)
{
    if (!fgc_debug()) return;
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
    fprintf(stderr, "[shell] %s: framegen: app %.1f fps (median %.2f ms), %.1f pictures/s, %ld repeats, %ld holds (waiting for a late frame), %ld late pictures, %ld redrawn, motion %ld stills %ld skips, "
            "picture interval avg %.2f ms sd %.2f max %.2f, refresh %.2f ms, margin %.2f ms, GPU %.2f ms a picture, a pair's first done in %.2f ms (dev %.2f), drawn %d ahead, %ld frames still, x%d, a picture every %d refreshes\n",
            fg->w->title, fg->st_app / secs, fg->app_us / 1000.0, fg->st_draw / secs, fg->st_repeat, fg->st_hold, fg->st_miss, fg->st_redraw, fg->st_still, fg->st_skip, avg, sd, fg->st_max,
            fgc_period_us(fg) / 1000.0, fg->margin_s / 1000.0, fg->gpu_us / 1000.0, fg->lat_us / 1000.0, fg->lat_dev / 1000.0, fg->depth, fg->st_calm, fg->n, fg->stride_k);
    fg->st_t0 = now; fg->st_calm = fg->st_app = fg->st_draw = fg->st_repeat = fg->st_hold = fg->st_miss = fg->st_redraw = fg->st_still = fg->st_skip = 0; fg->st_sum = fg->st_sum2 = fg->st_max = 0;
}
#endif
