/* The shell's optional upscale pass (`apklayer settings` render-filter sgsr1 / neural): a game that renders at a render scale other than the window's
 * pixels is shown through SGSR 1 (sharpen_fast.h) or the neural upscaler instead of the compositor's bilinear stretch. The app's dmabufs are imported into EGL
 * (the first render node that takes them), the result is drawn into a ring
 * of dmabufs the window shows. No Wayland here (the window glue is sharpen_win.c; tests/hals/sharpen-test.c runs this alone). Every function
 * can fail: the caller keeps the zero-copy path then. Single threaded (the shell's main thread). */
#ifndef APKLAYER_SHARPEN_H
#define APKLAYER_SHARPEN_H
#include <stdint.h>
#include <sys/types.h>

struct sharpen;

/* what the compositor needs to import one output buffer (fd: a dup, the caller closes it) */
struct sharpen_out {
    int fd, w, h;
    uint32_t fourcc, stride, offset;
    uint64_t modifier;
};

struct sharpen *sharpen_open(void);
void sharpen_close(struct sharpen *s);
void sharpen_plain(struct sharpen *s);                     /* before sharpen_prepare: only SGSR 1's programs are made (sharpen_stand.c) */

/* The modifiers the compositor takes for XRGB8888 (n may be 0: then only LINEAR output buffers are made, as the caller knows the compositor takes those
 * through its own table); the output ring is allocated with one of them. Before the first sharpen_render. */
void sharpen_accept(struct sharpen *s, const uint64_t *mods, int n);

/* The slow setup alone (the device that takes the sample buffer, EGL, shaders): safe from a helper thread while nothing else uses `s`; sharpen_import
 * calls it itself when it has not run. */
int sharpen_prepare(struct sharpen *s, uint32_t fourcc, int w, int h, int nplanes, const int *fds, const uint32_t *strides, const uint32_t *offsets,
                    uint64_t modifier);

/* one app buffer by index 0..7: its planes as the DMABUF_FRAME message carries them (the caller keeps its fds). */
int sharpen_import(struct sharpen *s, int buf, uint32_t fourcc, int w, int h, int nplanes, const int *fds, const uint32_t *strides,
                   const uint32_t *offsets, uint64_t modifier);
void sharpen_forget(struct sharpen *s, int buf);

/* Anti-aliasing is not a setting: CMAA2 (ultra) runs on a shrunk picture (render scale above 100) and on the neural upscaler's source, SMAA (ultra) where OpenGL ES 3.1
 * compute is missing, none where SMAA is unavailable too; SGSR 1 has none. APKLAYER_SHARPEN_AA=off and =smaa (the SMAA ultra fallback) are test knobs. */

/* Draws buffer `buf` into output slot `*slot` (0..7, the least recently used free one) of out_w x out_h; sharpness 0..1 (off 0, low 0.5, medium 0.87, high 1): SGSR 1's
 * EdgeSharpness by sh_sgsr_sharpness, after the neural pass RCAS's constant exp2(-stops).
 * Returns 0 and the slot, with *fresh set when the slot's dmabuf is new (the caller makes its wl_buffer from sharpen_slot_info), -1 when nothing could be drawn, -2 when all output buffers are held (draw it again after a sharpen_slot_release). */
int sharpen_render(struct sharpen *s, int buf, int out_w, int out_h, float sharpness, int *slot, int *fresh);
/* The same without waiting for the GPU (the shell's main thread): *fence is a sync_file fd that signals when the slot is drawn (the caller polls and closes it,
 * then shows the slot and calls sharpen_render_done), or -1 when it is drawn already. The caller keeps one frame in flight. */
int sharpen_render_async(struct sharpen *s, int buf, int out_w, int out_h, float sharpness, int *slot, int *fresh, int *fence);
void sharpen_render_done(struct sharpen *s);  /* the fence of the last sharpen_render_async signalled: its time counts for the render filter's budget */
/* Frame generation (apklayer patch): a plain blend mix(in[a], in[b], t) of two imported app buffers into output slot *slot of out_w x out_h, t clamped to 0..1
 * (0 = a, 1 = b). Same 0/-1/-2 contract as sharpen_render (0 with the slot and fresh flag set, -1 nothing drawn, -2 all output buffers held — retry after sharpen_slot_release).
 * Reuses sharpen_slot_info / sharpen_slot_release / sharpen_render_done unchanged. */
