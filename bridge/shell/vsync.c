/* Real compositor frame timing shared by Android clients. The primary display
 * may be covered by an app, so its own surface cannot be the sole clock. */
#include <math.h>
#include <time.h>
#include "shell.h"

struct request { struct client *client; int id; };
static struct request requests[MAX_WINDOWS];
_Static_assert(MAX_WINDOWS > 0 && MAX_WINDOWS <= 64, "vsync request slots must fit in a uint64_t");
/* Keep the old highest-free slot choice and ascending reply order. */
static uint64_t request_slots;
static struct wl_callback *callback;
static struct wl_surface *source;
static struct window *source_win;
/* The compositor's frame callback answers only when it repaints the window: KWin sends none for a window it suspends (a locked screen, displays
 * off, another desktop, minimized: the owner's desktop gave 0 of 82 answers) and none while nothing on the output changes (an app that asks for
 * its first frame of an animation). Requests the compositor leaves unanswered for 1.5 frames are answered from the clock (apklayer patch),
 * at the window's refresh, aligned to the compositor's last answer; at 10 Hz while the window is suspended. */
static long long pending_since, last_answer_us, last_comp_us;  /* CLOCK_MONOTONIC us */
static long answers_comp, answers_timer;
static long long wait_sum, wait_max;  /* request to answer, us (stats) */
static int last_was_clock;  /* the last answer came from the clock: the compositor is silent, the clock keeps the pace */
static int dbg = -1;
/* The frame callback rides the app's buffer commits (vsync_buffer_commit), as EGL clients take theirs; the clock, in phase with the last real answer,
 * fills the frames that have none (apklayer patch). A callback on a commit without a buffer gives no vsync everywhere: Mir answers it at once, phoc on a
 * 120 Hz panel mostly too late (60% of the answers came from the fallback, 16 ms sd). */
static long long asked_us;
static int capped;

/* A compositor can report a faster mode than it shows (phoc on a Droidian phone: 120 Hz advertised, the panel and its frame callbacks at 60): apps then
 * draw off the screen's beat and scrolling judders (apklayer patch). The app drawing faster than the callbacks (2+ buffers between two) shows the real
 * pace: 16 such intervals of 60 Hz with none near 8 ms between them, on a mode of 84 Hz or more, and the windows are told 60. Remembered until the reboot.
 * shortcut: only the 60 Hz case; a screen switched to a real 120 Hz stays at 60 until the reboot. */
static int drawn;  /* buffers since the last callback */

static int rate_note(char *path, size_t n)
{
    const char *run = getenv("XDG_RUNTIME_DIR");
    return run && snprintf(path, n, "%s/apklayer-refresh-60", run) < (int)n;
}

int refresh_cap_mhz(void)
{
    static int noted = -1;
    char path[512];
    if (noted < 0) noted = rate_note(path, sizeof path) && !access(path, F_OK);
    return noted || capped ? 60000 : 0;
}

static void learn_rate(long long now)
{
    static long long prev;
    static int n;
    long long d = now - prev;
    int outran = drawn >= 2;
    prev = now;
    drawn = 0;
    if (refresh_cap_mhz() || !source_win || window_refresh_mhz(source_win) < 84000) return;
    if (d < 10000) n = 0;  /* a real 120 Hz screen answers every 8.3 ms */
    else if (outran && d > 15000 && d < 17600 && ++n >= 16) {
        char path[512];
        capped = 1;
        if (rate_note(path, sizeof path)) { FILE *f = fopen(path, "w"); if (f) fclose(f); }
        fprintf(stderr, "[shell] vsync: the screen shows 60 Hz although its mode says more: windows are told 60\n");
        display_refresh_changed();
    }
}

static long long mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int debug_on(void) { if (dbg < 0) dbg = getenv("APKLAYER_VSYNC_DEBUG") != NULL; return dbg; }

/* Frame generation without a frame cap (apklayer patch): with framegen on (the app's setting), the app is told a refresh of APKLAYER_FRAMEGEN_VSYNC Hz
 * (default 500; "on" or 0: the output's own, the cap as before) and its vsync requests are answered from the clock at that rate, never from the
 * compositor's frame callbacks: vsync off for the app, which renders as fast as it can; framegen.c paces the pictures on the output's real refresh
 * and takes the newest frame. On the setting, not on framegen's state (a pause, a latch-off): SurfaceFlinger takes a faster mode at once but a
 * slower one only after a restart (aosp/hals/graphics/composer/RefreshHotplug.h), so the rate holds for the app's run. */
