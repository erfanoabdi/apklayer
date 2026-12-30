/* Frame generation (apklayer patch): the present scheduler of the GLES pass (sharpen.c's framegen_render; the picture moves the content along the
 * pair's motion, sharpen_flow.c / ZeroFG). With a multiplier N (2, 4 or 6; the per-app setting or APKLAYER_FRAMEGEN) every refresh of the
 * window shows the picture at t between prev and cur, t being where that refresh's display time, one app frame and the margin back, falls between
 * prev's and cur's arrivals (each pair spans its own frames' arrivals: a long frame's motion is shown over its own length). The motion is spaced by time, not by a step count: a 30 fps app on 180 Hz gets six evenly spaced pictures, 50 fps on 180 Hz
 * (3.6 refreshes a frame) as well, and nothing is held for a leftover refresh or cut off when the next frame comes early (the stutter of the first,
 * step-count scheduler: 30 fps x4 on 180 Hz showed 1, 1, 1, 3 refreshes). Cost: one app frame of latency, as with every interpolating generator.
 *
 * N is a floor on the multiplier, met with even spacing: a new picture every `stride` refreshes, stride = floor(refreshes per app frame / N + 0.1)
 * (fgc_pick_stride), at least 1, counted on the refresh grid. 30 fps on 180 Hz: x4 shows 6 pictures a frame (every refresh),
 * x2 2 (every 3rd); an exact x4 (120 of 180 Hz: 1, 2, 1, 2 refreshes) would judder. Refreshes between new pictures re-commit the one on screen
 * (a damage-only commit, no draw) only while the refresh is being measured; else nothing is committed and the main loop's timeout wakes us at the refresh
 * before the next picture's (fgc_may_sleep, fgc_wake_us): the compositor does not repaint for nothing.
 *
 * Drawn ahead (2026-12-11): the pictures of a pair are drawn as soon as its frame is here, one per coming refresh up to the next frame (4 at 30 fps on
 * 120 Hz, 6 at 20 fps on 120 Hz, at most FG_AHEAD_MAX = 9), each with its own fence, and committed at their refreshes. Drawn one refresh ahead only,
 * a picture that waited behind the game's GPU work (Vega has no mid-job preemption) missed its refresh: Endfield on mp100 (30 fps, 120 Hz, max) got
 * 90 pictures a second, one refresh in four lost at each new pair. The display times do not move, so no latency is added. A new frame checks the
 * queue: a picture whose pair or t no longer fits the timeline is dropped (its slot goes back when its draw is done) and drawn again.
 * Pictures are drawn only for refreshes after the one the last commit shows at (c_idx): a frame that came between two callbacks drew a picture for
 * the refresh the last callback had committed already, and the next callback showed that stale picture whenever the new pair's first one was not
 * done (a still, then a skip, at every app frame: fgsim 200 / 110 per 10 s at 30 fps on 120 Hz -> 0; Crossy Road on 60 Hz 60-76 -> 33-48).
 *
 * A frame that comes a little late must not hold the picture for a refresh (and then jump): the timeline runs a margin L behind the arrivals (4 x the
 * measured arrival jitter + 1 ms, or a picture's draw and half a refresh (up to a whole one while pictures miss theirs), at most three refreshes, followed smoothly: fgc_margin_us), and while the newest frame is not due yet the pair before it (pp,
 * prev) goes on. So three app buffers are held at most, and an app buffer goes back only when no queued draw reads it any more.
 *
 * Clocks (framegen_clock.c; us, CLOCK_MONOTONIC): the refresh grid is locked to the compositor's frame callbacks (a skipped refresh is recognised; an error
 * moves the grid by an eighth), cur's arrival is smoothed onto the app's median frame interval (an error moves it by a quarter), so jitter barely moves t.
 *
 * Stillness: where nothing moves (a menu, dialogue, a paused game) no pictures are generated: a tiny probe (sharpen_still.c) compares the app's frames, every
 * 8th pair while things move, every pair once two in a row were still. A still pair shows its older frame until the newer one's time (still_begin). A pair is
 * held back only while its probe runs, and only in the still state: motion that starts is generated from its first pair on, on the same timeline.
 *
 * A game steady at twice the display's rate, or three or more times, needs no pictures: its own frames go the plain way (fgc_fast, fgwin_rate), without framegen's latency.
 *
 * GLES only: it rides the sharpen stage (sharpen_win.c), on a window whose render filter is ready and whose buffers are imported (sharpen_win_ready).
 * It never attaches an app dmabuf (always an output slot) and never waits on the GPU in the normal path: a refresh whose picture is not drawn yet commits
 * it when its fence signals (fgwin_poll); only such fences wake the main loop (watch), the others are looked at when the next refresh is. It falls back to the plain present on every edge: off, not ready, resize, suspended/turned window, all output
 * slots held with none of ours queued (-2), a draw failure (-1: off for this window, tried again after 2 s, then ever later: latch_off), a forgotten buffer, or no frame callback for a second (the watchdog).
 * Pacing statistics go to shell.log every 10 s (APKLAYER_FRAMEGEN_DEBUG=0: none). */
#include <math.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <poll.h>
#include <unistd.h>
#include <stdint.h>
#include "shell.h"

#ifdef HAVE_SHARPEN
#include "framegen_int.h"

/* a multiplier as it is used: 0 (off), 2, 4 or 6. 3 and max are gone (2026-12-23): where one is still stored or asked for it is 4, never fewer pictures */
static int whole_n(int n) { return n < 2 ? 0 : n == 2 || n == 6 ? n : 4; }

/* the env multiplier, read once: 0 = not set (unset, "1", non-numeric, < 2) */
static int framegen_n(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("APKLAYER_FRAMEGEN");
        v = whole_n(e ? (!strcmp(e, "max") ? 4 : atoi(e)) : 0);
    }
    return v;
}

static void give_back_app(struct window *w, int buf)
{
    if (buf < 0 || buf == w->plain_buf) return;            /* on screen as it is too (the frame framegen started from): the compositor's release gives it back */
    window_dmabuf_release(w, buf);
}

/* a picture leaves framegen: an app buffer goes back to the app, an output slot back to the filter's ring */
static void release_pic(struct fgwin *fg, int id)
{
    if (id < 0) return;
    if (fg->slots) { if (fg->s) sharpen_slot_release(fg->s, id); }
    else give_back_app(fg->w, id);
}

/* a draw still running (queued or dropped) reads picture id */
static int read_in_flight(const struct fgwin *fg, int id)
{
    if (fg->spb >= 0 && (fg->spa == id || fg->spb == id)) return 1;  /* the stillness probe */
    for (int i = 0; i < fg->nq; i++) if (!fg->q[i].ready && (fg->q[i].a == id || fg->q[i].b == id)) return 1;
    for (int i = 0; i < fg->nz; i++) if (fg->zq[i].a == id || fg->zq[i].b == id) return 1;
    return 0;
}

/* the pictures waiting to go back that no running draw reads any more (all of them: force) */
static void flush_rel(struct fgwin *fg, int force)
{
    for (int i = 0; i < fg->nrel; i++)
        if (force || !read_in_flight(fg, fg->rel[i])) { release_pic(fg, fg->rel[i]); fg->rel[i--] = fg->rel[--fg->nrel]; }
}

