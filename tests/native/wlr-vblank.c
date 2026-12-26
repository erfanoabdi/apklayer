/* Preloaded into the tests' own wlroots compositor without a screen (tests/lib/compositors.py): gives its output refreshes on a fixed beat, as a monitor has.
 * wlroots' headless output calls its next frame a whole number of ms after the last picture (6 ms for 144 Hz), whenever that was, so a picture is never early
 * or late there and pacing faults do not show. APKLAYER_TEST_HZ: the beat; APKLAYER_TEST_VBLANKS=<file>: a line a picture, the refresh it is on screen at (us, CLOCK_MONOTONIC). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>

static struct timer { struct wl_event_source *source; wl_event_loop_timer_func_t func; void *data; struct wl_event_loop *loop; int fd; } timers[64];
static unsigned made;

static double hz(void) { const char *e = getenv("APKLAYER_TEST_HZ"); return e && atof(e) > 0 ? atof(e) : 60; }

static int beat(int fd, uint32_t mask, void *data)
{
    uint64_t n;
    struct timer *t = data;
    (void)mask;
    return read(fd, &n, sizeof n) == sizeof n ? t->func(t->data) : 0;
}

struct wl_event_source *wl_event_loop_add_timer(struct wl_event_loop *loop, wl_event_loop_timer_func_t func, void *data)
{
    static __typeof__(&wl_event_loop_add_timer) real;
    if (!real) real = (__typeof__(real))dlsym(RTLD_NEXT, "wl_event_loop_add_timer");
    struct wl_event_source *s = real(loop, func, data);
    if (made < 64) timers[made++] = (struct timer){ s, func, data, loop, -1 };
    return s;
}

int wl_event_source_timer_update(struct wl_event_source *source, int ms)
{
    static __typeof__(&wl_event_source_timer_update) real;
    static FILE *out;
    if (!real) real = (__typeof__(real))dlsym(RTLD_NEXT, "wl_event_source_timer_update");
    struct timer *t = NULL;
    for (unsigned i = 0; i < made; i++) if (timers[i].source == source) t = &timers[i];
    if (!t || ms <= 0 || ms != (int)(1000 / hz())) return real(source, ms);  /* not an output's */
    if (t->fd < 0) {
        t->fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        wl_event_loop_add_fd(t->loop, t->fd, WL_EVENT_READABLE, beat, t);
    }
    struct timespec n;
    clock_gettime(CLOCK_MONOTONIC, &n);
    const double per = 1e9 / hz(), at = (floor(((double)n.tv_sec * 1e9 + (double)n.tv_nsec) / per) + 1) * per;
    const struct itimerspec it = { .it_value = { (time_t)(at / 1e9), (long)fmod(at, 1e9) } };
    if (!out && getenv("APKLAYER_TEST_VBLANKS")) out = fopen(getenv("APKLAYER_TEST_VBLANKS"), "w");
    if (out) { fprintf(out, "%.0f\n", at / 1000); fflush(out); }
    return timerfd_settime(t->fd, TFD_TIMER_ABSTIME, &it, NULL);
}
