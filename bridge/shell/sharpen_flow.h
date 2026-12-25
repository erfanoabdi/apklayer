/* Motion-compensated frame generation (apklayer patch): block motion between two pictures, estimated once per pair on the GPU (GLSL ES 1.00
 * fragment passes, so the GLES 2 fallback context runs it too), and the in-between picture drawn along it. sharpen_flow.c; used by sharpen.c's
 * framegen_impl. */
#ifndef APKLAYER_SHARPEN_FLOW_H
#define APKLAYER_SHARPEN_FLOW_H
#include <GLES2/gl2.h>
#include "sharpen_smaa.h"  /* struct rt */

struct sflow;

/* Needs the context current. prog builds a fragment shader written for samplerExternalOES sources, prog_2d the same with sampler2D (sharpen.c's
 * program / program_2d); both may return a program that is still being built: built waits for it and returns it, or 0 when it does not build. NULL when a
 * shader does not build (frame generation then blends without motion). */
struct sflow *sflow_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs), GLuint (*built)(GLuint prog));
/* The in-between picture at t (0 = a, 1 = b) of sources a and b (external images when ext, else GL_TEXTURE_2D) into the bound framebuffer
 * (viewport ow x oh, the fullscreen triangle's attribute set up), moving the content along the motion of the pair of frames numbered ida, idb (estimated at the
 * first call for it; the last two pairs and three frames' luma pyramids are kept). ag: the anti-ghost strength where the motion does not explain the pictures. sharp: the
 * samples sharper than bilinear (more GPU time a picture; the sources must be ow x oh); < 0: light, for the average with
 * ZeroFG's picture (a cheaper field; -1 bilinear, -2 the sharper samples), or shown alone (-3 and -4: the same with that field made finer). rt_ensure makes the small targets. 0, or -1 (nothing drawn: the caller blends
 * without motion). */
int sflow_draw(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, float t, float ag,
               int sharp, int ow, int oh, GLuint fbo);
/* its pictures go back (made again by the next draw); the programs stay */
void sflow_trim(struct sflow *f);
GLuint sflow_static(struct sflow *f, long long ida, long long idb);  /* the static-content mask (a HUD) of the pair sflow_draw drew last, at the output size */
GLuint sflow_static_before(struct sflow *f, long long ida);  /* the mask of the pair before, the one that ended on frame ida; 0: not kept */
void sflow_motion(struct sflow *f, long long ida, long long idb, GLuint *mv, GLuint *gmv);  /* that pair's motion field and camera model (GLOB, sharpen_flow_enc.h) */
/* where both of those masks have marks, in cells (FS_HCELL; read at p * (sx, sy)): the pair sflow_draw drew last, meant only where sflow_static_before is */
GLuint sflow_hud_cells(struct sflow *f, long long ida, long long idb, float *sx, float *sy);
/* the small objects and new windows over the hybrid's picture in fbo (sharpen_obj.c), o1 and o2 the two it was mixed from; fbo 0: only the pair's work.
 * window: new windows alone */
int sflow_objects(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, float t, int ow, int oh, GLuint fbo, GLuint o1, GLuint o2, int window);
GLuint sflow_cut(struct sflow *f, long long ida, long long idb);  /* the same pair's cut test, 1 x 1: blue 1 where the two frames do not belong together (its pictures are b whole) */
#endif