/* a picture leaves the blend: now, or once the draws that read it are done */
static void drop_app(struct fgwin *fg, int buf)
{
    if (buf < 0) return;
    if (read_in_flight(fg, buf) && fg->nrel < (int)(sizeof fg->rel / sizeof fg->rel[0])) fg->rel[fg->nrel++] = buf;
    else release_pic(fg, buf);
}

/* a draw finished (or the GPU hung a second): its fence closed, its GPU time measured */
static void pic_done(struct fgwin *fg, struct fgpic *p)
{
    long long done = fgc_mono_us();
    p->seen = done;
    if (p->fence >= 0) {
        long long st = p->first || fg->gpu_fence_only || fgc_tracing() ? fgc_fence_us(p->fence) : done;
        if (st > 0 && st <= done) done = st > p->us ? st : p->us + 1; else fg->no_stamp = 1;
        if (p->watched) sharpen_win_ep_del(p->fence);
        close(p->fence); p->fence = -1;
    }
    p->ready = 1;
    p->done = done;
    if (p->first) { fgc_lat_measure(fg, (double)(done - p->us)); fg->first_us += (fmin((double)(done - p->us), 1e5) - fg->first_us) * 0.2; }
    if (p->us > 0) fgc_newest(fg, (double)(done - p->us), p->first);
    double cost = fg->s && p->timed ? framegen_gpu_us(fg->s) : -1;  /* the pictures' own GPU time; the fence time includes the wait behind the app (Endfield on mp100:
                                                          * 0.5 ms of work read as 4-26 ms) */
    p->cost = cost;
    if (cost >= 0) {
        fgc_gpu_measure(fg, cost); fg->gpu_none = 0;
        if (p->of_own == 1 + fg->light_pair && cost > 0 && cost < 1e5) fg->own_us = fg->own_us <= 0 ? cost : fg->own_us + (cost - fg->own_us) * 0.3;
    }
    else if (!fg->s || fg->gpu_fence_only) fgc_gpu_measure(fg, (double)(done - p->us));
    else if (p->timed && ++fg->gpu_none > 30) fg->gpu_fence_only = 1;  /* no timer results at all: the fence time it is */
    if (fg->s) sharpen_render_done(fg->s);
}

/* the first queued picture is committed as soon as it is drawn: it is late, or the newest frame alone behind a game that fills the GPU (fgc_one_turn). That one
 * waited for the callback of the one before, which came just after it was done, as the compositor painted: missed by half a ms, it was painted a game frame later
 * (81 ms old, not 40), and so was every one after it. One a refresh, as ever */
static int at_once(struct fgwin *fg)
{
    long long T;
    if (fg->late || !fg->shown || !fgc_one_turn(fg)) return fg->late;
    fgc_next_display(fg, fgc_mono_us(), &T);
    return T > fg->c_idx;
}

/* the fences that must wake the main loop: a late picture's (committed when drawn), those that hold back an app buffer or a dropped picture's slot, and
 * where a fence tells no signal time a pair's first one. The others are looked at when the next refresh or frame wakes it anyway: a wakeup less a picture */
static void watch(struct fgwin *fg)
{
    for (int i = 0; i < fg->nq + fg->nz; i++) {
        struct fgpic *p = i < fg->nq ? &fg->q[i] : &fg->zq[i - fg->nq];
        if (p->ready || p->watched || p->fence < 0) continue;
        int want = i >= fg->nq || (i == 0 && (fg->late || fgc_one_turn(fg))) || (p->first && fg->no_stamp);
        for (int k = 0; k < fg->nrel && !want; k++) want = p->a == fg->rel[k] || p->b == fg->rel[k];
        if (want) { sharpen_win_ep_add(p->fence); p->watched = 1; }
    }
    if (fg->spb < 0 || fg->swatched) return;               /* the stillness probe: only when its pair waits for it, or an app buffer does */
    int want = fg->still_of[fg->spb & 15] == 2;
    for (int k = 0; k < fg->nrel && !want; k++) want = fg->spa == fg->rel[k] || fg->spb == fg->rel[k];
    if (want) { sharpen_win_ep_add(fg->sfence); fg->swatched = 1; }
}

/* finished draws (or a hung GPU second) are marked drawn, dropped ones give their slot back */
static void harvest(struct fgwin *fg)
{
    long long t = now_ms();
    for (int i = 0; i < fg->nq; i++) {
        struct fgpic *p = &fg->q[i];
        struct pollfd pf = { p->fence, POLLIN, 0 };
        if (p->ready) continue;
        int end = poll(&pf, 1, 0) > 0;
        if (!end && t - p->ms <= FG_HANG_MS) continue;
        if (!end) fg->hung = 1;
        pic_done(fg, p);
    }
    for (int i = 0; i < fg->nz; i++) {
        struct pollfd pf = { fg->zq[i].fence, POLLIN, 0 };
        int end = poll(&pf, 1, 0) > 0;
        if (end || t - fg->zq[i].ms > FG_HANG_MS) {
            if (!end) fg->hung = 1;
            pic_done(fg, &fg->zq[i]);
            if (fg->s) sharpen_slot_release(fg->s, fg->zq[i].slot);
            fg->zq[i--] = fg->zq[--fg->nz];
        }
    }
    flush_rel(fg, 0);
}

/* a queued picture leaves the queue unshown: a drawn one gives its slot back now, a running one when its draw is done (a zombie) */
static void drop_pic(struct fgwin *fg, struct fgpic *p)
{
    if (fgc_tracing()) fgc_trace("D %lld %lld %d\n", p->idx, p->us, p->ready);
    if (p->ready) { if (fg->s) sharpen_slot_release(fg->s, p->slot); }
    else if (fg->nz < FG_Q) fg->zq[fg->nz++] = *p;
    else { struct pollfd pf = { p->fence, POLLIN, 0 }; (void)poll(&pf, 1, FG_DRAIN_MS); pic_done(fg, p); if (fg->s) sharpen_slot_release(fg->s, p->slot); }
}

/* queued pictures from i on leave the queue */
static void drop_from(struct fgwin *fg, int i)
{
    for (int k = i; k < fg->nq; k++) drop_pic(fg, &fg->q[k]);
    if (i < fg->nq) fg->nq = i;
}

/* the first k queued pictures leave the queue (their refreshes went by) */
static void drop_first(struct fgwin *fg, int k)
{
    if (k <= 0) return;
    for (int i = 0; i < k; i++) drop_pic(fg, &fg->q[i]);
    memmove(fg->q, fg->q + k, sizeof(struct fgpic) * (size_t)(fg->nq - k));
    fg->nq -= k;
}

/* APKLAYER_FRAMEGEN_STILL: a pair is still when at most this many of a thousand 16x16 blocks changed (default 0: none; at 2, ~7 blocks at
 * 1280x720, a small object moving before a still camera ran at the app's frame rate); off: every pair is generated */
static double still_max(void)
{
    static double v = -2;
    if (v < -1) { const char *e = getenv("APKLAYER_FRAMEGEN_STILL"); v = !e || !*e ? 0 : !strcmp(e, "off") ? -1 : atof(e) / 1000.0; }
    return v;
}

