/* Frame generation's scheduler state, shared by framegen.c (the queue of pictures drawn ahead, commits, buffer lifetimes) and framegen_clock.c (the app's
 * and the display's clocks, the stride, the pacing statistics). Not a public header: shell.h has the window's interface. Apklayer patch. */
#ifndef APKLAYER_FRAMEGEN_INT_H
#define APKLAYER_FRAMEGEN_INT_H
#ifdef HAVE_SHARPEN
#include "shell.h"
#include "sharpen.h"

#define FG_WIN 9              /* median window of app inter-arrival samples (odd) */
#define FG_MIN_SAMPLES 3      /* before that: cur is shown as it is */
#define FG_SLOT_MISS_MAX 3    /* consecutive all-slots-held draws (none of ours queued) before framegen stops for a while (latch_off) */
#define FG_CYCLE_MS 1000      /* no frame callback for this long: back to the plain present */
#define FG_IDLE_FREE_MS 30000 /* no app frame for this long and nothing queued: the GPU memory goes back until the next one */
#define FG_DRAIN_MS 50        /* cancelled draws: wait at most this for the GPU before their app buffers go back */
#define FG_HANG_MS 1000        /* a picture not drawn after so long: the GPU hangs */
#define FG_RETRY_S 2          /* off after a failure (latch_off): tried again after so long, four times as long each time it fails again ... */
#define FG_RETRY_MAX_S 300    /* ... at most this ... */
#define FG_RETRY_OK_MS 60000  /* ... and from the start once it ran for so long */
#define FG_STRAY 8            /* callbacks in a row off the refresh grid before it starts anew */
#define FG_LATE_START 40      /* % late in the first second before there are fewer pictures (30 later) */
#define FG_LATE_WIN_MS 1000   /* the back-off looks at the pictures of so long at a time (fgc_backoff) */
#define FG_RATE_MS 2000       /* the frame time the stride is picked from is smoothed over so long */
#define FG_RATE_DIP 0.14      /* ... but follows at once a frame time shorter by more than this, and ... */
#define FG_RATE_SLOW 0.2      /* ... one longer by more than this */
#define FG_RATE_SLOW_MS 1000  /* ... after so long: a game that slowed down kept the finer stride for up to 8 s. At 0.14 and 500 ms uneven games changed stride more often (x2) */
#define FG_EASE 0.5           /* a new frame time moves the timeline by at most this part of the time that passes (fgc_ease) */
#define FG_SLACK_US 5000      /* a picture drawn after the callback is committed this long before the next one (fgc_slack_us) */
#define FG_CALM_US 4000       /* ... and this long, plus twice the unevenness, while nothing comes late (fgc_calm) */
#define FG_CALM_S 3           /* nothing late for so long first; after a picture drawn too late at the short slack twice as long each time, ... */
#define FG_CALM_MAX_S 300     /* ... at most this (at once where the compositor took one a refresh later), and from the start once the short slack held for FG_RETRY_OK_MS */
#define FG_MISS_UP 0.34       /* a picture drawn too late for its refresh adds this to fgwin.missed, a second takes FG_MISS_DOWN off: ... */
#define FG_MISS_DOWN 0.08
#define FG_MISS_LO 0.3        /* ... up to here the margin keeps the short slack (one miss now and then), ... */
#define FG_MISS_HI 0.8        /* ... from here on a whole refresh (three misses within a few seconds, or lasting ones every 4 s) */
#define FG_LIGHT_LATE 10      /* more than so many of a hundred pictures of a second late, and FG_LIGHT_FREE_US passed: the cheap ones (fgc_light) */
#define FG_LIGHT_FREE_US 3300 /* ... and back once a pair's first picture, the wait behind the game included, takes less than this, or a third of a refresh */
#define FG_LIGHT_OWN 1.5      /* ... and that is so many times its own GPU time: it waits, and is not just dear (a slow GPU) */
#define FG_LIGHT_BOUND 1.5    /* ... but not when that wait is more than so many game frames */
#define FG_LIGHT_MAX_S 240    /* the full ones are tried again after so long at the latest */
#define FG_NEWEST_N 6         /* so many pairs in a row whose first picture waited for whole game frames (fgc_newest): the game's newest frame alone, ... */
#define FG_NEWEST_FAR 2.5     /* ... or FG_NEWEST_FAR_N in a row that waited for so many game frames, however many pictures still come through: those are as old */
#define FG_NEWEST_FAR_N 4
#define FG_NEWEST_MIX 24      /* APKLAYER_FRAMEGEN_NEWEST=2: ... or half of so many pairs, long and short waits mixed */
#define FG_NEWEST_OUT 0.5     /* ... until that waits for less than this part of a game frame */
#define FG_PHASE_N 32         /* where the last so many frames came between two pictures' refreshes (fgc_phase_cut) */
#define FG_PHASE_GUARD_US 1000 /* so far a pair's first picture stays from the refresh before its own */
#define FG_PHASE_UP 0.01      /* the cut grows by at most this part of the time that passes, ... */
#define FG_PHASE_DOWN 0.1     /* ... and shrinks by this (a load that came: the time is needed) */
#define FG_COARSE_MS 1000     /* a coarser stride is taken after so long of being asked for */
#define FG_FAST_IN 0.05       /* a game's own frames are shown where they are at most this uneven (fgc_fast; in refreshes) for FG_FAST_MS, */
#define FG_FAST_JIT 0.07      /* ... its frames come at most this unevenly (jit_us, in refreshes), and none is longer than a refresh */
#define FG_FAST_OUT 0.12      /* ... until they are more uneven than this for FG_FAST_OUT_MS */
#define FG_FAST_MS 5000
#define FG_FAST_OUT_MS 250
#define FG_FAST_AVG_MS 500    /* the frame time for it is a mean over so long */
#define FG_AHEAD_MAX 9        /* pictures drawn ahead: a pair's refreshes (4 at 30 fps on 120 Hz, 6 at 20 on 120 or 30 on 180, 9 at 20 on 180) */
#define FG_Q (FG_AHEAD_MAX + 1)
#define FG_STILL_EVERY 8      /* while things move, every 8th pair is probed for stillness; while they do not, every pair */
#define FG_TIMED 16           /* one picture in so many has GPU timer queries (the pacing line's figure) */
#define FG_FILTER_SLOTS 3     /* output slots drawing ahead leaves free for the render filter (its next picture and one the compositor still holds) */

