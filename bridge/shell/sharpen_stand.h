/* A stand-in for the render filter in a process of its own, while a window's pass is being made (sharpen_stand.c). Every call returns at once; -1: it is gone, stand_end it */
#ifndef APKLAYER_SHARPEN_STAND_H
#define APKLAYER_SHARPEN_STAND_H
#include <stdint.h>
#include <sys/types.h>
#include "sharpen.h"

struct stand;
struct stand_picture { int rc, slot, fresh; struct sharpen_out out; };  /* rc: sharpen_render's; out: the slot's dmabuf, when it is a fresh one (its fd is the caller's, else -1) */

int stand_knob(int field, int otherwise);                 /* a number of APKLAYER_FILTER_STANDIN (sharpen_stand.c) */
int stand_pictures(void);                                  /* answers so far, for tests */
int stand_wanted(const dev_t *gpu);                        /* this GPU's driver takes seconds to make a pass */
struct stand *stand_start(const uint64_t *mods, int n);    /* the output's modifiers, as sharpen_accept */
int stand_fd(const struct stand *st);                      /* readable: stand_take */
int stand_import(struct stand *st, int buf, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod);
int stand_forget(struct stand *st, int buf);
int stand_ready(struct stand *st, int buf, int ow, int oh, float sharp);  /* answered once it can draw without a wait for its compiler */
int stand_draw(struct stand *st, int buf, int ow, int oh, float sharp);   /* answered when the picture is drawn: buf is not read any more. One at a time */
int stand_take(struct stand *st, struct stand_picture *p); /* 1: the answer, 0: not yet */
void stand_release(struct stand *st, int slot);            /* the compositor is done with it */
void stand_end(struct stand *st, int hung);                /* hung: it is killed */
void stand_reap(void);                                     /* now and then */
int sharpen_stand_main(int argc, char **argv);             /* that process: apklayer-shell --stand-in <modifiers> */
#endif