static int uncap_mhz(void)
{
    static int v = -1;
    if (v < 0) {
        const char *e = getenv("APKLAYER_FRAMEGEN_VSYNC");
        int hz = !e || !*e ? 500 : !strcmp(e, "on") ? 0 : atoi(e);
        v = hz > 0 ? (hz > 2000 ? 2000 : hz) * 1000 : 0;
    }
    return v;
}

static int uncapped(const struct window *w) { return w && uncap_mhz() && fgwin_set(w) && uncap_mhz() > window_refresh_mhz(w); }

int window_app_refresh_mhz(const struct window *w) { return uncapped(w) ? uncap_mhz() : window_refresh_mhz(w); }

static long long interval_us(void)
{
    /* a suspended window that is still active (a locked screen, displays off) shows nothing: the output's refresh, not the uncapped rate (apklayer patch) */
    int mhz = source_win ? (source_win->suspended ? window_refresh_mhz(source_win) : window_app_refresh_mhz(source_win)) : output_refresh_mhz;
    if (mhz <= 0) mhz = 60000;
    return source_win && source_win->suspended && !source_win->activated ? 100000 : 1000000000LL / mhz;  /* a hidden inactive window: 10 Hz */
}

static void stats(long long now)
{
    static long long t0, last, sum, sum2, mx;
    static long n;
    if (!debug_on()) return;
    if (last) { long long d = now - last; n++; sum += d; sum2 += d * d; if (d > mx) mx = d; }
    last = now;
    if (!t0) t0 = now;
    if (now - t0 < 5000) return;
    double avg = n ? (double)sum / n : 0, sd = n ? sqrt((double)sum2 / n - avg * avg) : 0;
    fprintf(stderr, "[shell] vsync: %ld compositor + %ld clock answers in %.1f s, delta avg %.2f ms, sd %.2f, max %lld; request to answer avg %.2f ms, max %.2f\n",
            answers_comp, answers_timer, (now - t0) / 1000.0, avg, sd, mx, (answers_comp + answers_timer) ? wait_sum / 1000.0 / (answers_comp + answers_timer) : 0, wait_max / 1000.0);
    t0 = now; n = 0; sum = sum2 = mx = 0; answers_comp = answers_timer = 0; wait_sum = wait_max = 0;
}

static void answer(uint32_t ms, int from_compositor)
{
    if (!request_slots) return;
    long long now = mono_us();
    if (from_compositor) answers_comp++; else answers_timer++;
    last_was_clock = !from_compositor;
    if (debug_on()) fprintf(stderr, "[shell] vsync done (%d requests%s)\n", __builtin_popcountll(request_slots), from_compositor ? "" : ", clock");
    last_answer_us = now;
    if (pending_since) { long long w = now - pending_since; wait_sum += w; if (w > wait_max) wait_max = w; }
    pending_since = 0;
    stats(now / 1000);
    uint64_t slots = request_slots;
    request_slots = 0;
    for (; slots; slots &= slots - 1) {
        int i = __builtin_ctzll(slots);
        struct request r = requests[i];
        if (r.client->fd >= 0)
            send_msg(r.client, MSG_VSYNC, (int32_t[]){ r.id, (int32_t)ms }, 2);
    }
}

static void done(void *data, struct wl_callback *cb, uint32_t ms)
{
    (void)data;
    wl_callback_destroy(cb);
    callback = NULL;
    source = NULL;
    long long now = mono_us();
    learn_rate(now);
    if (now - last_comp_us < interval_us() / 2) return;  /* no refresh of its own (a buffer replaced before it was shown) */
    last_comp_us = now;
    last_was_clock = 0;  /* the compositor answers again (also when the clock answered these requests first) */
    answer(ms, 1);
}
static const struct wl_callback_listener listener = { .done = done };

static struct window *timing_window(void)
{
    struct window *chosen = NULL;
    for (int i = 0; i < MAX_WINDOWS; i++) {
        struct window *w = &windows[i];
        if (!w->client || !w->surface || !w->configured || w->minimized) continue;
        if (!chosen || w->activated || !chosen->activated) chosen = w;
    }
    return chosen;
}

void client_display_refresh(struct client *c, int mhz)
{
    if (c->fd < 0 || c->refresh_mhz == mhz) return;
    if (send_msg(c, MSG_DISPLAY, &(int32_t){ mhz }, 1) == 0) c->refresh_mhz = mhz;
}

void display_refresh_changed(void)
{
    int window_rates[MAX_CLIENTS] = { 0 };
    for (int i = 0; i < MAX_WINDOWS; i++) {
        const struct window *w = &windows[i];
        if (!w->client) continue;
        int mhz = window_app_refresh_mhz(w);
        window_rates[w->client - clients] = mhz;
        if (w->proxy) window_rates[w->proxy - clients] = mhz;
    }
    int active_rate = window_app_refresh_mhz(timing_window());
    for (int i = 0; i < MAX_CLIENTS; i++)
        client_display_refresh(&clients[i], window_rates[i] ? window_rates[i] : active_rate);
}