/* a picture drawn ahead for refresh idx (the refresh grid's number), or one dropped whose draw has not finished (a zombie: its slot goes back then) */
struct fgpic {
    int slot, fresh, fence, a, b, ready;
    double t;
    long long idx, ms, us;    /* refresh; submitted (ms for the hung-GPU second, us for the GPU time without a timer) */
    int timed, watched;       /* its GPU time is asked for (one in FG_TIMED); its fence is in the main loop's epoll (watch) */
    int first;                /* the first picture of its pair: it carries the pair's motion estimate (its time from submit to done sets the margin) */
    int of_own;               /* the GPU time read with it is the timed picture's before it: that was a full (1) or cheap (2) pair's first (fgwin.own_us) */
    double pos;               /* its place on the app's clock (between its pair's arrivals) */
    long long done, seen; double cost;  /* fgc_trace: its fence signalled, the main loop saw it, its GPU time (us; 0, -1: not known) */
};

struct fgwin {
    struct window *w;
    struct sharpen *s;        /* the window's sharpen instance (sharpen_win_ready) */
    int n;                    /* the multiplier floor (2, 4 or 6) */
    int slots;                /* 0: the pictures are app buffers (no filter on them), 1: output slots the render filter drew (fgwin_picture) */
    int pp, prev, cur;        /* pictures retained for the blend, oldest first (-1 none) */
    long long seq, seqof[16]; /* arrival numbers (seqof[id]: the arrival of the picture in buffer/slot id): a pair's motion is estimated once (sharpen_flow.c) */
    int rel[16], nrel;        /* pictures to give back once no draw in flight reads them */
    int ow, oh;               /* the pictures' size: the window's pixels, the filter's output (slots) or the app's buffer (the raw path) */
    int up, uw, uh;           /* the raw path with the render filter after it (fgwin_upscales): each picture upscaled to uw x uh */
    float up_sharp;
    long long last_us;        /* the app's clock: raw arrival of the last frame */
    long long ia[FG_WIN];
    int ia_n, ia_head;
    double app_us;            /* median inter-arrival */
    double ease_us, ease_t;   /* what the timeline still has to follow of the frame time's last changes, from ease_t on (fgc_ease) */
    double per_was;           /* the refresh period the queue and the stride were made for (fgc_rate_changed) */
    double arr_us;            /* smoothed arrival of cur */
    int fast;                 /* the game runs at a whole multiple of the display's rate: its frames go the plain way (fgwin_rate); 2: over, but the filter still draws one of them */
    double fast_r;            /* the frame time in refreshes, a mean (fgc_fast) */
    long long fast_ms;        /* since when the frame time asks for the other state (0: it does not) */
    double jit_us;            /* mean |arrival - prediction| (the margin) */
    double margin_s;          /* the margin in use (margin_us): margin_f less cut */
    double margin_f, cut;     /* what the frames and draws need, smoothed; what of it the refreshes give anyway (fgc_phase_cut) */
    double phase[FG_PHASE_N]; int phase_n;  /* the last frames' smoothed arrivals, in refreshes of the grid */
    int gpu_none, gpu_fence_only;  /* fences without a timer result; 1: the driver gives none, the fence time is measured */
    int per_cnt;              /* refresh callbacks in a row that disagree with the rate in use (the switch waits for 64) */
    int stride_k;             /* the stride in use: stride_b, or the back-off's where that is larger */
    double stride_r;          /* refreshes an app frame, smoothed, for the stride (fgc_pick_stride) */
    int stride_far, stride_slow;  /* how many refreshes in a row the frame time was far below it, far above it */
    int stride_b, stride_new; /* the multiplier's stride, and how many refreshes in a row another one was asked for (fgc_pick_stride) */
    int back;                 /* the back-off: at least this many refreshes a picture (0, 1: none), while the GPU cannot draw them in time (fgc_backoff) */
    int due, due_late, due_miss;  /* refreshes a picture was due for in this window, those whose picture was late or never came, and those that went by without it */
    int due_wins;             /* the seconds judged so far (fgc_backoff) */
    long long due_ms, back_until, back_try; int back_s;  /* the window's start; when to try a finer stride, the last such try (ms); the wait before the next (s) */
    int light, light_pair;    /* the pictures are the hybrid's cheap half (fgc_light); the same for the pair being drawn: a pair is of one kind */
    int busy, busy_pair;      /* a pair's first picture waits for the GPU: no search for small objects (fgc_light); the same for the pair being drawn */
    int newest, newest_n, newest_far;     /* the game fills the GPU: its newest frame is the picture (fgc_newest); pairs in a row that said so */
    int commits, newest_c[32]; /* new pictures committed; that count at each of the last pairs */
    int frames, newest_mc[FG_NEWEST_MIX]; unsigned newest_seen, newest_mix;  /* the game's frames; at the last pairs that count less them, and a bit each: waited long */
    double newest_us;         /* what those pictures wait, submitted to done, smoothed */
    double first_us;          /* a pair's first picture, submitted to done, smoothed; lat_us leaves out those over 50 ms */
    double own_us; int own_n; /* of that, its own GPU time (0: not known yet; a full one's only while first_us is over fgc_room_us), smoothed; pairs since it was last measured */
    int timed_own;            /* the last timed picture was such a one */
    int can_light;            /* it makes a difference on this GPU (framegen_set_light) */
    long long light_until, light_try; int light_s;  /* as back_until, back_try, back_s */
    double vs_us;             /* the display's clock: a refresh on the grid (0 = unknown) */
    long long vs_n;           /* its number, counted from the first one, also over a restart of the grid (the stride phase, the queue) */
    long long cb_last;        /* the last frame callback (us), for the measured refresh */
    double cb_iv[32]; int cb_n, cb_head;
    int stray;                /* callbacks in a row off the grid (fgc_lock_grid) */
    double per_meas;          /* the measured refresh period (0 = not yet); it wins over the output's figure when they differ (virtual displays, streaming) */
    int per_said;
    double gpu_us;            /* EWMA of a picture's GPU time, for the pacing line */
    double lat_us, lat_dev;   /* a pair's first picture, submit to done (the wait behind the app's GPU work included): mean and mean deviation */
    int dpa, dpb;             /* the pair of the last picture drawn */
    int shown_a, shown_b, shown; double shown_t;  /* the committed picture (shown = 0: none of ours) */
    double arr_of[16];        /* the smoothed arrival of the picture in buffer/slot id (a pair spans its own two arrivals) */
    long long c_idx;          /* the refresh the last commit shows at (-1: none yet): pictures are drawn for later ones only */
    long long pic_idx;        /* the refresh the last new picture was for (c_idx counts repeats and slept refreshes too) */
    struct fgpic q[FG_Q];     /* drawn ahead, by refresh (oldest first) */
    int nq;
    struct fgpic zq[FG_Q];    /* dropped while still drawing */
    int hung;                 /* one of them, or of q, was not drawn within FG_HANG_MS (fgwin_poll) */
    int nz;
    int late;                 /* a refresh came before its picture was drawn: commit it when its fence signals (fgwin_poll) */
    double missed;            /* 0 to 1: how often a draw ended after its refresh lately (FG_MISS_UP): the margin grows with it (fgc_margin_us) */
    int calm; long long calm_t; int calm_s;  /* the short slack is in use (fgc_calm); since when (us), or since when nothing was late; the wait before it (s) */
    double cb_err;            /* mean |callback - grid| (us): how unevenly the compositor composes */
    long long due_c;          /* the refresh the last new picture was committed for shortly before it (-1: none): its callback says whether it made it */
    long long cm_idx, cm_us;  /* the last commit, a repeated picture's too: the refresh it was for, its time */
    int cm_idle;              /* the refresh before that one had no commit (fgc_prompt) */
    int idled;                /* no new picture was due: cur was on screen and nothing newer here, or a still pair held (fgc_backoff) */
    int asleep, slept;        /* no commit until the next picture's refresh: the main loop's timeout wakes us (fgc_wake_us); how often (fgc_may_sleep) */
    long long wait_us;        /* the refresh needs a frame that is due before it: no commit until it is here, or until then (0: not waiting) */
    int waits; long long wake_idx;  /* asleep with nothing queued: the next app frame goes on at once, else the refresh after this one does */
    int no_stamp, tick;       /* the fences tell no signal time: a pair's first picture is watched; pictures drawn (FG_TIMED) */
    int depth;                /* pictures drawn ahead in use (the pacing line) */
    int still, still_run, still_skip;  /* nothing moves (two still pairs in a row); still pairs in a row; pairs since the last probe */
    int still_of[16];         /* the pair that ends in buffer/slot id: 0 moves, 1 still (its older frame stays up), 2 its probe is on the GPU */
    int spa, spb, sfence, swatched; long long sms;  /* the probe in flight: its pair (spb < 0: none), fence (in the main loop's epoll: watch), submit */
    struct wl_callback *cb;   /* our frame callback (NULL = idle) */
    long long cycle_ms;       /* last refresh step (the watchdog; 0 = idle) */
    long long arr_ms;         /* the last app frame (ms), for FG_IDLE_FREE_MS */
    int freed;                /* framegen_release ran since: 1 idle, 2 off (nothing left to free) */
    int dead, slot_misses;    /* dead: off after a failure until retry_ms (fgwin_poll) */
    long long retry_ms, on_ms; int retry_s;  /* when it is tried again, when that was last done (ms); the wait in use (s) */
    long long st_t0, st_last; /* statistics (APKLAYER_FRAMEGEN_DEBUG) */
    long st_calm, st_app, st_draw, st_repeat, st_hold, st_miss, st_redraw, st_still, st_skip;
    double st_pos; long long st_idx;  /* the last commit's place on the app's clock and its refresh (motion stills and skips) */
    double st_sum, st_sum2, st_max;
};