int framegen_render(struct sharpen *s, int a, int b, float t, int out_w, int out_h, int *slot, int *fresh);
/* The same without waiting for the GPU (as sharpen_render_async): *fence is a sync_file fd that signals when the slot is drawn (poll and close it, show the slot,
 * then call sharpen_render_done), or -1 when it is drawn already. Several may be in flight (framegen.c draws a pair's pictures ahead, each with its fence);
 * -3: ZeroFG's frame contexts all hold pictures still drawing, draw this one later. */
int framegen_render_async(struct sharpen *s, int a, int b, float t, int out_w, int out_h, int *slot, int *fresh, int *fence);
/* The frame numbers (the caller's, one per picture; -1 unknown) of the next framegen draw's two pictures: its motion is estimated once per pair, each frame's luma once
 * (sharpen_flow.c) and the in-between picture drawn along it; unknown or APKLAYER_FRAMEGEN_FLOW=0: the plain blend. */
void framegen_set_pair(struct sharpen *s, long long a, long long b);
/* The motion pass's samples for the next framegen draws: sharp (on, the default; more GPU time a picture) or bilinear (off: framegen.c's GPU budget
 * turns them off before it draws fewer pictures). */
void framegen_set_sharp(struct sharpen *s, int on);
/* 1: where the hybrid runs, the next pictures are our motion pass's half alone: one GL submission, no wait of one API for the other (a full GPU lets the game in
 * between any two that wait for each other). 1: it makes a difference here */
int framegen_set_light(struct sharpen *s, int on);
/* 1: the hybrid does not search for small moving objects (new windows are still shown whole), for a full GPU */
void framegen_set_window_only(struct sharpen *s, int on);
/* The GPU execution time of a recent framegen picture in us (timer queries: without the wait behind the app's work), then forgotten; -1 none. */
void framegen_set_timed(struct sharpen *s, int on);  /* 0: the next pictures go without GL timer queries (framegen_gpu_us then has nothing new of them) */
double framegen_gpu_us(struct sharpen *s);
int framegen_trace_ends(struct sharpen *s, long long *submitted, long long *ended);  /* when a pass was submitted (us, CLOCK_MONOTONIC) and really ended (us of the GPU's own clock), each once; 0: no more. The first call turns it on */
/* The same blend of two output slots a and b (pictures the render filter drew at out_w x out_h, held by the caller: not released until it is done with them),
 * so the filter runs once per app frame and frame generation blends its results. -3: the neural pass holds the instance (not waited for). */
int framegen_slots_render_async(struct sharpen *s, int a, int b, float t, int out_w, int out_h, int *slot, int *fresh, int *fence);
/* Frame generation at the game's size (sharpen_fg.c, apklayer patch): the picture of app buffers a and b at t drawn at their own size, then upscaled by SGSR 1
 * into output slot *slot of out_w x out_h; a == b or t at 0 or 1 (a real frame): the filter on that app buffer alone. sharpness as sharpen_render. Same
 * 0/-1/-2/-3 contract and fence as framegen_render_async; framegen_gpu_us counts the upscale too. */
int framegen_up_render_async(struct sharpen *s, int a, int b, float t, int out_w, int out_h, float sharpness, int *slot, int *fresh, int *fence);
/* After sharpen_prepare, on the same helper thread: frame generation's slow setup, by a picture nobody sees, drawn from the sample buffer the way the window's will be
 * (its own size, SGSR 1 after it, or from filtered pictures) at out_w x out_h. */
enum framegen_how { FRAMEGEN_RAW, FRAMEGEN_UP, FRAMEGEN_SLOTS };
void framegen_prepare(struct sharpen *s, uint32_t fourcc, int w, int h, int nplanes, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t modifier,
                      enum framegen_how how, int out_w, int out_h, float sharpness);
/* The same for buffers already imported (their indices, 2 or more): each one's first use, and output slots for the first pictures. */
void framegen_warm(struct sharpen *s, const int *bufs, int n, enum framegen_how how, int out_w, int out_h, float sharpness);
/* frame generation is idle, or off: its memory goes back until the next draw (off: ZeroFG's Vulkan device too). 0, -1 not now (the neural pass runs) */
int framegen_release(struct sharpen *s, int off);
/* The stillness probe (sharpen_still.c): a small pass that compares app buffers (slots: filtered pictures) a and b; 0 and its fence (-1: done), or -1. Once it
 * signalled, _take gives the share of 16x16 blocks that changed (0..1; -1 unknown). One at a time. */
