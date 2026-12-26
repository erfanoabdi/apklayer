/* fgsim (tests/bench/fgsim/run.sh): the real framegen.c + framegen_clock.c on a simulated clock. A display (SIM_HZ, a commit shows at the next refresh, then its frame callback),
 * a GPU (a pair's first picture SIM_FIRST ms, others SIM_OTHER ms), a game (SIM_MODE steady|combat) whose content moves with its own clock.
 * Per refresh: the content time on screen. Prints holds (stills: no motion), jumps (skips: more than 2 refreshes of motion), judder (mean |step - period| / period),
 * the latency (display - content), all outside the game's own hitches; and the main loop's wakeups (frame callbacks, app frames, watched fences, timeouts) and
 * the commits, a second. SIM_GAME (gpu.h): a game that shares the GPU instead, and a line of its figures. SIM_MODE=burst: a few frames, then an idle gap; prints how long each burst's last frame took to the screen instead. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <poll.h>
#include <unistd.h>
#include <sys/syscall.h>
#include <stdarg.h>
#include <linux/sync_file.h>
#include "framegen_int.h"

static double vt;  /* us */
int clock_gettime(clockid_t c, struct timespec *ts) { (void)c; long long u = (long long)vt; ts->tv_sec = u / 1000000; ts->tv_nsec = (u % 1000000) * 1000; return 0; }
long long now_ms(void) { return (long long)(vt / 1000); }

/* fences: fd 1000 + n, done at fdone[n] */
#define NF 100000
static double fdone[NF]; static int nfence; static char watched[NF];
int ioctl(int fd, unsigned long rq, ...)  /* SYNC_IOC_FILE_INFO: when the fence signalled */
{
    va_list ap; va_start(ap, rq); struct sync_file_info *si = va_arg(ap, struct sync_file_info *); va_end(ap);
    if (rq != SYNC_IOC_FILE_INFO || fd < 1000 || getenv("SIM_NOSTAMP")) return -1;
    si->num_fences = 1; si->status = vt >= fdone[fd - 1000];
    ((struct sync_fence_info *)(uintptr_t)si->sync_fence_info)->timestamp_ns = (uint64_t)(fdone[fd - 1000] * 1000);
    return 0;
}
int poll(struct pollfd *p, nfds_t n, int to)
{
    int r = 0;
    for (nfds_t i = 0; i < n; i++) {
        p[i].revents = 0;
        if (p[i].fd >= 1000 && p[i].fd - 1000 < NF) { if (vt >= fdone[p[i].fd - 1000] || to > 0) { p[i].revents = POLLIN; r++; } }
    }
    return r;
}
int close(int fd) { if (fd >= 1000) return 0; return (int)syscall(SYS_close, fd); }

/* the work: pictures drawn, their GPU ms, those that were never committed (dropped or passed over), a pair's motion estimated, commits,
 * late pictures (not drawn at the callback before their refresh) and those that missed the refresh itself */
static long nready, nd, npairs, ncopies, nunshown, ncommit, nlate, nmissed; static double gpu_ms, waste_ms;

static int app_free[16];
#include "gpu.h"

/* Wayland */
struct cbk { const struct wl_callback_listener *l; void *data; int live, committed; };
static struct cbk cbs[4096]; static int ncb;
static long wakes;
static double commit_t, latch_us, cb_late;  /* the last commit's time; SIM_LATCH, SIM_CB */
/* SIM_PROMPT ms: a compositor that had nothing to show at the last refresh takes a commit at once: its callback comes so long after it (hidden KWin: 0.5-2 ms), the picture
 * is on screen at the next refresh, and a commit made in between only at the one after */
