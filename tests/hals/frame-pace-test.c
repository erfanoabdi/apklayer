/* FramePace.h (aosp/hals/graphics) without a GPU: a frame's fence is a timerfd that fires when a GPU doing one frame after the other would end it. */
#include <stdio.h>
#include <stdlib.h>
#include <sys/timerfd.h>
#include "../../aosp/hals/graphics/FramePace.h"

static int64_t gpu_end;
static struct frame_pace p = FRAME_PACE_INIT;
static int failed, in_swap;  /* in_swap: the swap waits for the last frame, as Mesa's does */

static void until(int64_t t) { struct timespec s = { t / 1000000000LL, t % 1000000000LL }; while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &s, NULL) == EINTR) {} }

/* n frames of cpu ms before the submission, gpu ms, the game keeping two ahead at most; lone: ms more where a frame was waited for. The last change seen, *at its frame */
static int frames(int n, double cpu, double gpu, double lone, int *at)
{
    int change = 0;
    int64_t before = gpu_end;
    for (int i = 0; i < n; i++) {
        until(frame_pace_now() + (int64_t)(cpu * 1e6));
        if (frame_pace_wait(&p) > 500000 && lone > 0) until(frame_pace_now() + (int64_t)(lone * 1e6));
        const int64_t now = frame_pace_now(), start = gpu_end > now ? gpu_end : now, last = gpu_end;
        gpu_end = start + (int64_t)(gpu * 1e6);
        int fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC);
        struct itimerspec t = { { 0, 0 }, { gpu_end / 1000000000LL, gpu_end % 1000000000LL } };
        timerfd_settime(fd, TFD_TIMER_ABSTIME, &t, NULL);
        if (in_swap) { frame_pace_swapping(&p); if (last > frame_pace_now()) until(last + 200000); }
        int c = frame_pace_presented(&p, fd);
        close(fd);
        if (c) { change = c; if (at) *at = i; }
        if (before > frame_pace_now()) until(before);  /* the swap chain: no third frame */
        before = last;
    }
    return change;
}

static void check(const char *what, int ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); failed |= !ok; }

int main(void)
{
    int at = -1;
    check("a free GPU: never", frames(60, 6, 2, 0, NULL) == 0 && !p.on);
    check("a full one: begins", frames(60, 1, 6, 0, &at) == 1 && p.on && at < 30);
    check("no frame queued behind another", p.slept > 0 && !frame_pace_done(p.fence, 0));
    check("the GPU free again: ends", frames(60, 9, 2, 0, NULL) == -1 && !p.on);
    check("a game it slows down: given up", frames(80, 1, 6, 5, NULL) == -1 && !p.on && p.off_until > frame_pace_now());
    check("... and stays off", frames(40, 1, 6, 5, NULL) == 0 && !p.on);
    frame_pace_end_all(&p);
    p = (struct frame_pace)FRAME_PACE_INIT; gpu_end = 0;
    frames(30, 1, 6, 0, NULL);
    check("a heavier scene is not taken for that", frames(120, 1, 12, 0, NULL) == 1 && p.on);
    frame_pace_end_all(&p);
    p = (struct frame_pace)FRAME_PACE_INIT; gpu_end = 0; in_swap = 1;
    check("a swap that waits, a free GPU: never", frames(60, 6, 2, 0, NULL) == 0 && !p.on);
    check("a swap that waits, a full one: begins", frames(60, 1, 6, 0, NULL) == 1 && p.on);
    check("... and ends", frames(60, 9, 2, 0, NULL) == -1 && !p.on);
    frame_pace_end_all(&p);
    return failed;
}