/* the probe in flight is done (or given up: ok 0): its pair is still or moves */
static void still_end(struct fgwin *fg, int ok)
{
    int b = fg->spb;
    if (fg->sfence >= 0) { if (fg->swatched) sharpen_win_ep_del(fg->sfence); close(fg->sfence); fg->sfence = -1; }
    fg->swatched = 0;
    fg->spa = fg->spb = -1;
    double moved = ok && fg->s ? framegen_still_take(fg->s) : -1;
    int is = moved >= 0 && moved <= still_max();
    fg->still_run = is ? fg->still_run + 1 : 0;
    fg->still = fg->still_run >= 2;
    if (fg->still_of[b & 15] == 2) fg->still_of[b & 15] = is;
    if (is && fgc_debug()) fg->st_calm++;
}

/* cur arrived: probe its pair against prev (never two probes at once: a pair without one counts as moving) */
static void still_begin(struct fgwin *fg)
{
    fg->still_of[fg->cur & 15] = 0;
    if (fg->prev < 0 || fg->spb >= 0 || !fg->s || still_max() < 0) return;
    if (!fg->still_run && ++fg->still_skip < FG_STILL_EVERY) return;
    fg->still_skip = 0;
    if (framegen_still_async(fg->s, fg->prev, fg->cur, fg->slots, &fg->sfence) != 0) { fg->still = fg->still_run = 0; return; }
    fg->spa = fg->prev; fg->spb = fg->cur; fg->sms = now_ms();
    if (fg->still) fg->still_of[fg->cur & 15] = 2;
    if (fg->sfence < 0) still_end(fg, 1);  /* else watch() decides whether its end wakes the main loop */
}