static double prompt_us; static int idle_comp, taken; static double taken_ct, taken_pos; static int taken_plain;
static int commit_pending; static double pend_ct; static double iv_last, iv_sum, iv_sq; static long iv_n;  /* time between new pictures on screen */
static int surf_dummy;
uint32_t wl_proxy_get_version(struct wl_proxy *p) { (void)p; return 6; }
int wl_proxy_add_listener(struct wl_proxy *p, void (**impl)(void), void *data)
{
    long i = (long)p - 1; cbs[i].l = (const void *)impl; cbs[i].data = data; return 0;
}
void wl_proxy_destroy(struct wl_proxy *p) { long i = (long)p - 1; if (i >= 0 && i < 4096) cbs[i].live = 0; }
struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *p, uint32_t op, const struct wl_interface *iface, uint32_t ver, uint32_t flags, ...)
{
    (void)p; (void)ver; (void)flags;
    if (iface == &wl_callback_interface) {  /* wl_surface.frame */
        int i = ncb++ % 4096; cbs[i] = (struct cbk){ 0, 0, 1, 0 }; return (struct wl_proxy *)(long)(i + 1);
    }
    if (op == 6) { commit_pending = 1; commit_t = vt; ncommit++; }  /* wl_surface.commit: the picture on screen again */
    return NULL;
}
const struct wl_interface wl_callback_interface;