/* framegen_clock.c */
int fgc_tracing(void);
void fgc_trace(const char *fmt, ...) __attribute__((format(printf, 1, 2)));  /* a line a picture, frame and callback (APKLAYER_FRAMEGEN_TRACE) */
int fgc_debug(void);                                         /* the pacing line: on unless APKLAYER_FRAMEGEN_DEBUG=0 */
long long fgc_mono_us(void);
double fgc_period_us(struct fgwin *fg);                      /* the refresh period in use (the output's, or the measured one) */
void fgc_measure_refresh(struct fgwin *fg, long long now);   /* a frame callback came at now */
int fgc_prompt(const struct fgwin *fg, long long now);       /* the callback at now is no refresh: the compositor had nothing to do and took the commit at once */
void fgc_lock_grid(struct fgwin *fg, long long now, int next);  /* after it: the refresh grid (next: the callback before was the refresh before) */
void fgc_track(struct fgwin *fg, long long now);             /* an app frame came at now */
double fgc_ease(const struct fgwin *fg, double disp);        /* added to the timeline at display time disp */
int fgc_rate_changed(struct fgwin *fg);                      /* a callback: 1 = the display runs at another rate now, the queue fits no more */
int fgc_fast(struct fgwin *fg);                              /* after fgc_track: 1 while the game's own frames are as even as generated ones */
double fgc_margin_us(struct fgwin *fg, double per);          /* once a refresh */
double fgc_slack_us(const struct fgwin *fg, double per);     /* a commit is made at least so long before its refresh */
void fgc_calm(struct fgwin *fg, long long now, int late);    /* a refresh; late: a picture came too late for its own (1: drawn too late, 2: the compositor took it a refresh later) */
double fgc_draw_us(const struct fgwin *fg);                  /* what a pair's first picture takes at most, nearly always */
int fgc_pick_stride(struct fgwin *fg, double r);             /* once a refresh */
void fgc_backoff(struct fgwin *fg, double r);                /* once a step */
double fgc_next_display(struct fgwin *fg, long long now, long long *idx);
void fgc_gpu_measure(struct fgwin *fg, double us);
void fgc_stats_motion(struct fgwin *fg, double pos, long long idx);  /* a commit: its picture's place on the app's clock, its refresh */
void fgc_lat_measure(struct fgwin *fg, double us);
double fgc_room_us(struct fgwin *fg);                        /* a pair's first picture done sooner than this: the GPU has room */
int fgc_one_turn(struct fgwin *fg);
void fgc_newest(struct fgwin *fg, double us, int first);            /* a pair's first picture, submit to done */
int fgc_may_sleep(struct fgwin *fg);                         /* the refreshes before the next picture's may go without a commit */
long long fgc_wake_us(struct fgwin *fg);                     /* then: when to commit it */
long long fgc_fence_us(int fd);                              /* when a signalled fence signalled (0: unknown) */
void fgc_stats_picture(struct fgwin *fg, long long now);     /* a new picture went on screen */
#endif
#endif
