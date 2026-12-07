/* APKLAYER_SHELL_PERF=1: the shell thread's own cost, logged every 5 s while something happens: how long each main-loop turn kept the thread busy
 * (poll's return to the next poll: what input and every other window wait behind), and the pointer motion events sent to apps. A measuring aid. */
#include <time.h>
#include "shell.h"

static int on = -1;
static double t_begin, t_report, busy_sum, busy_max;
static long turns, slow, motions, motions_in, filt_n;
static double filt_sum, filt_max;

static double now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e6 + (double)t.tv_nsec / 1e3;
}

static int enabled(void)
{
    if (on < 0) { const char *e = getenv("APKLAYER_SHELL_PERF"); on = e && !strcmp(e, "1"); }
    return on;
}

void perf_turn_begin(void)
{
    if (enabled()) t_begin = now_us();
}

void perf_turn_end(void)
{
    if (!enabled() || t_begin == 0) return;
    double t = now_us(), d = t - t_begin;
    turns++;
    busy_sum += d;
    if (d > busy_max) busy_max = d;
    if (d > 4000) slow++;
    if (t_report == 0) t_report = t;
    if (t - t_report < 5e6) return;
    fprintf(stderr, "[shell] perf: %ld turns in %.1f s, busy avg %.3f ms, max %.2f ms, %ld over 4 ms; pointer motion %ld in, %ld sent (%.0f/s); "
            "render filter on this thread: %ld frames, avg %.3f ms, max %.2f ms\n",
            turns, (t - t_report) / 1e6, turns ? busy_sum / turns / 1000 : 0, busy_max / 1000, slow, motions_in, motions, motions / ((t - t_report) / 1e6),
            filt_n, filt_n ? filt_sum / filt_n / 1000 : 0, filt_max / 1000);
    t_report = t;
    turns = slow = motions = motions_in = filt_n = 0;
    busy_sum = busy_max = filt_sum = filt_max = 0;
}

/* the render filter's time on the main thread for one frame (sharpen_win_show: the passes, and before the async pass the GPU wait) */
double perf_now(void) { return enabled() ? now_us() : 0; }
void perf_filter(double t0) { if (enabled() && t0 > 0) { double d = now_us() - t0; filt_n++; filt_sum += d; if (d > filt_max) filt_max = d; } }

void perf_motion(int sent) { if (enabled()) { if (sent) motions++; else motions_in++; } }