/* the GPU and the slots */
static double slot_ct[64]; static int slot_used[64];
static double buf_ct[16];
static double buf_pos[16], slot_pos[64], pend_pos, shown_pos, still_p;  /* SIM_STILL: the content moves for that many seconds, then stands still as long, and so on; its place */
static double pos_of(double ct) { double p = still_p * 1e6, k; if (p <= 0) return ct; k = floor(ct / (2 * p)); return k * p + fmin(ct - k * 2 * p, p); }
static double gpu_free, first_ms, other_ms, copy_ms, still_diff; static long n_probe;
static double light_x; static int lit; static double obj_ms; static int no_obj;  /* SIM_LIGHT: the hybrid's cheap pictures cost so much of the others (0: no hybrid) */
/* SIM_OBJ: ms of each full picture for the search for small objects, left out while busy */
static double load = 1, load_at, load_s; static long fail_at, fails;  /* SIM_LOAD, SIM_LOAD_AT, SIM_LOAD_S; SIM_FAIL, SIM_FAILS */
static int plain_next = -1, plain_on = -1;  /* the app buffer attached as it is: free again when another picture is on screen */
static int last_a = -9, last_b = -9;
static double shown_slot = -1;
static double slot_ms[64]; static int slot_new[64];
static int timed_on, timed_f = -1; static double timed_ms, timed_us = -1;  /* the GL timer: the last timed picture's fence and cost, the result read */
static double busy_ms, busy_per;  /* SIM_BUSY, SIM_BUSYP: another program's pass holds the GPU so long, so often */
static double past_busy(double t) { double d = busy_ms > 0 ? fmod(t, busy_per) : 0; return d < busy_ms ? t + busy_ms - d : t; }
static double pass_ms, next_arr;  /* SIM_PASS: the neural pass on the coming frame holds the GPU context so long before it arrives: no draw then */
static int draw(int a, int b, float t, int *slot, int *fresh, int *fence)
{
    if (pass_ms > 0 && vt < next_arr && vt >= next_arr - 1000 * pass_ms) return -3;
    if (fail_at && nd + 1 >= fail_at && fails > 0) { fails--; return -1; }
    int s = 0; while (s < 16 && slot_used[s]) s++;
    if (s == 16) return -2;
    slot_used[s] = 1; *slot = s; *fresh = 0;
    slot_ct[s] = a == b ? buf_ct[b] : buf_ct[a] + t * (buf_ct[b] - buf_ct[a]);
    slot_pos[s] = a == b ? buf_pos[b] : buf_pos[a] + t * (buf_pos[b] - buf_pos[a]);
    int copy = a == b, first = !copy && !(a == last_a && b == last_b); if (!copy) { last_a = a; last_b = b; }  /* one frame alone: no motion estimated */
    double ms = copy ? copy_ms : first ? first_ms : other_ms, start = past_busy(fmax(vt, gpu_free));
    if (vt >= 1e6 + load_at * 1e6 && vt < 1e6 + (load_at + load_s) * 1e6) ms *= load;
    if (!lit && !copy && !no_obj) ms += obj_ms;
    if (lit && !copy) ms *= light_x;
    if (!g_on) gpu_free = start + 1000 * ms;
    nd++; npairs += first; ncopies += copy; gpu_ms += ms; slot_ms[s] = ms; slot_new[s] = 1;
    fdone[nfence] = g_on ? 1e18 : gpu_free; *fence = 1000 + nfence++;
    if (timed_on) { if (timed_f >= 0 && vt >= fdone[timed_f]) timed_us = 1000 * timed_ms; timed_f = nfence - 1; timed_ms = ms; }  /* as gt_begin: the one before is read now */
    if (g_on) { g_submit(1, ms, *fence, 0, -2); }
    return 0;
}
int framegen_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence) { (void)s; (void)ow; (void)oh; return draw(a, b, t, slot, fresh, fence); }
int framegen_slots_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence) { (void)s; (void)ow; (void)oh; return draw(a, b, t, slot, fresh, fence); }
void framegen_set_pair(struct sharpen *s, long long a, long long b) { (void)s; (void)a; (void)b; }
int framegen_still_async(struct sharpen *s, int a, int b, int slots, int *fence)  /* the stillness probe: 0.2 ms behind the GPU's queue */
{
    (void)s; (void)slots; n_probe++; still_diff = buf_pos[a] != buf_pos[b];
    if (g_on) { fdone[nfence] = 1e18; *fence = 1000 + nfence++; g_submit(1, 0.2, *fence, 0, -1); return 0; }
    gpu_free = fmax(vt, gpu_free) + 200; fdone[nfence] = gpu_free; *fence = 1000 + nfence++;
    return 0;
}
double framegen_still_take(struct sharpen *s) { (void)s; return still_diff; }
int framegen_trace_ends(struct sharpen *s, long long *submitted, long long *ended) { (void)s; (void)submitted; (void)ended; return 0; }
void framegen_set_timed(struct sharpen *s, int on) { (void)s; timed_on = on; }
void framegen_set_window_only(struct sharpen *s, int on) { (void)s; no_obj = on; }
int framegen_set_light(struct sharpen *s, int on) { (void)s; lit = on && light_x > 0; return light_x > 0; }
double framegen_gpu_us(struct sharpen *s) { (void)s; double us = timed_us; timed_us = -1; return us; }
void sharpen_render_done(struct sharpen *s) { (void)s; }
void sharpen_slot_release(struct sharpen *s, int slot) { (void)s; if (slot >= 0 && slot != shown_slot) { slot_used[slot] = 0; if (slot_new[slot]) { nunshown++; waste_ms += slot_ms[slot]; slot_new[slot] = 0; } } }
int framegen_up_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, float sh, int *slot, int *fresh, int *fence) { (void)s; (void)ow; (void)oh; (void)sh; return draw(a, b, t, slot, fresh, fence); }
int sharpen_gave_up(struct sharpen *s, int ow, int oh) { (void)s; (void)ow; (void)oh; return 0; }
float sharpen_win_sharpness(const struct window *w) { (void)w; return 0.87f; }
int sharpen_slots_free(struct sharpen *s) { (void)s; int n = 0; for (int i = 0; i < 16; i++) n += !slot_used[i]; return n; }
static int fake;
struct sharpen *sharpen_win_sharpen(struct window *w) { (void)w; return (struct sharpen *)&fake; }
struct sharpen *sharpen_win_ready(struct window *w, int a, int b) { (void)w; (void)a; (void)b; return (struct sharpen *)&fake; }
int sharpen_win_own_pixels(const struct window *w, int bw, int bh, int ow, int oh) { (void)w; return bw == ow && bh == oh; }
int sharpen_win_buf_size(struct window *w, int buf, int *bw, int *bh) { (void)w; (void)buf; *bw = 1280; *bh = 720; return 0; }
int sharpen_win_commit_blend(struct window *w, int slot, int fresh, int ow, int oh)
{
    (void)w; (void)fresh; (void)ow; (void)oh;
    if (shown_slot >= 0 && shown_slot != slot) slot_used[(int)shown_slot] = 0;
    shown_slot = slot; slot_new[slot] = 0; ncommit++; commit_pending = 1; commit_t = vt; pend_ct = slot_ct[slot]; pend_pos = slot_pos[slot]; plain_next = -1;
    return 0;
}
int sharpen_win_busy(const struct window *w) { (void)w; return 0; }
void sharpen_win_ep_add(int fd) { watched[fd - 1000] = 1; }
void sharpen_win_ep_del(int fd) { watched[fd - 1000] = 0; }
void sharpen_win_trim(struct window *w) { (void)w; }
int framegen_release(struct sharpen *s, int off) { (void)s; (void)off; return 0; }
void sharpen_win_slot_unbind(struct window *w, int slot) { (void)w; (void)slot; }
void window_dmabuf_attach(struct window *w, int buf, const int32_t *d) { (void)w; (void)d; commit_pending = 1; commit_t = vt; pend_ct = buf_ct[buf]; pend_pos = buf_pos[buf]; plain_next = buf; }
void window_output_px(const struct window *w, int lw, int lh, int *ow, int *oh) { (void)w; (void)lw; (void)lh; *ow = 1280; *oh = 720; }
static int hz_mhz;
int window_refresh_mhz(const struct window *w) { (void)w; return hz_mhz; }
void window_dmabuf_release(struct window *w, int buf) { (void)w; app_free[buf] = 1; }