/* cancel every draw (their slots were never shown: back to the ring) and the frame callback; queued app buffers go back after a bounded GPU wait */
static void cancel_flight(struct fgwin *fg)
{
    if (fg->cb) { wl_callback_destroy(fg->cb); fg->cb = NULL; }
    drop_from(fg, 0);
    if (fg->spb >= 0) { struct pollfd pf = { fg->sfence, POLLIN, 0 }; (void)poll(&pf, 1, FG_DRAIN_MS); still_end(fg, 0); }
    fg->still = fg->still_run = 0;
    for (int i = 0, ms = FG_DRAIN_MS; i < fg->nz; i++) {  /* rare (resize, shutdown, a fault): the app must not draw into a buffer the GPU still reads */
        struct pollfd pf = { fg->zq[i].fence, POLLIN, 0 };
        if (poll(&pf, 1, ms) == 0) ms = 0;                 /* a GPU that hangs: not 50 ms for every picture (up to a second for the whole shell) */
        pic_done(fg, &fg->zq[i]);
        if (fg->s) sharpen_slot_release(fg->s, fg->zq[i].slot);
    }
    fg->nz = 0;
    fg->late = fg->asleep = 0; fg->wait_us = 0;
    if (fg->vs_us <= 0) fg->c_idx = -1;                    /* no callback came yet, so no grid: its number would keep every next picture back (plan) */
    flush_rel(fg, 1);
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

/* a failure: off for this window, and tried again after FG_RETRY_S (fgwin_poll). Most pass by themselves (the GPU's memory full while a game loads, no file
 * descriptor left, the compositor holding every slot); it used to stay off until the window closed. One that does not costs a try ever more rarely:
 * one frame shown unfiltered */
static void latch_off(struct fgwin *fg, const char *why)
{
    long long t = now_ms();
    abort_to_plain(fg, 1);
    fg->retry_s = !fg->retry_s || t - fg->on_ms > FG_RETRY_OK_MS ? FG_RETRY_S : fg->retry_s * 4 > FG_RETRY_MAX_S ? FG_RETRY_MAX_S : fg->retry_s * 4;
    fg->retry_ms = t + fg->retry_s * 1000LL;
    fg->dead = 1;
    fg->slot_misses = 0;
    fprintf(stderr, "[shell] %s: frame generation off for this window for %d s (%s)\n", fg->w->title, fg->retry_s, why);
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t ms);

/* a commit for refresh T (fgc_prompt) */
static void committed(struct fgwin *fg, long long T) { fg->cm_idle = T > fg->cm_idx + 1; fg->cm_idx = T; fg->cm_us = fgc_mono_us(); }
static const struct wl_callback_listener frame_listener = { frame_done };

static void arm(struct fgwin *fg)
{
    fg->cb = wl_surface_frame(fg->w->surface);
    wl_callback_add_listener(fg->cb, &frame_listener, fg);
}

/* the picture at display time disp: the pair (a, b) at t (a == b: one picture alone); over: the timeline is past cur (the next frame is late);
 * pos: its place on the app's clock; still: a pair that does not move, its older frame alone */
struct pick { int a, b, over, still; double t, pos; };
static struct pick pick_at(const struct fgwin *fg, double disp, double margin)
{
    struct pick p = { fg->cur, fg->cur, 0, 0, 1.0, 0 };
    if (fg->newest && fg->cur >= 0) { p.pos = fg->arr_of[fg->cur & 15]; return p; }
    if (fg->prev >= 0 && fg->ia_n >= FG_MIN_SAMPLES && fg->app_us > 0) {
        /* the timeline runs one app frame and the margin behind the display; each pair spans its own frames' arrivals, so a long frame's motion is
         * shown over its own length (the median frame time for every pair played a 50 ms frame fast and a 25 ms one slow: fgsim, uneven 18-30 fps
         * on 120 Hz, judder 0.30 -> 0.19, jumps 36 -> 13 / 10 s; even frames unchanged) */
        double T = disp - margin - fg->app_us + fgc_ease(fg, disp), ac = fg->arr_of[fg->cur & 15], ap = fg->arr_of[fg->prev & 15];
        double aq = fg->pp >= 0 ? fg->arr_of[fg->pp & 15] : 0;
        if (T >= ac) p.over = T > ac;
        else if (T >= ap) { p.a = fg->prev; p.t = (T - ap) / fmax(1.0, ac - ap); }
        else if (fg->pp >= 0 && T >= aq) { p.a = fg->pp; p.b = fg->prev; p.t = (T - aq) / fmax(1.0, ap - aq); }
        else p.a = p.b = fg->pp >= 0 ? fg->pp : fg->prev;
    }
    if (p.a != p.b && fg->still_of[p.b & 15]) { p.b = p.a; p.t = 1.0; p.still = 1; }  /* nothing moves (or not known yet): the older frame until the newer one's time */
    if (p.t >= 1.0) p.a = p.b;
    else if (p.t <= 0.0) { p.b = p.a; p.t = 1.0; }
    p.pos = fg->arr_of[p.a & 15] + p.t * (fg->arr_of[p.b & 15] - fg->arr_of[p.a & 15]);
    return p;
}

static int same_pic(int a, int b, double t, int a2, int b2, double t2) { return a == a2 && b == b2 && fabs(t - t2) < 1e-4; }

/* the picture drawn for refresh idx joins the queue: 0, 1 when no more can be drawn now (output slots held by our own queue, the neural pass busy),
 * -1 when framegen stopped for this window */
static int draw_one(struct fgwin *fg, const struct pick *p, long long idx)
{
    struct sharpen *s = fg->slots ? sharpen_win_sharpen(fg->w) : sharpen_win_ready(fg->w, p->a, p->b);
    if (!s) { abort_to_plain(fg, 1); return -1; }
    fg->s = s;
    int slot = -1, fresh = 0, fence = -1;
    if (p->a != p->b && p->a >= 0 && p->a < 16 && p->b >= 0 && p->b < 16) framegen_set_pair(s, fg->seqof[p->a], fg->seqof[p->b]); else framegen_set_pair(s, -1, -1);
    float t = p->a == p->b ? 1.0f : (float)p->t;
    int first = p->a != p->b && !(p->a == fg->dpa && p->b == fg->dpb);
    if (first) {
        if (fg->light_pair != fg->light) fg->own_us = 0;
        fg->light_pair = fg->light; fg->busy_pair = fg->busy;
    }
    int own = first && (fg->light_pair || fg->first_us >= fgc_room_us(fg)) && (fg->own_us <= 0 || ++fg->own_n >= FG_TIMED / 4);  /* fgc_light goes by it, so also without the pacing line */
    int timed = !fg->gpu_fence_only && (own || (fgc_debug() && (fg->gpu_us <= 0 || fg->tick % FG_TIMED == 0)));
    for (int i = 0; i < fg->nq + fg->nz; i++) {  /* one at a time: a timer's result is read when the next timed picture begins, the newest alone */
        const struct fgpic *o = i < fg->nq ? &fg->q[i] : &fg->zq[i - fg->nq];
        if (o->timed && !o->ready) timed = 0;
    }
    if (timed && own) fg->own_n = 0;
    timed |= fgc_tracing() && !fg->gpu_fence_only;
    framegen_set_timed(s, timed);
    framegen_set_window_only(s, fg->busy_pair);
    fg->can_light = framegen_set_light(s, fg->light_pair);
    int rc = fg->slots ? framegen_slots_render_async(s, p->a, p->b, t, fg->ow, fg->oh, &slot, &fresh, &fence)
           : fg->up ? framegen_up_render_async(s, p->a, p->b, t, fg->uw, fg->uh, fg->up_sharp, &slot, &fresh, &fence)
                    : framegen_render_async(s, p->a, p->b, t, fg->ow, fg->oh, &slot, &fresh, &fence);
    if (fgc_tracing()) for (long long at, end; framegen_trace_ends(s, &at, &end); ) fgc_trace("G %lld %lld\n", at, end);
    if (rc == -3) return 1;                                /* the neural pass holds the GPU context: drawn at a later refresh */
    if (rc == -2 && (fg->nq || fg->nz)) return 1;          /* the ring is with our own queue: enough drawn ahead for now */
    if (rc != 0) {
        if (rc == -2) {
            if (++fg->slot_misses >= FG_SLOT_MISS_MAX) latch_off(fg, "no free output slot");
            else abort_to_plain(fg, 1);
        } else latch_off(fg, "a draw failed");
        return -1;
    }
    fg->slot_misses = 0;
    if (fresh) sharpen_win_slot_unbind(fg->w, slot);       /* now, not when it is shown: a picture dropped unshown would take the flag with it, and the slot's next one show the old buffer */
    struct fgpic *q = &fg->q[fg->nq++];
    *q = (struct fgpic){ slot, fresh, fence, p->a, p->b, fence < 0, p->t, idx, now_ms(), fgc_mono_us(), timed, 0, first, 0, p->pos, 0, 0, -1 };
    if (timed) { q->of_own = fg->timed_own; fg->timed_own = own ? 1 + fg->light_pair : 0; }
    fg->dpa = p->a; fg->dpb = p->b;
    fg->tick++;
    if (fence >= 0) { struct pollfd pf = { fence, POLLIN, 0 }; (void)poll(&pf, 1, 0); }  /* a driver that signals lazily (i915) does so on time once polled */
    return 0;
}

/* how many pictures to keep drawn ahead: the refreshes with a new picture up to the next app frame (a pair's pictures), at least 1, at most FG_AHEAD_MAX;
 * APKLAYER_FRAMEGEN_AHEAD=n caps it (1: the old one-at-a-time scheduler, an A/B knob) */
static int ahead_depth(struct fgwin *fg, double per)
{
    static int cap = -1;
    if (cap < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_AHEAD"); cap = e && atoi(e) > 0 ? atoi(e) : FG_AHEAD_MAX; if (cap > FG_AHEAD_MAX) cap = FG_AHEAD_MAX; }
    int d = 1;
    if (fg->vs_us > 0 && fg->prev >= 0 && fg->ia_n >= FG_MIN_SAMPLES && fg->app_us > 0) d = (int)floor(fg->app_us / per / (fg->stride_k > 0 ? fg->stride_k : 1) + 0.5);
    d = d < 1 ? 1 : d > cap ? cap : d;
    fg->depth = d;
    return d;
}

/* draw the pictures of the coming refreshes until the queue holds depth of them, or a refresh needs a frame that is not here yet */
static void plan(struct fgwin *fg, long long now)
{
    if (fg->cur < 0 || fg->dead) return;
    double per = fgc_period_us(fg), margin = fg->margin_s;
    long long idx0;
    double disp0 = fgc_next_display(fg, now, &idx0);
    int depth = fg->newest ? 3 : ahead_depth(fg, per), stride = fg->newest || fg->stride_k < 1 ? 1 : fg->stride_k;
    long long i = fg->nq ? fg->q[fg->nq - 1].idx + 1 : idx0;
    if (i < idx0) i = idx0;
    if (i <= fg->c_idx) i = fg->c_idx + 1;                 /* that refresh has its commit already (made at its callback): the first new one after it */
    int la = fg->nq ? fg->q[fg->nq - 1].a : fg->shown ? fg->shown_a : -2, lb = fg->nq ? fg->q[fg->nq - 1].b : fg->shown ? fg->shown_b : -2;
    double lt = fg->nq ? fg->q[fg->nq - 1].t : fg->shown_t;
    for (int guard = 0; fg->nq < depth && guard < 4 * FG_AHEAD_MAX * stride; guard++, i++) {
        if (stride > 1 && i % stride) continue;
        struct pick p = pick_at(fg, disp0 + (double)(i - idx0) * per, margin);
        /* one frame alone, and what follows it is not known yet: past the newest pair (over), or before one whose probe still runs */
        int last = p.over || (p.a == p.b && (p.b == fg->cur || (p.b == fg->prev && fg->still_of[fg->cur & 15] == 2)));
        if (same_pic(p.a, p.b, p.t, la, lb, lt)) { if (last) break; continue; }  /* on its way: the next frame brings more */
        /* cur alone, past its pair: only at its own refresh, or one ahead once the next frame is overdue. Drawn ahead with every pair it was dropped
         * unshown whenever the next frame came in time (fgsim: 300 of 900 / 1500 pictures a 10 s at 30 fps on 60 / 120 Hz). After a still pair it is
         * drawn ahead: the next pair, most likely still too, starts with it */
        if (p.over && fg->still_of[fg->cur & 15] != 1 && i > idx0 + ((double)now > fg->arr_us + fg->app_us)) break;
        if (fg->slots && fg->nq && sharpen_slots_free(fg->s) < FG_FILTER_SLOTS) break;  /* the render filter's next pictures need slots too */
        int rc = draw_one(fg, &p, i);
        if (rc) break;
        la = p.a; lb = p.b; lt = p.t;
        if (last) break;
    }
}

/* the newest drawn picture due by refresh T goes on screen (older ones were missed); 1 = committed */
static int commit_due(struct fgwin *fg, long long T)
{
    int k = -1;
    for (int i = 0; i < fg->nq && fg->q[i].idx <= T; i++) if (fg->q[i].ready) k = i;
    if (k < 0) return 0;
    drop_first(fg, k);
    struct fgpic p = fg->q[0];
    if (fg->cb) { wl_callback_destroy(fg->cb); fg->cb = NULL; }
    arm(fg);
    if (sharpen_win_commit_blend(fg->w, p.slot, p.fresh, fg->up ? fg->uw : fg->ow, fg->up ? fg->uh : fg->oh) < 0) {  /* the slot lost its dmabuf: latch this window off */
        wl_callback_destroy(fg->cb); fg->cb = NULL;
        latch_off(fg, "its picture has no buffer");
        return 1;
    }
    if (fgc_tracing()) {
        long long now = fgc_mono_us(), due = fg->vs_us > 0 ? (long long)(fg->vs_us + (double)(T - fg->vs_n) * fgc_period_us(fg)) : 0;
        fgc_trace("P %lld %lld %lld %lld %lld %lld %.0f %.0f %d %lld\n", p.idx, T, p.us, p.done, p.seen, now, p.cost, p.pos, p.first, due);
    }
    memmove(fg->q, fg->q + 1, sizeof(struct fgpic) * (size_t)(fg->nq - 1));
    fg->nq--;
    fg->late = 0;
    long long gap = fg->shown && !fg->idled && fg->pic_idx >= 0 ? (T - fg->pic_idx) / (fg->stride_k > 0 ? fg->stride_k : 1) : 1;  /* pictures due since the last new one (its own included) */
    if (gap >= 1 && gap <= 16) { fg->due += (int)gap; fg->due_late += (int)gap - 1; fg->due_miss += (int)gap - 1; }  /* refreshes that went by without one: late too (fgc_backoff) */
    fg->idled = 0;
    flush_rel(fg, 0);
    fg->shown = 1; fg->shown_a = p.a; fg->shown_b = p.b; fg->shown_t = p.t;
    fg->c_idx = fg->pic_idx = T;
    committed(fg, T);
    fg->due_c = fg->vs_us > 0 && fg->vs_us + (double)(T - fg->vs_n) * fgc_period_us(fg) - (double)fgc_mono_us() < fgc_period_us(fg) / 2 ? T : -1;
    fg->commits++;
    fgc_stats_motion(fg, p.pos, T);
    fgc_stats_picture(fg, fg->vs_us > 0 ? (long long)(fg->vs_us + (double)(T - fg->vs_n) * fgc_period_us(fg)) : fgc_mono_us());  /* its refresh: a commit's own time says nothing of the pace */
    return 1;
}

/* a refresh (or the first picture of an idle window): plan, then the picture for the next refresh: a drawn one, a late one (committed when drawn),
 * the one on screen again, or (cur on screen, nothing newer) idle */
static void step(struct fgwin *fg, long long now)
{
    struct window *w = fg->w;
    if (fg->cur < 0) { fg->cycle_ms = fg->asleep = 0; return; }
    double per = fgc_period_us(fg);
    long long T;
    double disp = fgc_next_display(fg, now, &T);
    if (fg->prev >= 0 && fg->ia_n >= FG_MIN_SAMPLES && fg->app_us > 0) {
        if (!fg->newest) fgc_backoff(fg, fg->app_us / per);
        for (long long k = fg->wait_us ? 0 : fg->asleep && !fg->waits && T - fg->c_idx < 32 ? T - fg->c_idx : 1; k > 0; k--) { fgc_margin_us(fg, per); fgc_pick_stride(fg, fg->app_us / per); }  /* once a refresh, those slept through too */
    }
    int waited = fg->wait_us != 0;
    fg->asleep = fg->waits = 0; fg->wait_us = 0;
    fg->cycle_ms = now_ms();
    struct pick np = pick_at(fg, disp, fg->margin_s);
    /* this refresh needs the next frame, which is due in time to be drawn for it: leave the refresh open (arrive steps again), at most until a picture of
     * cur alone could still be drawn. Committed now, the frame's first picture had to wait a refresh, so the margin had to be one longer */
    if (!waited && np.over && !fg->nq && fg->shown && T > fg->c_idx && T % (fg->stride_k > 0 ? fg->stride_k : 1) == 0 && !(fg->shown_a == fg->cur && fg->shown_b == fg->cur)) {
        double end = disp - fgc_draw_us(fg) - fgc_slack_us(fg, per) / 2;  /* half the slack: for a frame a little late */
        if (end > (double)now + 500 && fg->arr_us + fg->app_us < end) { fg->wait_us = (long long)end; return; }
    }
    if (fgc_debug() && np.over) fg->st_hold++;
    if (np.still) fg->idled = 1;                           /* the older frame stays up: no new picture is due this refresh */
    if (fg->pp >= 0 && np.a != fg->pp && np.b != fg->pp) { drop_app(fg, fg->pp); fg->pp = -1; }  /* the timeline has passed pp (back once no draw reads it) */
    plan(fg, now);
    if (fg->cur < 0) return;                               /* the plan stopped framegen */
    if (commit_due(fg, T)) { plan(fg, now); return; }
    if (fg->nq && (fg->q[0].idx <= T || !fg->shown)) { fg->late = 1; return; }  /* not drawn yet: its fence commits it */
    if (!fg->shown) return;                                /* nothing could be drawn yet: fgwin_poll tries again */
    if (!fg->nq && fg->shown_a == fg->cur && fg->shown_b == fg->cur) {  /* cur is on screen: idle until the next app frame */
        fg->cycle_ms = 0;
        fg->idled = 1;
        fg->cb_last = 0;                                   /* the idle gap is no refresh interval */
        return;
    }
    if (fg->nq && fgc_may_sleep(fg)) {                     /* the next picture is for a later refresh: nothing to commit until then */
        fg->asleep = 1;
        fg->c_idx = T;
        fg->cb_last = 0;                                   /* the gap is no refresh interval */
        return;
    }
    /* nothing drawn: the next frame is not here, or its neural pass holds the GPU context. A commit of the same picture would take the place of the new one,
     * which often comes a moment later and then waited a whole refresh (hidden KWin, 30 fps on 60 Hz, neural: 20 to 60 of 1600 refreshes) */
    if (!fg->nq && fgc_may_sleep(fg)) {
        fg->asleep = fg->waits = 1;
        fg->wake_idx = T > fg->c_idx ? T : fg->c_idx;
        fg->cb_last = 0;
        return;
    }
    arm(fg);                                               /* the same picture this refresh: keep the callback coming without a draw */
    surface_damage(w->surface, 0, 0, 1, 1);
    fg->c_idx = T;
    committed(fg, T);
    wl_surface_commit(w->surface);
    if (fgc_debug()) fg->st_repeat++;
}

/* a refresh: lock the grid onto it, then the next picture */
static void frame_done(void *data, struct wl_callback *cb, uint32_t ms)
{
    (void)ms;
    struct fgwin *fg = data;
    if (fg->cb == cb) fg->cb = NULL;
    wl_callback_destroy(cb);
    if (fg->dead) return;
    long long now = fgc_mono_us();
    if (fgc_tracing()) fgc_trace("C %lld\n", now);
    int next = fg->cb_last != 0;                           /* no idle or slept refresh between */
    int prompt = fgc_prompt(fg, now);
    if (!prompt) fgc_measure_refresh(fg, now);
    fgc_lock_grid(fg, now, next);
    if (prompt) fg->cb_last = 0;                           /* nor is the time from here to the next one */
    fgc_calm(fg, now, fg->due_c < 0 || fg->vs_n <= fg->due_c ? 0 : fg->vs_n == fg->due_c + 1 ? 2 : 1);  /* committed shortly before its refresh, called back one later: the compositor had closed already (more: it stood still, a hidden window) */
    fg->due_c = -1;
    harvest(fg);
    if (!fg->late && fgc_rate_changed(fg)) drop_from(fg, 0);
    if (!fg->late) step(fg, now);                          /* late: a picture is still being drawn, its commit arms the next callback */
    watch(fg);
}

/* a new frame moved the timeline: queued pictures that no longer fit (their place on the app's clock off by more than a sixteenth of the pair, or a quarter refresh) are drawn again */
static void revalidate(struct fgwin *fg, long long now)
{
    if (!fg->nq) return;
    long long idx0;
    double disp0 = fgc_next_display(fg, now, &idx0), per = fgc_period_us(fg);
    for (int i = 0; i < fg->nq; i++) {
        struct fgpic *q = &fg->q[i];
        /* due already: commit_due decides. And the very first one is never dropped while it is drawn: at one priority behind a full GPU that takes longer than a game
         * frame, so each frame dropped it, no callback ever came, and the watchdog's plain frame was all there was to see (fgsim: 1 picture a second) */
        if (q->idx < idx0 || (!i && fg->late && !fg->shown)) continue;
        struct pick p = pick_at(fg, disp0 + (double)(q->idx - idx0) * per, fg->margin_s);
        /* the next two refreshes keep their pictures while the pair holds: a dropped draw still runs on the GPU, and the new one would wait behind it
         * and miss its refresh (mp100, Endfield: late pictures 40 -> 286 / 10 s when every small shift of the timeline redrew the queue) */
        int near = q->idx < idx0 + 2;
        /* by place: the end of one pair is the start of the next. Never more than a quarter refresh: a sixteenth of a long pair is about a whole one (10 fps
         * on 144 Hz), and the kept picture then stood still for a refresh (fgsim: 2.3 stills a 10 s -> 0.04) */
        int fits = fabs(p.pos - q->pos) <= fmin(per / 4, 0.0625 * (fg->arr_of[p.b & 15] - fg->arr_of[p.a & 15]));
        /* nor is one still being drawn dropped when a new one could not be ready by its refresh: a picture a little off its place instead of none */
        if (!q->ready && disp0 + (double)(q->idx - idx0) * per - (double)now < fgc_draw_us(fg)) continue;
        if (!fits && !(near && p.a == q->a && p.b == q->b)) { if (fgc_debug()) fg->st_redraw += fg->nq - i; drop_from(fg, i); return; }
    }
}

/* drop every retained buffer and the queue (the plain path shows buf, which is not ours) */
static void release_all(struct fgwin *fg, int buf)
{
    cancel_flight(fg);
    if (fg->pp >= 0 && fg->pp != buf) release_pic(fg, fg->pp);
    if (fg->prev >= 0 && fg->prev != buf) release_pic(fg, fg->prev);
    if (fg->cur >= 0 && fg->cur != buf) release_pic(fg, fg->cur);
    fg->pp = fg->prev = fg->cur = -1;
    fg->shown = 0;
}

/* the GPU memory goes back (framegen_release): idle for FG_IDLE_FREE_MS or after a failure, or (off) the setting switched off; the next frame's draw makes it again */
static void free_mem(struct fgwin *fg, int off)
{
    if (!fg->s || fg->freed > off) return;
    if (framegen_release(fg->s, off) < 0) { fg->arr_ms = now_ms(); return; }  /* the neural pass runs: later */
    sharpen_win_trim(fg->w);
    fg->freed = off + 1;
}

static int want_n(const struct window *w)
{
    int n = framegen_n();
    if (n < 2) n = w->framegen;                             /* the per-app setting (DMABUF_FRAME flags bits 14-16) */
    return whole_n(n);
}

int fgwin_want(const struct window *w) { return want_n(w) >= 2 && !(w->fg && w->fg->dead); }

/* Frame generation at the game's size (2026-12-12): with a render filter on, the pictures are drawn at the app's buffer size (the raw path) and the filter
 * upscales each one after (framegen_up_render_async), instead of framegen working on the filter's window-sized pictures (mp100, Endfield 1376x576 in
 * 3440x1440: GPU 99 %, the game 43 -> 17 fps). The neural upscaler still runs before framegen; so does SGSR 1 with APKLAYER_FRAMEGEN_AT_GAME_SIZE=0. Not while the game's own frames are shown
 * (fgwin_rate): the filter takes them as without framegen. */
int fgwin_upscales(const struct window *w)
{
    static int on = -1;
    if (on < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_AT_GAME_SIZE"); on = !(e && *e && atoi(e) <= 0); }
    return on && w->filter && !w->neural && fgwin_want(w) && !(w->fg && w->fg->fast == 1);
}
int fgwin_set(const struct window *w) { return want_n(w) >= 2; }  /* the setting alone (vsync.c: the app's vsync uncapped for the app's whole run) */

/* the window's scheduler in the given picture kind (made at first use; a change of kind gives the other kind's pictures back first), NULL when off */
static struct fgwin *get_fg(struct window *w, int slots, int keep)
{
    int n = want_n(w);
    struct fgwin *fg = w->fg;
    if (n < 2 || (fg && fg->dead)) {  /* off (also switched off while it ran: the pictures it held go back) */
        if (fg) { release_all(fg, fg->slots ? -1 : keep); free_mem(fg, n < 2); }  /* after a failure the Vulkan device stays: made anew at each try, it stopped the picture for up to 0.3 s */
        return NULL;
    }
    if (!fg) {
        fg = w->fg = calloc(1, sizeof *fg);
        if (!fg) return NULL;
        fg->w = w; fg->pp = fg->prev = fg->cur = -1; fg->slots = slots; fg->dpa = fg->dpb = -2; fg->c_idx = fg->pic_idx = -1; fg->spa = fg->spb = fg->sfence = -1; fg->due_c = -1;
        fprintf(stderr, "[shell] %s: frame generation on (at least x%d, evenly paced, drawn ahead)\n", w->title, n);
    }
    if (fg->slots != slots) {
        release_all(fg, fg->slots ? -1 : keep);
        fg->slots = slots;
        fg->fast = 0; fg->fast_ms = 0; fg->fast_r = 0;
        fprintf(stderr, "[shell] %s: frame generation blends %s\n", w->title, slots ? "the render filter's pictures" : "the app's frames");
    }
    fg->n = n;
    return fg;
}

/* a new picture: shift the three (pp leaves the blend once no draw reads it), check the queue against the new timeline, draw the pair's pictures */
static void arrive(struct fgwin *fg, int id, int pair_ok)
{
    long long now = fgc_mono_us();
    fg->arr_ms = now_ms();
    fg->freed = 0;
    harvest(fg);
    fgc_track(fg, now);
    if (fgc_tracing()) fgc_trace("A %lld\n", now);
    if (fgc_debug()) fg->st_app++;
    if (fg->pp >= 0 && fg->pp != id) drop_app(fg, fg->pp);
    fg->pp = -1;
    if (fg->cur >= 0 && fg->cur != id && pair_ok) {
        if (fg->prev >= 0 && fg->prev != id) fg->pp = fg->prev;
        fg->prev = fg->cur;
    } else {
        drop_from(fg, 0);                                  /* no pair across this frame: nothing drawn ahead fits */
        if (fg->prev >= 0 && fg->prev != id) drop_app(fg, fg->prev);
        if (fg->cur >= 0 && fg->cur != id) drop_app(fg, fg->cur);
        fg->prev = -1;
    }
    /* a buffer used again: the picture on screen, or drawn from it, is of its frame before (taken for the new one, that never came on screen) */
    if (fg->shown_a == id || fg->shown_b == id) fg->shown_a = fg->shown_b = -2;
    for (int i = 0; i < fg->nq; i++) if (fg->q[i].ready && (fg->q[i].a == id || fg->q[i].b == id)) fg->q[i].a = fg->q[i].b = -2;
    fg->cur = id;
    if (id >= 0 && id < 16) fg->seqof[id] = ++fg->seq;
    fg->arr_of[id & 15] = fg->arr_us;                     /* its smoothed arrival: where its pairs sit on the timeline */
    still_begin(fg);
    revalidate(fg, now);
    if (!fg->cb && !fg->late && (!fg->asleep || fg->waits)) step(fg, now);  /* idle, or it waited for this frame: start now */
    else plan(fg, now);                                    /* running: the new pair's pictures are drawn now, not a refresh at a time */
    watch(fg);
}

/* the game's rate against the display's (fgc_fast): 1 = its own frames are shown now. Everything framegen holds goes back at the switch; its memory stays */
static int fast_step(struct fgwin *fg, int buf)
{
    int was = fg->fast, is = fgc_fast(fg);
    if (is == (was == 1)) return is;
    if (is) { release_all(fg, buf); fg->cb_last = 0; }
    else {  /* the pacing line counts from here */
        fg->st_t0 = fg->st_last = 0; fg->st_pos = 0; fg->st_sum = fg->st_sum2 = fg->st_max = 0;
        fg->st_calm = fg->st_app = fg->st_draw = fg->st_repeat = fg->st_hold = fg->st_miss = fg->st_redraw = fg->st_still = fg->st_skip = 0;
    }
    fg->fast = is;
    if (fgc_debug()) fprintf(stderr, "[shell] %s: framegen: the game runs at %.1f fps: %s\n", fg->w->title, fg->fast_r > 0 ? 1e6 / (fg->fast_r * fgc_period_us(fg)) : 0, is ? "its own frames are shown" : "generating pictures");
    return is;
}

/* window_dmabuf_show, before the render filter sees the frame: the switch has to come first, so that the filter takes the very frame it happens at */
void fgwin_rate(struct window *w, int buf)
{
    struct fgwin *fg = w->fg;
    if (!fg || fg->slots) return;                          /* filtered pictures: fgwin_picture */
    if (!fgwin_want(w)) { fg->fast = 0; return; }
    if (fg->fast == 2 && !sharpen_win_busy(w)) fg->fast = 0;
    if (fg->fast == 1) { fgc_track(fg, fgc_mono_us()); fg->arr_ms = now_ms(); }  /* else arrive() keeps the clock */
    int was = fg->fast;
    if (!fast_step(fg, buf) && was == 1 && sharpen_win_busy(w)) fg->fast = 2;
}

/* the render filter drew a picture into output slot `slot` (sharpen_win.c commit_slot): 1 = framegen keeps it as a blend source and shows it in time */
int fgwin_picture(struct window *w, int slot, int fresh, int ow, int oh)
{
    if (w->fg && w->fg->fast && !w->fg->slots && !w->neural) return 0;  /* the game's own frame, filtered (fgwin_rate) */
    struct fgwin *fg = get_fg(w, 1, -1);
    if (!fg) return 0;
    if (fg->fast) { fgc_track(fg, fgc_mono_us()); fg->arr_ms = now_ms(); }
    if (fast_step(fg, -1)) return 0;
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
    if (!fg || fg->fast == 1) return 0;                    /* off, or the game's own frames are shown (fgwin_rate) */
    fg->fast = 0;

    struct sharpen *s = sharpen_win_ready(w, buf, buf);
    int lw = w->cfg_w > 0 ? w->cfg_w : w->w, lh = w->cfg_h > 0 ? w->cfg_h : w->h, ow = 0, oh = 0;
    if (s) window_output_px(w, lw, lh, &ow, &oh);
    int bw, bh;  /* an app that renders below the window's pixels (a render scale): the pictures at its size, the compositor stretches them as it does
                  * the plain present; 2236x936 instead of 3440x1440 is 2.4x fewer pixels to estimate and draw (Endfield at 65% on mp100's Vega 8) */
    int up = 0, uw = ow, uh = oh;  /* a render filter after framegen: each picture upscaled to the window's pixels (fgwin_upscales; not when it gave up there) */
    if (s && sharpen_win_buf_size(w, buf, &bw, &bh) == 0 && bw <= ow && bh <= oh) {
        if (!sharpen_win_own_pixels(w, bw, bh, ow, oh) && (up = fgwin_upscales(w)) && sharpen_gave_up(s, ow, oh)) up = 0;
        ow = bw; oh = bh;
    }
    if (!s || w->turn || (w->suspended && !w->activated) || buf < 0 || buf >= DBUF_MAX || ow <= 0 || oh <= 0) {
        release_all(fg, buf);
        return 0;                                           /* the plain path shows buf */
    }
    if (ow != fg->ow || oh != fg->oh || up != fg->up || (up && (uw != fg->uw || uh != fg->uh))) {  /* a new size: no blend across it */
        release_all(fg, buf); fg->ow = ow; fg->oh = oh;
        if (up != fg->up) fprintf(stderr, "[shell] %s: frame generation at %dx%d%s\n", w->title, ow, oh, up ? ", the render filter after it" : "");
        fg->up = up; fg->uw = uw; fg->uh = uh;
    }
    fg->up_sharp = sharpen_win_sharpness(w);
    fg->s = s;
    arrive(fg, buf, fg->cur >= 0 && sharpen_win_ready(w, fg->cur, buf) != NULL);
    return 1;
}

/* framegen still needs app buffer buf (dmabuf.c: the compositor released it): it goes back when framegen is done with it */
int fgwin_holds(const struct window *w, int buf)
{
    const struct fgwin *fg = w->fg;
    if (!fg || fg->slots) return 0;
    for (int i = 0; i < fg->nrel; i++) if (fg->rel[i] == buf) return 1;
    return fg->pp == buf || fg->prev == buf || fg->cur == buf;
}

/* an app buffer the shell dropped (resize / rejected modifier): the caller releases it, so only clear our retention */
void fgwin_forget(struct window *w, int buf)
{
    struct fgwin *fg = w->fg;
    if (!fg || buf < 0 || fg->slots) return;              /* filtered pictures are slots, not app buffers */
    if (read_in_flight(fg, buf)) cancel_flight(fg);
    else for (int i = 0; i < fg->nq; i++) if (fg->q[i].a == buf || fg->q[i].b == buf) { drop_from(fg, i); break; }
    if (fg->pp == buf || fg->prev == buf || fg->cur == buf) fg->shown = 0;
    for (int i = 0; i < fg->nrel; i++) if (fg->rel[i] == buf) fg->rel[i--] = fg->rel[--fg->nrel];
    if (fg->pp == buf) fg->pp = -1;
    if (fg->prev == buf) fg->prev = -1;
    if (fg->cur == buf) fg->cur = -1;
}

/* main loop: finished draws, a late picture's commit, the refresh slept until; the watchdog */
void fgwin_poll(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg) return;
    if (fg->dead && now_ms() >= fg->retry_ms) {            /* here only, so that fgwin_want does not change while a frame is on its way */
        fg->dead = 0;
        fg->on_ms = now_ms();
        fprintf(stderr, "[shell] %s: frame generation is tried again\n", w->title);
    }
    harvest(fg);
    if (fg->hung) {  /* each further picture would hold the app's buffers for a second too: its own frames instead, without GL */
        fg->hung = 0;
        if (!fg->dead) { latch_off(fg, "the GPU hangs"); return; }
    }
    if (fg->cycle_ms && now_ms() - fg->cycle_ms > FG_CYCLE_MS) { abort_to_plain(fg, 1); return; }  /* no callback for a second (occluded): plain until the next frame */
    if (fg->spb >= 0) {
        struct pollfd pf = { fg->sfence, POLLIN, 0 };
        int ok = poll(&pf, 1, 0) > 0;
        if (ok || now_ms() - fg->sms > 1000) {
            int held = fg->still_of[fg->spb & 15] == 2;
            still_end(fg, ok);
            flush_rel(fg, 0);
            if (held) { long long now = fgc_mono_us(); revalidate(fg, now); if (!fg->late) plan(fg, now); }  /* it moves: its pictures now; still: its newer frame */
        }
    }
    if (at_once(fg) && fg->nq && fg->q[0].ready) {
        long long now = fgc_mono_us(), T;
        double disp = fgc_next_display(fg, now, &T), per = fgc_period_us(fg);
        if (fg->shown && disp - (double)(T - fg->q[0].idx) * per - (double)now < fgc_slack_us(fg, per)) { fg->due_late++; if (fgc_debug()) fg->st_miss++; }  /* done too late: in the slack, or past its refresh */
        if (fg->shown && T > fg->q[0].idx) { fg->missed = fmin(1, fg->missed + FG_MISS_UP); fgc_calm(fg, now, 1); }  /* past its refresh (fgc_margin_us) */
        if (T < fg->q[0].idx) T = fg->q[0].idx;            /* late: shown at the next refresh, whatever its number */
        /* past its refresh, or one went by without a commit: the callback comes when we commit (hidden KWin, nothing else to show: 0.5-2 ms after it), so the time
         * since the last one is no refresh interval. Behind a GPU-bound game these agreed on the game's rate, and the pacing took a 60 Hz display for one of 24 Hz */
        if (T > fg->c_idx + 1 || T > fg->q[0].idx) fg->cb_last = 0;
        if (commit_due(fg, T)) plan(fg, now);
    } else if (fg->asleep && fgc_mono_us() >= fgc_wake_us(fg)) step(fg, fgc_mono_us());
    else if (fg->wait_us) { if (fgc_mono_us() >= fg->wait_us) step(fg, fgc_mono_us()); }  /* the frame did not come in time */
    else if (fg->cycle_ms && !fg->nq && !fg->cb && !fg->asleep) {  /* the late picture was dropped, or no slot was free: nothing else would wake us */
        long long c = fg->cycle_ms;
        fg->late = 0;
        step(fg, fgc_mono_us());
        if (fg->cycle_ms && !fg->nq && !fg->cb) fg->cycle_ms = c;  /* still nothing: the watchdog counts on */
    }
    watch(fg);
    if (fgwin_idle_ms(w) == 0) free_mem(fg, 0);
}

/* ms until an idle window's memory goes back (the main loop's timeout), -1: not idle, or done */
int fgwin_idle_ms(const struct window *w)
{
    const struct fgwin *fg = w->fg;
    if (!fg || !fg->s || fg->freed || fg->nq || fg->nz || fg->spb >= 0 || fg->cb || fg->cycle_ms) return -1;
    long long left = fg->arr_ms + FG_IDLE_FREE_MS - now_ms();
    return left > 0 ? (int)left : 0;
}

int fgwin_timeout(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg || !(fg->nq || fg->nz || fg->spb >= 0 || fg->cycle_ms)) return -1;
    if (at_once(fg) && fg->nq && fg->q[0].ready) return 0;    /* drawn since the last poll (arrive's harvest took its fence out of the epoll): commit it now */
    if (!fg->asleep && !fg->wait_us) {
        long long t = now_ms(), end = t + 1000;            /* the oldest running draw's hang (harvest) */
        for (int i = 0; i < fg->nq + fg->nz; i++) { const struct fgpic *p = i < fg->nq ? &fg->q[i] : &fg->zq[i - fg->nq]; if (!p->ready && p->ms + FG_HANG_MS + 1 < end) end = p->ms + FG_HANG_MS + 1; }
        return end > t ? (int)(end - t) : 0;
    }
    long long left = (fg->wait_us ? fg->wait_us : fgc_wake_us(fg)) - fgc_mono_us();
    return left <= 0 ? 0 : left > 999000 ? 1000 : (int)((left + 999) / 1000);
}

void fgwin_destroy(struct window *w)
{
    struct fgwin *fg = w->fg;
    if (!fg) return;
    cancel_flight(fg);
    free(fg);
    w->fg = NULL;
}

void fgwin_reset(struct window *w)
{
    if (!w->fg) return;
    abort_to_plain(w->fg, !w->fg->slots);                   /* a filtered picture was drawn by the lost context: what is on screen stays until the next frame */
    fgwin_destroy(w);
}

#else  /* built without EGL/GBM/GLES: no frame generation */
int fgwin_want(const struct window *w) { (void)w; return 0; }
int fgwin_set(const struct window *w) { (void)w; return 0; }
int fgwin_picture(struct window *w, int slot, int fresh, int ow, int oh) { (void)w; (void)slot; (void)fresh; (void)ow; (void)oh; return 0; }
int fgwin_frame(struct window *w, int buf) { (void)w; (void)buf; return 0; }
void fgwin_rate(struct window *w, int buf) { (void)w; (void)buf; }
int fgwin_upscales(const struct window *w) { (void)w; return 0; }
void fgwin_forget(struct window *w, int buf) { (void)w; (void)buf; }
int fgwin_holds(const struct window *w, int buf) { (void)w; (void)buf; return 0; }
void fgwin_poll(struct window *w) { (void)w; }
int fgwin_timeout(struct window *w) { (void)w; return -1; }
int fgwin_idle_ms(const struct window *w) { (void)w; return -1; }
void fgwin_destroy(struct window *w) { (void)w; }
void fgwin_reset(struct window *w) { (void)w; }
#endif
