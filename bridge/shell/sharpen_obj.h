/* Small moving objects in the hybrid's pictures (apklayer patch): sharpen_obj.c; used by sharpen_fg.c's zfg_impl. */
#ifndef APKLAYER_SHARPEN_OBJ_H
#define APKLAYER_SHARPEN_OBJ_H
#include <GLES2/gl2.h>
#include "sharpen_smaa.h"  /* struct rt */
struct sobj;
struct sobj_in { int ext; GLuint a, b, la, lb, mv, gmv, gk, sm, zf, of; int lw, lh; long long ida, idb; int window; GLuint lp, gp; };  /* lp, gp: the pyramid of the frame before a and its camera, or 0 */
struct sobj *sobj_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs), GLuint (*built)(GLuint prog));
void sobj_trim(struct sobj *o);
int sobj_pair(struct sobj *o, GLuint (*rt_ensure)(struct rt *, int, int), const struct sobj_in *in, int ow, int oh);
int sobj_draw(struct sobj *o, GLuint (*rt_ensure)(struct rt *, int, int), const struct sobj_in *in, float t, int ow, int oh, GLuint fbo);
#endif