static double rnd(void) { return (rand() + 0.5) / ((double)RAND_MAX + 1); }
static double gauss(void) { return sqrt(-2 * log(rnd())) * cos(2 * M_PI * rnd()); }
/* SIM_STEPS: what each phase showed in its first second [0] and after it [1]; settled: ms after the step until the stride's last change */
struct phase { double fps, hz; long n; struct { double secs, longest, lat, jud, back_ms; long refr, pics, back; } p[2]; double settle, settle_max; long changes; };
static struct phase phs[16]; static int nphs;
static double env(const char *n, double d) { const char *e = getenv(n); return e ? atof(e) : d; }

int fgwin_timeout(struct window *w) __attribute__((weak));
void fgwin_rate(struct window *w, int buf) __attribute__((weak));
int main(void)
{
    srand((unsigned)env("SIM_SEED", 1));
    latch_us = 1000 * env("SIM_LATCH", 0); cb_late = env("SIM_CB", 0);
    still_p = env("SIM_STILL", 0); prompt_us = 1000 * env("SIM_PROMPT", 0);
    FILE *trace = getenv("SIM_TRACE") ? fopen(getenv("SIM_TRACE"), "w") : NULL;  /* the content's place on screen, per refresh */
    double hz = env("SIM_HZ", 120), per = 1e6 / hz, secs = env("SIM_SECS", 120);
    hz_mhz = (int)(env("SIM_SAYS", hz) * 1000);
    first_ms = env("SIM_FIRST", 4); other_ms = env("SIM_OTHER", 0.8); copy_ms = env("SIM_COPY", 0.3);
    light_x = env("SIM_LIGHT", 0); obj_ms = env("SIM_OBJ", 0); load = env("SIM_LOAD", 1); load_at = env("SIM_LOAD_AT", 4); load_s = env("SIM_LOAD_S", 4); fail_at = (long)env("SIM_FAIL", 0); fails = (long)env("SIM_FAILS", 1);
    pass_ms = env("SIM_PASS", 0); busy_ms = 1000 * env("SIM_BUSY", 0); busy_per = 1000 * env("SIM_BUSYP", 16.7);
    const char *mode = getenv("SIM_MODE") ? getenv("SIM_MODE") : "combat";
    static struct window win; strcpy(win.title, "sim"); win.configured = 1; win.surface = (struct wl_surface *)&surf_dummy; win.w = 1280; win.h = 720; win.plain_buf = -1;
    for (int i = 0; i < 16; i++) app_free[i] = 1;
    /* the game: content time c advances by its frame time; the frame arrives render ms after its content time */
    double c = 1e6, fps = 25, next_c = 0, next_vs = 1e6 + per;
    int buf = 0, bufs = (int)env("SIM_BUFS", 8), burst = !strcmp(mode, "burst"), bn = (int)env("SIM_BN", 2), bi = 0;  /* bi: the frames of this burst so far */
    double pj = env("SIM_PJ", 0) * 1e6, next_pj = 1e6 + pj;
    double cj = env("SIM_CJ", 0) * 1000, cjn = 0, grid = next_vs, skip = env("SIM_SKIP", 0) / 100;  /* the compositor composes (takes the commit, calls back) this unevenly round its refreshes; SIM_SKIP: and not at all for some */
    double step_s = env("SIM_STEP_S", 8) * 1e6, step_t = 1e18, step_chg = 0, step_new = 0, step_ct = -1; long nstp = 0; int stride_was = 0;  /* the current step's start, its last stride change, new picture */
    for (char *q = getenv("SIM_STEPS"); q && *q && nphs < 16; nphs++) {  /* fps[@hz],... */
        phs[nphs].fps = strtod(q, &q); phs[nphs].hz = *q == '@' ? strtod(q + 1, &q) : hz; if (*q == ',') q++;
    }
    struct phase *ph = phs;
    if (nphs) { mode = "steps"; step_t = 1e6 + step_s; hz = ph->hz; per = 1e6 / hz; hz_mhz = (int)(env("SIM_SAYS", hz) * 1000); }
    #define STEP_END() do { ph->n++; ph->settle += step_chg / 1000; ph->settle_max = fmax(ph->settle_max, step_chg / 1000); } while (0)
    double walk = env("SIM_WALK", 0), wfps = env("SIM_FPS", 30);  /* the rate wanders between SIM_FPS and SIM_FPS2 by so much (of itself) a second; SIM_HITCH: frames 50 ms longer a second */
    double alt = env("SIM_ALT", 0) * 1e6;  /* SIM_FPS2 for so long after SIM_FPS for as long, in turn */
    double b_c = -1, b_arr = 0, b_max = 0; long nburst = 0, nslow = 0;  /* the last burst's last frame until it is on screen */
    #define BURST_END() do { double d = (vt - b_arr) / 1000; nburst++; nslow += d > 100; b_max = fmax(b_max, d); b_c = -1; } while (0)
    long nrefr_l = 0, nlight = 0, nbusy = 0; int nlsw = 0, was_light = 0;  /* SIM_LIGHT: refreshes with the cheap pictures on */
    int nback = 0, was_back = 0, nfast = 0, was_fast = 0;
    vt = 1e6;
    #define NEWFRAME() do { double dt; \
        if (burst) { if (bi == bn) bi = 0; dt = bi++ ? 1000 * env("SIM_BD", 8) : 1e6 * env("SIM_GAP", 3) * (0.8 + 0.4 * rnd()); } \
        else if (walk > 0) { wfps = fmin(env("SIM_FPS2", 30), fmax(env("SIM_FPS", 30), wfps * exp(walk * gauss() / sqrt(wfps)))); dt = 1e6 / wfps * (1 + env("SIM_DJ", 0.02) * gauss()); if (rnd() < env("SIM_HITCH", 0) / wfps) dt += 50000; } \
        else if (nphs || !strcmp(mode, "steady")) dt = 1e6 / (nphs ? ph->fps : alt > 0 && fmod(c - 1e6, 2 * alt) >= alt ? env("SIM_FPS2", 30) : env("SIM_FPS", 30)) * (1 + env("SIM_DJ", 0.02) * gauss()); \
        else { fps += 0.3 * gauss(); fps = fmin(30, fmax(18, fps)); dt = 1e6 / fps * exp(env("SIM_SIG", 0.18) * gauss()); \
               double u = rnd(); if (u < 0.03) dt += 30000 + 50000 * rnd(); else if (u < 0.033) dt += 300000; } \
        next_c = c + dt; next_arr = next_c + 1000 * (env("SIM_RENDER", 15) + env("SIM_RJ", burst ? 0 : 2) * fabs(gauss())); next_arr = past_busy(next_arr); } while (0)
    #define FIRE() do { int fire[64], nfi = 0; for (int i = 0; i < 4096 && nfi < 64; i++) if (cbs[i].live && cbs[i].l) fire[nfi++] = i; \
                for (int k = 0; k < nfi; k++) { int i = fire[k]; if (!cbs[i].live) continue; cbs[i].live = 0; if (!k) wakes++; cbs[i].l->done(cbs[i].data, (struct wl_callback *)(long)(i + 1), 0); } } while (0)
    double cb_t = 1e18;
    g_init(secs);
    static double lag_t[200000], lag[200000]; long nlag = 0, newp = 0, nref = 0;  /* SIM_GAME: refresh time, display - content; new pictures, refreshes */
    if (g_on) next_arr = 1e18; else NEWFRAME();
    double shown_ct = 0, last_ct = -1, last_hitch = 0;
    long nbackw = 0; double backw = 0;  /* the content went back in time */
    int was_late = 0; long refreshes = 0, holds = 0, jumps = 0, nstep = 0; double jud = 0; double lats[200000]; int nl = 0;
    int fbase = 0;  /* the fences before it are long done */
    while (vt < 1e6 + secs * 1e6) {
        double fence_t = 1e18;
        while (fbase < nfence && !watched[fbase] && fdone[fbase] < vt - 2e6) fbase++;
        for (int i = fbase; i < nfence; i++) if (watched[i] && fdone[i] < fence_t) fence_t = fmax(vt, fdone[i]);  /* watched after it signalled: now */
        int to = fgwin_timeout ? fgwin_timeout(&win) : -1;  /* as sharpen_win_timeout hands it to poll */
        double wake_t = to < 0 ? 1e18 : vt + to * 1000.0;
        double t = fmin(fmin(fmin(next_vs, wake_t), fmin(next_arr, fence_t)), cb_t);
        if (g_on) {  /* the GPU's and the game's events come first */
            double gd = g_due(bufs), ge = fmin(run_end, gd);
            if (go_n) next_arr = fmax(vt, g_out[go_h].at);
            t = fmin(t, next_arr);
            if (ge <= t && (!go_n || g_out[go_h].at > ge)) { vt = ge; if (run_end <= gd) g_step(); else g_game(bufs); continue; }
        }
        vt = t;
        if (t != next_vs && t != cb_t) wakes++;
        if (vt >= step_t) {  /* the next phase: the game's rate, the display's */
            if (nstp >= nphs) STEP_END();  /* the first round is the start-up */
            ph = &phs[++nstp % nphs]; step_t += step_s; step_chg = 0;
            if (ph->hz != hz) { hz = ph->hz; per = 1e6 / hz; hz_mhz = (int)(env("SIM_SAYS", hz) * 1000); }
        }
        if (nphs && win.fg && win.fg->stride_k != stride_was) { stride_was = win.fg->stride_k; step_chg = vt - (step_t - step_s); if (nstp >= nphs) ph->changes++; }
        if (t == cb_t) { FIRE(); cb_t = 1e18; }
        else if (t == next_arr) {
            int b = -1;
            if (g_on) { b = g_out[go_h].buf; next_c = g_out[go_h].ct; go_h = (go_h + 1) % GJ; go_n--; }
            else for (int k = 0; k < bufs; k++) { int j = (buf + k) % bufs; if (app_free[j]) { b = j; break; } }
            if (b < 0 && burst) { next_arr = vt + 500; goto polled; }  /* the app waits for a buffer */
            if (next_c - c > 150000) last_hitch = next_arr;
            c = next_c;
            if (b < 0) { fprintf(stderr, "no free app buffer\n"); b = buf; }
            buf = (b + 1) % bufs; app_free[b] = 0; buf_ct[b] = c; buf_pos[b] = pos_of(c);
            if (fgwin_rate) fgwin_rate(&win, b);
            if (win.fg) { nfast += win.fg->fast != was_fast; was_fast = win.fg->fast; }
            if (!fgwin_frame(&win, b)) { app_free[b] = 1; commit_pending = 1; commit_t = vt; pend_ct = c; pend_pos = buf_pos[b]; }
            if (b_c >= 0) BURST_END();  /* not shown before the next burst */
            if (burst && bi == bn) { b_c = c; b_arr = vt; }
            if (g_on) next_arr = 1e18;
            else { NEWFRAME(); next_arr = fmax(next_arr, vt); }
        } else if (t == next_vs) {
            grid += per; next_vs = grid;
            if (cj > 0) { cjn = 0.5 * cjn + 0.87 * cj * gauss(); next_vs = fmax(vt + 0.05 * per, grid + fmax(-0.9 * per, fmin(0.9 * per, cjn))); }
            if (win.fg) { nrefr_l++; nlight += win.fg->light; nbusy += win.fg->light || win.fg->busy; nlsw += win.fg->light != was_light; was_light = win.fg->light; }
            if (pj > 0 && vt >= next_pj) { grid += per / 2; next_vs += per / 2; next_pj += pj; }  /* the display's phase jumps */
            /* held although ready: a picture due by this refresh was drawn a ms before it, and an older one is on screen */
            if (win.fg && vt > 3e6 && win.fg->vs_us > 0) for (int i = 0; i < win.fg->nq; i++) {
                struct fgpic *q = &win.fg->q[i]; double due = win.fg->vs_us + (double)(q->idx - win.fg->vs_n) * per, ct = taken ? taken_ct : commit_pending ? pend_ct : shown_ct;
                if (due <= vt + per / 4 && (q->fence < 0 || fdone[q->fence - 1000] <= vt - 1000) && slot_ct[q->slot] > ct + 100) { nready++; break; }
            }
            if (win.fg && win.fg->late && !commit_pending) nmissed++;  /* a late picture that did not make its refresh either */
            idle_comp = !commit_pending && !taken;
            if (taken) { taken = 0; shown_ct = taken_ct; shown_pos = taken_pos; if (plain_on >= 0 && plain_on != taken_plain) app_free[plain_on] = 1; plain_on = taken_plain; }
            else if (commit_pending && commit_t <= vt - latch_us && !(skip > 0 && rnd() < skip)) { shown_ct = pend_ct; shown_pos = pend_pos; commit_pending = 0;
                if (plain_on >= 0 && plain_on != plain_next) app_free[plain_on] = 1;
                plain_on = plain_next;
                if (b_c >= 0 && shown_ct == b_c) BURST_END();
                cb_t = vt; if (cb_late > 0) cb_t += fmin(0.9 * per, 1000 * cb_late * fabs(gauss()));
                if (cb_t <= vt) { FIRE(); cb_t = 1e18; }
            }
            if (vt > 3e6 && last_ct >= 0) {
                refreshes++;
                double step = shown_ct - last_ct;
                if (step < 0) { nbackw++; backw = fmax(backw, -step / 1000); }
                int hitch = vt - last_hitch < 600000;
                if (!hitch) {
                    if (step < 0.2 * per) holds++;
                    else if (step > 2.0 * per) jumps++;
                    jud += fabs(step - per) / per; nstep++;
                    if (nl < 200000) lats[nl++] = vt - shown_ct;
                }
            }
            if (nphs && nstp >= nphs) {
                int late = vt - (step_t - step_s) >= 1e6; double d = shown_ct - step_ct;
                ph->p[late].refr++; ph->p[late].secs += per / 1e6; ph->p[late].lat += (vt - shown_ct) / 1000;
                if (d < 0) { ph->p[late].back++; ph->p[late].back_ms = fmax(ph->p[late].back_ms, -d / 1000); }
                if (d) {  /* a new picture: how far its motion is off the time the last one stood */
                    ph->p[late].pics++;
                    if (step_new > 0) { ph->p[late].longest = fmax(ph->p[late].longest, (vt - step_new) / 1000); ph->p[late].jud += fabs(d - (vt - step_new)) / 1000; }
                    step_new = vt;
                }
            }
            step_ct = shown_ct;
            if (g_on && vt > 3e6 && last_ct >= 0 && nlag < 200000) { lag_t[nlag] = vt; lag[nlag++] = vt - shown_ct; nref++; newp += shown_ct != last_ct; }
            if (vt > 3e6 && last_ct >= 0 && vt - last_hitch >= 600000) {
                if (shown_ct != last_ct) { if (iv_last > 0) { double d = (vt - iv_last) / 1000; iv_sum += d; iv_sq += d * d; iv_n++; } iv_last = vt; }
            } else iv_last = 0;
            if (trace) fprintf(trace, "%.0f %.0f\n", vt, shown_pos);
            last_ct = shown_ct;
        }
    polled:
        fgwin_poll(&win);
        if (prompt_us > 0 && idle_comp && commit_pending) { idle_comp = commit_pending = 0; taken = 1; taken_ct = pend_ct; taken_pos = pend_pos; taken_plain = plain_next; cb_t = vt + prompt_us; }
        if (win.fg) { nback += win.fg->back > was_back; was_back = win.fg->back; }
        int late = win.fg && win.fg->late;
        nlate += late && !was_late; was_late = late;
    }
    if (burst) {
        printf("burst %.0f Hz: %ld bursts of %d, last frame on screen after at most %.1f ms, %ld over 100 ms\n", hz, nburst, bn, b_max, nslow);
        return 0;
    }
    int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
    qsort(lats, nl, sizeof(double), cmpd);
    printf("%s %.0f Hz: refreshes %ld, holds %.1f/10s, jumps %.1f/10s, judder %.3f, latency p50 %.1f ms p95 %.1f ms, wakeups %.1f/s, commits %.1f/s\n", mode, hz, refreshes,
           holds * 10.0 / secs, jumps * 10.0 / secs, jud / nstep, lats[nl / 2] / 1000, lats[nl * 95 / 100] / 1000, wakes / secs, ncommit / secs);
    printf("  new pictures: every %.2f ms, sd %.2f, backwards %.2f/10s (at most %.1f ms)\n", iv_sum / iv_n, sqrt(fmax(0, iv_sq / iv_n - iv_sum / iv_n * (iv_sum / iv_n))), nbackw * 10 / secs, backw);
    printf("  per 10 s: drawn %.1f (%.1f pairs estimated, %.1f copies), never shown %.1f, GPU %.1f ms (%.1f never shown), late %.1f (%.1f missed the refresh), commits %.1f, stillness probes %.1f\n",
           nd * 10 / secs, npairs * 10 / secs, ncopies * 10 / secs, nunshown * 10 / secs, gpu_ms * 10 / secs, waste_ms * 10 / secs, nlate * 10 / secs, nmissed * 10 / secs, ncommit * 10 / secs, n_probe * 10 / secs);
    if (g_on) {  /* unsteady: how far the content on screen lies off an even motion, rms ms: its lag behind the display against the mean lag of the half second round it */
        double sum = 0, sq = 0, s2 = secs - 2; long a = 0, b = 0;
        for (long i = 0; i < nlag; i++) {
            while (b < nlag && lag_t[b] < lag_t[i] + 2.5e5) sum += lag[b++];
            while (lag_t[a] < lag_t[i] - 2.5e5) sum -= lag[a++];
            double d = lag[i] - sum / (b - a); sq += d * d;
        }
        qsort(waits, nwait, sizeof(double), cmpd);
        printf("  game: %.2f fps, new pictures %.2f/s, unsteady %.3f ms, GPU busy %.1f %% (ours %.1f %%), a draw waited p50 %.1f ms p95 %.1f ms, held although ready %.1f/10s, pacing on %.2f ms\n", g_frames / s2, newp / s2, sqrt(sq / nlag) / 1000,
               (busy[0] + busy[1]) / secs / 1e4, busy[1] / secs / 1e4, nwait ? waits[nwait / 2] / 1000 : 0, nwait ? waits[nwait * 95 / 100] / 1000 : 0,
               nready * 10 / secs, win.fg ? fgc_period_us(win.fg) / 1000 : 0);
    }
    if (light_x > 0 && nrefr_l) printf("  cheap %.1f %% of the time (%d switches, last %s), no search for small objects %.1f %%\n", nlight * 100.0 / nrefr_l, nlsw, was_light ? "on" : "off", nbusy * 100.0 / nrefr_l);
    for (int i = 0; i < nphs; i++) {
        ph = &phs[i];
        printf("  %5.1f fps on %3.0f Hz: stride settled after %4.0f ms (at most %.0f), %.1f changes a phase;", ph->fps, ph->hz, ph->settle / ph->n, ph->settle_max, (double)ph->changes / ph->n);
        for (int k = 0; k < 2; k++) printf(" %s: %.1f pictures/s, longest %.1f ms, motion off by %.2f ms, latency %.1f ms, backwards %.2f/s (%.1f ms)%s", k ? "then" : "first second", ph->p[k].pics / ph->p[k].secs,
            ph->p[k].longest, ph->p[k].jud / ph->p[k].pics, ph->p[k].lat / ph->p[k].refr, ph->p[k].back / ph->p[k].secs, ph->p[k].back_ms, k ? "\n" : ";");
    }
    printf("  back-offs %d, at the end a picture every %d refreshes, %d switches to or from the game's own frames\n", nback, win.fg ? win.fg->stride_k : 0, nfast);
    return 0;
}
