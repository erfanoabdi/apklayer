/* Feather, the cheap motion engine for frame generation (apklayer patch, a prototype: APKLAYER_FRAMEGEN_ENGINE=feather): a small sibling of sharpen_flow.h without its small objects,
 * camera model and sharp samples. sharpen_feather.c; used by sharpen_fg.c. */
#ifndef APKLAYER_SHARPEN_FEATHER_H
#define APKLAYER_SHARPEN_FEATHER_H
#include <GLES2/gl2.h>

struct sfeather;
int sfeather_wanted(void);  /* APKLAYER_FRAMEGEN_ENGINE=feather */
/* the program builders as sflow_create's. NULL: no half-float targets (GLES 3 with EXT_color_buffer_half_float or _float), or a shader did not build */
struct sfeather *sfeather_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs), GLuint (*built)(GLuint prog));
/* sflow_draw's contract: the picture at t of a and b into fbo (ow x oh), the pair's motion made at its first picture. 0, or -1: nothing drawn */
int sfeather_draw(struct sfeather *l, int ext, GLuint a, GLuint b, long long ida, long long idb, float t, int ow, int oh, GLuint fbo);
void sfeather_trim(struct sfeather *l);  /* its pictures go back, the programs stay */
#endif
