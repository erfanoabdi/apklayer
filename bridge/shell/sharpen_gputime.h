/* GPU execution time of a run of GLES commands (GL_EXT_disjoint_timer_query; apklayer patch): what frame generation's pictures cost the GPU, without the
 * time they wait behind an app's own work in the queue (a fence measures both). sharpen_gputime.c. */
#ifndef APKLAYER_SHARPEN_GPUTIME_H
#define APKLAYER_SHARPEN_GPUTIME_H
#include <GLES2/gl2.h>

struct gtimer {
    int state;            /* 0 untried, 1 ready, -1 no extension */
    unsigned q[4];        /* a ring of queries */
    int pending[4], head, active;
    double last_us;       /* the newest finished measurement (-1: none since the last gt_take) */
    void *gen, *begin, *end, *get_u, *get_u64, *get_iv;
};

/* With the context current: start timing (collects finished queries first, without waiting). */
void gt_begin(struct gtimer *g);
/* With the same context current: stop timing. */
void gt_end(struct gtimer *g);
int gt_stop(struct gtimer *g);  /* gt_end without its flush, for a caller that flushes next: 1 a query was ended */
/* The newest finished measurement in us, then forgets it; -1: none (not finished yet, or no extension). */
double gt_take(struct gtimer *g);

/* When passes really ended on the GPU (APKLAYER_FRAMEGEN_TRACE): a GPU timestamp before each fence (us of the GPU's own clock). A fence may signal
 * long after. Results are read without waiting, a few pictures later. */
#define GE_MAX 32
struct gends {
    int on, state;        /* on: asked for; state as gtimer's */
    unsigned q[GE_MAX];
    long long sub[GE_MAX], out_sub[GE_MAX], out_end[GE_MAX];  /* submitted (0: not in flight); the finished ones */
    int head, n_out;
    void *counter, *get_u, *get_u64;
};
/* With the context current, before the fence of a pass is made. */
void ge_mark(struct gends *g);

/* The render filter's passes one by one (a test knob, APKLAYER_SHARPEN_PASSTIME=N): GPU timestamps between the passes, the mean of each pass printed every N frames.
 * It waits for the results at the end of each frame, so it slows a frame down: for measurements only. */
#define GM_MAX 8
struct gmarks {
    int state;            /* 0 untried, 1 on, -1 off */
    int n, frames, every;
    unsigned q[GM_MAX];
    const char *name[GM_MAX];
    double sum[GM_MAX];   /* us since the previous mark, summed over frames */
    void *counter, *get_u64;
};
/* With the context current: a timestamp after the pass `name` ("start" first in a frame). */
void gm_mark(struct gmarks *m, const char *name);
/* The frame's marks read (blocking) and summed; printed every N frames. */
void gm_frame(struct gmarks *m);
#endif