static void ask_frame(struct wl_surface *surface)
{
    callback = wl_surface_frame(surface);
    wl_callback_add_listener(callback, &listener, NULL);
    asked_us = mono_us();
}

void vsync_source_changed(void)
{
    struct window *chosen = request_slots ? timing_window() : NULL;
    struct wl_surface *next = chosen ? chosen->surface : NULL;
    source_win = chosen;
    if (request_slots && !pending_since) pending_since = mono_us();
    if (uncapped(chosen)) next = NULL;  /* vsync off: the clock answers (due_us), no frame callback */
    if (callback && source == next) return;
    if (callback) wl_callback_destroy(callback);
    callback = NULL;
    source = next;  /* the next buffer of it asks (an uncapped one, or none: the clock answers) */
}

/* Before a commit that attaches a new buffer of w (apklayer patch): this is where the real frame callback comes from. */
void vsync_buffer_commit(struct window *w)
{
    if (w != timing_window() || uncapped(w)) return;
    drawn++;
    if (callback && source == w->surface && mono_us() - asked_us < 50000) return;  /* one on its way; an old one (its buffer was never shown) is asked anew */
    if (callback) wl_callback_destroy(callback);
    source_win = w;
    source = w->surface;
    ask_frame(source);
}

void client_vsync_request(struct client *c, int id)
{
    int dbg = debug_on();
    if (dbg) fprintf(stderr, "[shell] vsync request (id %d)\n", id);
    uint64_t free_slots = ~request_slots & (UINT64_MAX >> (64 - MAX_WINDOWS));
    if (!free_slots) return;
    for (uint64_t slots = request_slots; slots; slots &= slots - 1) {
        int i = __builtin_ctzll(slots);
        if (requests[i].client == c && requests[i].id == id) return;
    }
    int free_slot = 63 - __builtin_clzll(free_slots);
    requests[free_slot] = (struct request){ c, id };
    request_slots |= UINT64_C(1) << free_slot;
    vsync_source_changed();
}

/* the main loop: ms until unanswered requests are due from the clock (-1: none), and their answer */
static long long due_us(void)
{
    static int on = -1;  /* APKLAYER_VSYNC_CLOCK=0: only the compositor answers, as before (a test knob) */
    if (on < 0) { const char *e = getenv("APKLAYER_VSYNC_CLOCK"); on = !(e && !strcmp(e, "0")); }
    if (!request_slots || !pending_since) return -1;
    long long iv = interval_us();
    if (uncapped(source_win)) return last_answer_us && last_answer_us + iv > pending_since ? last_answer_us + iv : pending_since;  /* at once, at most the uncapped rate */
    if (!on) return -1;
    if (!callback) {  /* no buffer on its way: the next refresh of the last real answer's grid, a millisecond late so that answer wins */
        long long after = pending_since > last_answer_us + iv / 2 ? pending_since : last_answer_us + iv / 2;
        return last_comp_us && after > last_comp_us ? last_comp_us + ((after - last_comp_us) / iv + 1) * iv + 1000 : after + iv;
    }
    if (last_was_clock && last_answer_us) return last_answer_us + iv;  /* the compositor is silent: the clock's next frame */
    long long due = pending_since + iv * 3 / 2;  /* the compositor's answer is late by half a frame */
    if (last_answer_us && last_answer_us + iv > due) due = last_answer_us + iv;  /* never faster than the refresh */
    return due;
}

int vsync_timeout(void)
{
    long long due = due_us();
    if (due < 0) return -1;
    long long left = due - mono_us();
    return left <= 0 ? 0 : (int)((left + 999) / 1000);
}

void vsync_due(void)
{
    long long due = due_us(), now = mono_us();
    if (due < 0 || now < due) return;
    long long t = now, iv = interval_us();
    if (uncapped(source_win)) { answer((uint32_t)(t / 1000), 0); return; }
    if (last_comp_us && iv > 0) t = last_comp_us + (t - last_comp_us) / iv * iv;  /* the phase of the compositor's last frame */
    answer((uint32_t)(t / 1000), 0);  /* the frame callback stays asked: a late compositor answer goes to the next requests */
}

void client_vsync_forget(struct client *c)
{
    for (uint64_t slots = request_slots; slots; slots &= slots - 1) {
        int i = __builtin_ctzll(slots);
        if (requests[i].client == c) request_slots &= ~(UINT64_C(1) << i);
    }
    vsync_source_changed();
}
