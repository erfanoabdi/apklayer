/* apklayer: a game that fills the GPU hands its next frame over when the last one is done there, not behind it (header only, C and C++: libapklayer_egl,
 * vulkan.apklayer and the test client tests/hals/framegen-client.c). With frame generation on, two game frames queued ahead are what every generated
 * picture and the compositor wait behind: up to 80 ms of a 40 ms game, and on NVIDIA they get one turn a game frame. The game's own CPU work goes on; only
 * its first submission of a frame waits, and FP_GAP more, in which the others' work runs. Holding the shell's buffers back instead does not reach the game:
 * they are SurfaceFlinger's, which all apps share.
 * It begins when a frame is presented while the one before is still on the GPU, FP_BEHIND times in a row. It ends when nothing had to be waited for
 * FP_IDLE times in a row, or for a while when frames took FP_WORSE times as long as before it began and, without it, do so no longer.
 * Off unless APKLAYER_FRAME_PACE (the host's environment) is 1: with frame generation (APKLAYER_FRAMEGEN); stats: as 1 and says when it begins and ends; 2: also
 * without it. Off because it is unproven where it should help most, AMD's ring (fgsim: SIM_GPACE); on an RTX 5060 Ti it doubles the pictures behind a game of
 * one submission a frame, and behind one of many passes it only costs the game 3 % */
#pragma once

#include <errno.h>
#if __has_include(<linux/sync_file.h>)
#include <linux/sync_file.h>
#else  /* not in Sailfish's headers: the kernel's interface, as bridge/shell/framegen_clock.c */
struct sync_fence_info { char obj_name[32], driver_name[32]; int32_t status; uint32_t flags; uint64_t timestamp_ns; };
struct sync_file_info { char name[32]; int32_t status; uint32_t flags, num_fences, pad; uint64_t sync_fence_info; };
#define SYNC_IOC_FILE_INFO _IOWR('>', 4, struct sync_file_info)
#endif
#include <poll.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define FP_GAP_NS 2000000LL    /* after the last frame's end; at most FP_GAP_PART of a frame */
#define FP_GAP_PART 0.08
#define FP_BEHIND 12
#define FP_IDLE 12
#define FP_SETTLE 6            /* frames not judged after the start */
#define FP_JUDGE 30            /* frames averaged after them */
#define FP_WORSE 1.2
#define FP_OFF_NS 10000000000LL /* off for so long then, twice as long each time, at most 32 times */
#define FP_MAX_WAIT_MS 200     /* never longer for one frame (a hung GPU, a loading screen) */

struct frame_pace {
    int fence;                 /* the last presented frame's end (sync fd, ours), -1 none or over */
    int waited;                /* this frame's first submission was looked at */
    int on, behind, idle, judged;
    int64_t last;              /* the last present, ns */
    double frame, before, sum; /* ns: a frame while off, smoothed; as it was when this began; those since */
    double paced;              /* what they took with it when it was given up, 0: judged */
    int64_t off_until, off;
    int64_t slept;             /* waited in all since it began */
    int running;               /* the last frame was still on the GPU when this one's swap began (frame_pace_swapping) */
};
#define FRAME_PACE_INIT { -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }

static inline int64_t frame_pace_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000000LL + t.tv_nsec;
}

static inline int frame_pace_done(int fd, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    int r;
    do { r = poll(&p, 1, ms); } while (r < 0 && errno == EINTR);
    return r != 0;             /* an error counts as done: never wait on a bad fence */
}

/* when that fence signalled, or now */
static inline int64_t frame_pace_end(int fd)
{
    struct sync_fence_info f = {};
    struct sync_file_info s = {};
    int64_t now = frame_pace_now();
    s.num_fences = 1;
    s.sync_fence_info = (uint64_t)(uintptr_t)&f;
    if (ioctl(fd, SYNC_IOC_FILE_INFO, &s) || s.status != 1 || !f.timestamp_ns || (int64_t)f.timestamp_ns > now) return now;
    return (int64_t)f.timestamp_ns;
}