int framegen_still_async(struct sharpen *s, int a, int b, int slots, int *fence);
double framegen_still_take(struct sharpen *s);
/* The neural upscaler (sharpen_nn.c) instead of SGSR 1 on an upscale; SGSR 1 where it cannot run (ES 3.1 compute or the weights missing). Before sharpen_render, every frame. */
void sharpen_set_neural(struct sharpen *s, int on);
/* Feather, the cheap choice (render-filter feather, framegen-engine feather): its upscaler in SGSR 1's place, its motion engine in ZeroFG's. Best before sharpen_prepare, else the
 * programs are made at the next draw. APKLAYER_SHARPEN_UP=feather and APKLAYER_FRAMEGEN_ENGINE=feather want them for every window */
enum { FEATHER_UP = 1, FEATHER_FG = 2 };
void sharpen_set_feather(struct sharpen *s, int what);
/* 1: the pass gave up for this window (no output buffer at its size, or SGSR 1 over its time budget): its frames are shown as they are */
int sharpen_gave_up(struct sharpen *s, int out_w, int out_h);
/* The neural pass without holding the app's buffer: snapshot `snap` (0 or 1) takes a copy of app buffer `buf` (0: the GPU has made it, `buf` may go back at once; -1: the neural pass cannot
 * take this frame, draw it with sharpen_render), sharpen_render_snapshot draws a snapshot into output slot *slot, then RCAS at `sharpness` as sharpen_render (0, -1 nothing drawn, -2 all output buffers held). */
int sharpen_neural_capture(struct sharpen *s, int buf, int out_w, int out_h, int snap);
int sharpen_render_snapshot(struct sharpen *s, int snap, int out_w, int out_h, float sharpness, int *slot, int *fresh);
int sharpen_slot_info(struct sharpen *s, int slot, struct sharpen_out *out);
void sharpen_slot_release(struct sharpen *s, int slot);   /* the compositor is done with it */
uint32_t sharpen_trimmed(struct sharpen *s);              /* the output slots (bits) whose buffers were freed or made again since the last call: drop their wl_buffers */
int sharpen_slots_free(struct sharpen *s);                 /* output slots not held (made or not yet): framegen leaves the filter some */

/* The GPU was reset (sharpen_reset.c): 1, and for good: the instance draws nothing any more (every call -1); close it and open a new one, importing the app's
 * buffers again. sharpen_check looks now, with the context (a picture submitted before may be lost); sharpen_lost only says what was seen. */
int sharpen_lost(struct sharpen *s);
int sharpen_check(struct sharpen *s);

/* sharpen_ahead.c: work that must not hold the main thread. fn(arg) on the one worker thread, after the jobs before it; sharpen_jobs: those not done yet. */
void sharpen_job(void (*fn)(void *), void *arg);
int sharpen_jobs(void);
void sharpen_close_later(struct sharpen *s);               /* sharpen_close as a job (40 to 500 ms on NVIDIA) */
/* An app with frame generation is being launched: an instance is prepared on the worker (gpu: the compositor's, NULL unknown; mods as sharpen_accept), with an empty
 * shader cache 2 s of the driver's compiler that a window would have waited for. One at a time; not taken for a minute, it goes. */
void sharpen_ahead(const dev_t *gpu, const uint64_t *mods, int n, int neural, int feather);
void sharpen_main_wake(void (*fn)(void));                  /* how the worker wakes the main loop, which then calls sharpen_ahead_tick */
int sharpen_ahead_busy(void);                              /* 1: it is being made */
struct sharpen *sharpen_ahead_take(void);                  /* the instance (the caller's now), or NULL */
/* The main loop's part, at every turn: its thread's first use of GL, and an instance nobody took. ms until it wants to be called again, or -1 */
int sharpen_ahead_tick(void);
/* test aid: the pixels of the last rendered slot (out_w * out_h * 4, XRGB little endian) */
int sharpen_readback(struct sharpen *s, int slot, void *rgba);
#endif
