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
/* The newest finished measurement in us, then forgets it; -1: none (not finished yet, or no extension). */
double gt_take(struct gtimer *g);
#endif
