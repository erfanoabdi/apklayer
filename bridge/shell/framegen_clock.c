/* Frame generation's clocks (apklayer patch; framegen_int.h): the app's (median inter-arrival, cur's arrival smoothed onto it), the display's (the refresh
 * grid locked to the frame callbacks, the measured rate for virtual displays), the margin the timeline runs behind the arrivals, the stride, and the
 * pacing line in shell.log. Split from framegen.c, which keeps the queue of pictures and their lifetimes. */
#include <math.h>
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

/* the compositor's real repaint interval: the median of the last 32 callback intervals. A virtual display (Sunshine's, a dummy plug, a nested
 * compositor) may report another rate than it is redrawn at; the pacing grid needs the real one */
void fgc_measure_refresh(struct fgwin *fg, long long now)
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

/* the app's clock: median inter-arrival over the ring, and cur's arrival smoothed onto it (a gap over half a second restarts both) */
void fgc_track(struct fgwin *fg, long long now)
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
        /* a picture is committed at the callback of the refresh before the one that shows it, so its draw has the margin less one refresh: the margin is the draw
         * (submit to done) plus two deviations plus that refresh. Navi 14 and UHD 630 (glbench 30 fps on 60 Hz, 1920x1080, first picture 13-15 ms): 275 late pictures
         * a 10 s with the draw alone and 0.6 of a frame as the cap, 70-77 with this (margin 38-42 ms, ~20 ms more latency); the cap yields to it up to three refreshes */
        double lt = fg->lat_us + 2.0 * fg->lat_dev + 500.0 + per;
        tgt = fmax(tgt, lt);
        cap = fmax(cap, fmin(3.0 * per, lt));
    }
    tgt = fmin(cap, tgt);
    fg->margin_s = fg->margin_s <= 0 ? tgt : fg->margin_s + (tgt - fg->margin_s) * (tgt > fg->margin_s ? 0.3 : 0.03);
    return fg->margin_s;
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

/* the refreshes without a new picture may go by without a commit: once the refresh is measured and is the output's own. After 1000 of them 48 refreshes are
 * committed again, whose callbacks measure it anew (measure_refresh needs one a refresh) */
int fgc_may_sleep(struct fgwin *fg)
{
    if (fg->vs_us <= 0 || fg->cb_n < 16 || fg->per_cnt || fg->per_said) return 0;
    if (++fg->slept > 1048) fg->slept = 0;
    return fg->slept <= 1000;
}

/* asleep: when to commit the next queued picture, half a ms after the refresh before its own (where a frame callback would have come); nothing queued: now */
long long fgc_wake_us(struct fgwin *fg)
{
    return fg->nq ? (long long)(fg->vs_us + (double)(fg->q[0].idx - 1 - fg->vs_n) * fgc_period_us(fg)) + 500 : 0;
}

/* a picture's GPU time, measured for the pacing line (every picture is drawn: the app shares the GPU with them) */
void fgc_lat_measure(struct fgwin *fg, double us)
{
    if (us <= 0 || us > 50000) return;  /* a hung GPU's second is no sample */
    if (fg->lat_us <= 0) { fg->lat_us = us; fg->lat_dev = us / 4; return; }
    fg->lat_dev = 0.9 * fg->lat_dev + 0.1 * fabs(us - fg->lat_us);
    fg->lat_us = 0.9 * fg->lat_us + 0.1 * us;
}

void fgc_gpu_measure(struct fgwin *fg, double us)
{
    if (us <= 0 || us > 1e6) return;
    fg->gpu_us = fg->gpu_us <= 0 ? us : 0.9 * fg->gpu_us + 0.1 * us;
}

/* refreshes per new picture for r refreshes per app frame: at least the multiplier n of pictures a frame (FG_MAX: every refresh).
 * Where r is (nearly) whole the stride divides it, so every app frame gets the same number of evenly spaced pictures: 9
 * refreshes x4 -> stride 1 (9 pictures), not 2 (4.5: 2, 2, 2, 2, 1 refreshes). The median frame time jitters (+-0.3 refreshes at 20 fps), so the
 * whole number locks with hysteresis and a new stride waits two app frames: simulated at 20-60 fps on 120-180 Hz with +-1.5 ms arrival jitter,
 * the stride flipped every few frames before, now a few times a minute at most (30 fps on 144 Hz, r = 4.8, the worst case). */
int fgc_pick_stride(struct fgwin *fg, double r)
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
    return stride;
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
            "picture interval avg %.2f ms sd %.2f max %.2f, refresh %.2f ms, margin %.2f ms, GPU %.2f ms a picture, a pair's first done in %.2f ms (dev %.2f), drawn %d ahead, %ld frames still, %s%d\n",
            fg->w->title, fg->st_app / secs, fg->app_us / 1000.0, fg->st_draw / secs, fg->st_repeat, fg->st_hold, fg->st_miss, fg->st_redraw, fg->st_still, fg->st_skip, avg, sd, fg->st_max,
            fgc_period_us(fg) / 1000.0, fg->margin_s / 1000.0, fg->gpu_us / 1000.0, fg->lat_us / 1000.0, fg->lat_dev / 1000.0, fg->depth, fg->st_calm, fg->n >= FG_MAX ? "max " : "x", fg->n >= FG_MAX ? 0 : fg->n);
    fg->st_t0 = now; fg->st_calm = fg->st_app = fg->st_draw = fg->st_repeat = fg->st_hold = fg->st_miss = fg->st_redraw = fg->st_still = fg->st_skip = 0; fg->st_sum = fg->st_sum2 = fg->st_max = 0;
}
#endif