/* before the first work of a frame goes to the GPU (cheap to call at every submission). How long it waited, ns */
static inline int64_t frame_pace_wait(struct frame_pace *p)
{
    if (p->waited) return 0;
    p->waited = 1;
    if (!p->on || p->fence < 0) return 0;
    const int64_t from = frame_pace_now();
    int64_t t = from;
    if (frame_pace_done(p->fence, FP_MAX_WAIT_MS)) {
        const int64_t part = (int64_t)(p->before * FP_GAP_PART), end = frame_pace_end(p->fence) + (part < FP_GAP_NS ? part : FP_GAP_NS);
        if ((t = frame_pace_now()) < end) {
            struct timespec at = { (time_t)(end / 1000000000LL), (long)(end % 1000000000LL) };
            while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &at, NULL) == EINTR) {}
            t = end;
        }
    }
    p->slept += t - from;
    p->idle = t - from < 500000 ? p->idle + 1 : 0;
    return t - from;
}

/* before a swap that itself waits for the last frame (Mesa's eglSwapBuffers does, so that one always looks done after it) */
static inline void frame_pace_swapping(struct frame_pace *p) { p->running = p->fence >= 0 && !frame_pace_done(p->fence, 0); }

/* a frame was presented; fence: its end on the GPU (a sync fd of the caller's, copied; -1: done). 1: pacing began or (-1) ended with this frame */
static inline int frame_pace_presented(struct frame_pace *p, int fence)
{
    const int64_t now = frame_pace_now(), took = p->last ? now - p->last : 0;
    const int queued = p->running || (p->fence >= 0 && !frame_pace_done(p->fence, 0));
    int change = 0;
    p->running = 0;
    if (p->fence >= 0) close(p->fence);
    p->fence = fence >= 0 ? dup(fence) : -1;
    p->waited = 0;
    p->last = now;
    if (took <= 0 || took > 500000000LL) { p->behind = 0; return 0; }  /* the first one, or a pause */
    if (!p->on) {
        p->frame = p->frame <= 0 ? (double)took : p->frame + ((double)took - p->frame) * 0.3;
        p->behind = queued ? p->behind + 1 : 0;
        if (p->paced > 0 && p->behind == FP_BEHIND) {  /* as slow without it: the scene got heavier, it was not the pacing */
            if (p->frame > p->paced * 0.92) p->off_until = p->off = 0;
            p->paced = 0;
        }
        if (p->behind >= FP_BEHIND && now >= p->off_until) {
            p->on = 1; p->before = p->frame; p->idle = p->judged = 0; p->sum = 0; p->slept = 0;
            change = 1;
        }
        return change;
    }
    if (p->idle >= FP_IDLE) change = -1;  /* the GPU is no longer full */
    else if (p->judged < FP_SETTLE + FP_JUDGE && ++p->judged > FP_SETTLE) {
        p->sum += (double)took;
        if (p->judged == FP_SETTLE + FP_JUDGE) {
            if (p->sum / FP_JUDGE > p->before * FP_WORSE) {
                p->off = p->off <= 0 ? FP_OFF_NS : p->off < 32 * FP_OFF_NS ? p->off * 2 : p->off;
                p->off_until = now + p->off;
                p->paced = p->sum / FP_JUDGE;
                change = -1;
            } else p->off = 0;
        }
    }
    if (change) { p->on = p->behind = 0; p->frame = (double)took; }
    return change;
}

static inline void frame_pace_end_all(struct frame_pace *p)
{
    if (p->fence >= 0) close(p->fence);
    p->fence = -1;
    p->on = 0;
}

#if defined(__cplusplus) && defined(__ANDROID__)
#include <log/log.h>

#include <cstdlib>
#include <cstring>

#include "../HostEnvironment.h"
#include "GpuPriority.h"

namespace apklayer::pace {

// the host's environment, read once: 0 off, 1 on, 2 on and it says when it begins and ends
inline int mode() {
    static const int m = [] {
        const char* e = apklayer::hostGetenv("APKLAYER_FRAME_PACE");
        const char* fg = apklayer::hostGetenv("APKLAYER_FRAMEGEN");
        if (!e || !strcmp(e, "0")) return 0;
        return !strcmp(e, "2") || (fg && atoi(fg) >= 2) ? (!strcmp(e, "stats") ? 2 : 1) : 0;
    }();
    return m;
}
inline bool enabled() { return mode() && apklayer::gpu::isAppProcess(); }  // never SurfaceFlinger's own GL
inline void presented(frame_pace* p, int fence) {
    const int change = frame_pace_presented(p, fence);
    if (change && mode() == 2) ALOGI("frame pace: %s (a frame every %.1f ms, waited %.1f ms in all)", change > 0 ? "begins, the GPU is full" : "ends", p->frame / 1e6, p->slept / 1e6);
}

}  // namespace apklayer::pace
#endif
