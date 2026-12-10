/* The temporal stabiliser of the render filter (GLES backend, apklayer patch, not AMD's): see sharpen_temporal.c. */
#ifndef APKLAYER_SHARPEN_TEMPORAL_H
#define APKLAYER_SHARPEN_TEMPORAL_H
#include "sharpen_smaa.h"  /* struct rt */

struct tmpl;

/* The context current; `prog` is sharpen.c's shader builder. NULL when a shader does not build (then there is no temporal pass). */
struct tmpl *tmpl_create(GLuint (*prog)(const char *fs), int src2d);  /* src2d: the source is a plain GL_TEXTURE_2D (the neural pass's snapshot), else the app's external image */
/* Blends the previous output into the finished one (out_tex / out_fbo: the output slot, ow x oh) where the app's picture (the external texture `src`, sw x sh) changed little since the
 * last call, and keeps this output and this source for the next call. The history restarts when a size or `sharp` differs from the last call. `rt_ensure` makes the targets.
 * cas (not 0): the output slot is still empty and RCAS (tmpl_fuse) runs inside the counter pass on the texture cas, strength cas_sharp; -1 when that cannot be done this frame
 * (a restart, no fused pass): then nothing was drawn, the caller draws RCAS into the slot and calls again with cas 0. */
int tmpl_run(struct tmpl *t, GLuint (*rt_ensure)(struct rt *, int, int), GLuint vbo, GLuint out_tex, GLuint out_fbo, int ow, int oh, GLuint src, int sw, int sh, float sharp,
             GLuint cas, float cas_sharp);
/* Builds the counter pass with RCAS in it from fs_cas (sharpen_fsr.h's FS_CAS as sharpen.c builds it): the RCAS output then goes straight into the temporal pass, one output-sized
 * write and read less (ES 3 path only; APKLAYER_SHARPEN_FUSE=0 keeps the passes apart). */
void tmpl_fuse(struct tmpl *t, const char *fs_cas);
void tmpl_drop(struct tmpl *t);  /* the pictures it keeps are freed (the context current); the next tmpl_run makes them again */
void tmpl_free(struct tmpl *t);
#endif
