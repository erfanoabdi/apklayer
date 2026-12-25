/* Motion-compensated frame generation (apklayer patch; sharpen_flow.h). Written here: no local project has a GLES block matcher to reuse (Mesa,
 * AOSP and the reference trees carry none at this level), and it is small.
 *
 * Per pair (prev a, next b), once:
 *   1. pyramids of a and b holding luma Y and chroma Cb, Cr: 1/4 of the output size (a [1 3 3 1] tent over 8 x 8 pixels), 1/8 and 1/16 (tents),
 *      1/32 (a box). The tent aliases fine patterns less than a box and keeps the cost smooth for the sub-texel fits;
 *   2. at 1/32: for every texel the displacement D (prev -> next) of +-6 texels (~+-190 px at 3440 wide) whose 3x3 forward match a(x) - b(x + D)
 *      costs least, with a small cost per texel of length (flat areas stay still; forward: a symmetric match on a nearly flat background cannot tell
 *      +D from -D). The match cost everywhere: colour SAD (chroma x2: two surfaces of the same brightness differ in colour; x3 lost a flash and
 *      fine repeats) plus a soft census of the luma (robust to a flash); a tap off the frame costs a constant (no match of the clamped edge);
 *   3. a global motion model (translation, zoom and roll about the centre) from the most common 1/32 vector and two grid searches on the 1/4 level:
 *      a candidate at every later step, so camera motion is not quantized to the field's texels;
 *   4. at 1/16, then 1/8: the symmetric 3x3 match a(x - D/2) - b(x + D/2) (taps 2.5 texels apart) around the level above's vector, +-2 texels, the zero
 *      vector where it matches clearly better, and the global vector; at 1/8 then a sub-texel fit;
 *   5. three propagation passes at 1/8 (itself, a 4-neighbour or the global vector, with a smoothness term: textureless areas take their
 *      surroundings' motion); the last refines to a quarter texel on the 1/4 level (zero-mean luma SAD: a flash does not bias it);
 *   6. two edge-aware smoothing passes (a weighted vector median, 6 then 4 texels apart, neighbours moved along the camera's zoom / roll);
 *   7. an edge snap (FS_SNAP): a texel takes a nearby vector that matches clearly better (an object's motion spills into its surroundings at 1/8);
 *   8. a check on the full-resolution frames (FS_VERIFY): its vector or the global one, then a sub-pixel fit (fine repeats such as a fence are mush
 *      in the pyramid, so the field there was a pixel off);
 *   9. the camera model refit to the finished field (FS_GFIT: the grid search misses zoom / roll by pixels at the borders), an occlusion fill
 *      (FS_OCC: where nothing matches both frames, the background vector and the one frame that sees it) and the static (HUD) mask (FS_SMASK, on
 *      the field before step 8: on its sub-pixel vectors the mask's patch tests fail and search on, 2.8 ms a pair on mp100 against 0.4), its holes
 *      filled (FS_SFILL: a pixel the same in a and b between marked ones, a bar's flat inside, a glyph over a bright sky; both it and the picture look at the
 *      mask only near its marks, FS_SCELL).
 *  10. the cut test (FS_CUTN, FS_CUT): where the field carries little of a into b, every picture of the pair is b.
 * The field is kept as 16 bits a component in an RGBA8 target (hi, lo bytes; the decode is linear, so LINEAR sampling interpolates vectors).
 * Per picture at t: D from the four field texels round the pixel (bilinear where they agree; at an edge between motions, the one whose samples match
 * best); near the border (the match reached off the picture) the vector inside plus the model's change; within a pixel or so of the model, the model.
 * a at x - t D and b at x + (1 - t) D, blended at t; a sample off the picture or on the static mask gives way to the other one (at t's brightness).
 * Where they disagree, the vectors 4 field texels away and the global one are tried (by a ratio); a remaining miss is a small object (a particle,
 * whose surround matches: the sample that looks like the other frame's, alone) or an occlusion (FS_OCC's side alone); else the result moves toward
 * the nearer frame's warped sample by the part of the miss a one-pixel shift does not explain; where standing still explains the pixel clearly
 * better, the plain blend with the anti-ghost snap takes over (FS_MIX's rule).
 * Static content over a moving world (a HUD): the mask marks pixels about the same in a and b whose patch neither their own motion nor the camera's
 * carries, and pixels (translucent text, thin lines over a flat world) that no motion explains as well as standing still; the picture takes the layer there and on its ring: the
 * plain blend plus the moving world's share of the pixel (1 - alpha, from a - b against the world's own change) moved along the motion.
 * The two samples are bilinear, or sharp (sflow_draw's sharp: Catmull-Rom, clamped, bilinear on hard thin edges) where the GPU budget allows.
 * Light (sflow_draw's sharp < 0, the half averaged with ZeroFG's picture): no step 8 and no occlusion fill: the average hides what they gain. Its samples
 * are bilinear where a sharpening after it gives back the detail they lose (-1), else sharp (-2).
 * Light and shown alone (sharp -3, -4: the hybrid without ZeroFG's half while the GPU is full): the pair's field made finer once (FS_LK), and where the four field texels
 * differ their four pictures blended, not one chosen.
 * A brightness change between a and b (a flash, a fade) is measured once per pair (FS_GAIN, ignored within 2 %): costs, smoothing weights, the
 * mask and the picture's misses compare a * k with b. */
#include "sharpen_flow.h"
#include "sharpen_obj.h"
#include <GLES2/gl2ext.h>
#include <stdlib.h>
#include <string.h>

#define VSCALE 4.0  /* a displacement of +-1/(2*VSCALE) uv (an eighth of the picture) fits the encoding */

struct sflow {
    GLuint gain, verify[2], smask[2], scell, hcell, sfill[2], down[2], half, search, refine, refine1, prop, propsub, smooth, snap, occ, interp[2], interp_cr[2], gvote, gmode, gfit, gcost[2], gcol[2], gmin[2], gfin, cutn, cut, lk;  /* [0] 2D sources, [1] external */
    struct { long long id; struct rt l[4]; int used; } py[3];  /* luma pyramids (1/4, 1/8, 1/16, 1/32) of the last frames, by the caller's frame number: a
                                                             * frame is the b of one pair and the a of the next, so each is built once */
    int tick;
    struct rt mv32, mv16, tmv, sm0, cm8, cn;               /* the coarse fields, the propagation's other target, the static mask before its fill, its 8-pixel cells, the cut test's grid */
    struct rt gv, gm, gc[2], gcl[2], gp[2];                    /* the global model's steps: the 1/32 vectors' votes, their mode, cost grids, column minima, grid minima */
    struct { long long a, b; struct rt mv, fv, sm, cm, hc, gk, gmv, gf, oc; int ok, fine; } c[2];  /* the last two pairs: field, the finer one of a picture shown alone (fine: made), static mask, its cells, the HUD's cells, brightness gain (blue: 1 = a cut), global model */
    int next;
    struct sobj *obj;  /* the hybrid's small objects, made at its first picture */
    GLuint (*prog)(const char *fs), (*prog_2d)(const char *fs), (*built)(GLuint prog);  /* NULL: they did not build */
};

#include "sharpen_flow_fs.h"

/* FS_INTERP with its bilinear samples swapped for the sharp ones; built by both prog functions */
static GLuint prog_sharp(GLuint (*prog)(const char *fs))
{
    const char *m = strstr(FS_INTERP, SAMPLES_BILINEAR);
    size_t n = strlen(FS_INTERP), mb = strlen(SAMPLES_BILINEAR), sb = strlen(SAMPLES_SHARP);
    char *t = m ? malloc(n - mb + sb + 1) : NULL;
    if (!t) return 0;
    memcpy(t, FS_INTERP, (size_t)(m - FS_INTERP)); memcpy(t + (m - FS_INTERP), SAMPLES_SHARP, sb); strcpy(t + (m - FS_INTERP) + sb, m + mb);
    GLuint g = prog(t);
    free(t);
    return g;
}

struct sflow *sflow_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs), GLuint (*built)(GLuint prog))
{
    struct sflow *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->prog = prog; f->prog_2d = prog_2d; f->built = built;
    f->down[1] = prog(FS_DOWN); f->down[0] = prog_2d(FS_DOWN);
    f->half = prog(FS_HALF); f->search = prog(FS_SEARCH); f->refine = prog(FS_REFINE2); f->refine1 = prog(FS_REFINE1); f->prop = prog(FS_PROP);
    f->propsub = prog(FS_PROPSUB); f->smooth = prog(FS_SMOOTH); f->snap = prog(FS_SNAP);
    f->gvote = prog(FS_GVOTE); f->gmode = prog(FS_GMODE); f->gcost[0] = prog(FS_GCOST_T); f->gcol[0] = prog(FS_GCOL_T); f->gmin[0] = prog(FS_GMIN_T);
    f->gcost[1] = prog(FS_GCOST_A); f->gcol[1] = prog(FS_GCOL_A); f->gmin[1] = prog(FS_GMIN_A); f->gfin = prog(FS_GFIN); f->gfit = prog(FS_GFIT);
    f->interp[1] = prog(FS_INTERP); f->interp[0] = prog_2d(FS_INTERP); f->smask[1] = prog(FS_SMASK); f->smask[0] = prog_2d(FS_SMASK); f->gain = prog(FS_GAIN); f->occ = prog(FS_OCC);
    f->verify[1] = prog(FS_VERIFY); f->verify[0] = prog_2d(FS_VERIFY); f->sfill[1] = prog(FS_SFILL); f->sfill[0] = prog_2d(FS_SFILL); f->scell = prog(FS_SCELL); f->hcell = prog(FS_HCELL);
    f->interp_cr[1] = prog_sharp(prog); f->interp_cr[0] = prog_sharp(prog_2d);  /* optional: without it the samples stay bilinear */
    f->cutn = prog(FS_CUTN); f->cut = prog(FS_CUT); f->lk = prog(FS_LK);  /* optional: without it the light field stays as it is */
    GLuint *all[] = { &f->gain, &f->verify[0], &f->verify[1], &f->smask[0], &f->smask[1], &f->scell, &f->hcell, &f->sfill[0], &f->sfill[1], &f->down[0], &f->down[1], &f->half, &f->search, &f->refine,
        &f->refine1, &f->prop, &f->propsub, &f->smooth, &f->snap, &f->occ, &f->interp[0], &f->interp[1], &f->interp_cr[0], &f->interp_cr[1], &f->gvote, &f->gmode, &f->gfit, &f->gcost[0], &f->gcost[1],
        &f->gcol[0], &f->gcol[1], &f->gmin[0], &f->gmin[1], &f->gfin, &f->cutn, &f->cut, &f->lk };
    for (unsigned i = 0; i < sizeof all / sizeof *all; i++) *all[i] = built(*all[i]);  /* after all were started: the driver builds them side by side */
    if (!f->cutn || !f->cut || !f->down[0] || !f->down[1] || !f->half || !f->search || !f->refine || !f->refine1 || !f->prop || !f->propsub || !f->smooth || !f->snap || !f->interp[0] || !f->interp[1] || !f->smask[0] || !f->smask[1] || !f->gain || !f->occ || !f->verify[0] || !f->verify[1] || !f->scell || !f->hcell || !f->sfill[0] || !f->sfill[1]
        || !f->gvote || !f->gmode || !f->gcost[0] || !f->gcol[0] || !f->gmin[0] || !f->gcost[1] || !f->gcol[1] || !f->gmin[1] || !f->gfin || !f->gfit) { free(f); return NULL; }  /* programs stay with the context */
    for (int i = 0; i < 3; i++) f->py[i].id = -1;
    return f;
}

#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
/* the static mask's target: one channel (GL_R8, GLES 3) where it renders, a quarter of RGBA8's bandwidth (the mask is read on every picture);
 * else RGBA8 */
static int mask_ensure(struct rt *r, int w, int h)
{
    if (r->w == w && r->h == h) return 1;
    if (r->fbo) glDeleteFramebuffers(1, &r->fbo);
    if (r->tex) glDeleteTextures(1, &r->tex);
    r->fbo = r->tex = 0; r->w = r->h = 0;
    for (int fmt = 0; fmt < 2; fmt++) {
        glGenTextures(1, &r->tex);
        glBindTexture(GL_TEXTURE_2D, r->tex);
        if (fmt == 0) glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, NULL);
        else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        for (int i = 0; i < 32 && glGetError() != GL_NO_ERROR; i++) {}  /* bounded: a lost context may answer for ever */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &r->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->tex, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) { r->w = w; r->h = h; return 1; }
        glDeleteFramebuffers(1, &r->fbo); glDeleteTextures(1, &r->tex); r->fbo = r->tex = 0;
    }
    return 0;
}

static void pass(GLuint prog, GLuint fbo, int w, int h)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glUseProgram(prog);
    glUniform2f(glGetUniformLocation(prog, "px"), 1.0f / (float)w, 1.0f / (float)h);
}

static void bind(GLuint prog, const char *name, int unit, GLenum target, GLuint tex)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(target, tex);
    glUniform1i(glGetUniformLocation(prog, name), unit);
}

/* the mask's cells (FS_SCELL) for NEAR */
static void cells(GLuint prog, const struct rt *cm, int unit, int ow, int oh)
{
    bind(prog, "cm", unit, GL_TEXTURE_2D, cm->tex);
    glUniform2f(glGetUniformLocation(prog, "cs"), (float)ow / (32.0f * (float)cm->w), (float)oh / (32.0f * (float)cm->h));
}

static void tri(void) { glDrawArrays(GL_TRIANGLES, 0, 3); }

static void refine(GLuint prog, struct rt *la, struct rt *lb, struct rt *coarse, struct rt *gmv, struct rt *dst, GLuint gk)
{
    pass(prog, dst->fbo, dst->w, dst->h);
    bind(prog, "la", 0, GL_TEXTURE_2D, la->tex); bind(prog, "lb", 1, GL_TEXTURE_2D, lb->tex); bind(prog, "cmv", 2, GL_TEXTURE_2D, coarse->tex);
    bind(prog, "gmv", 3, GL_TEXTURE_2D, gmv->tex); bind(prog, "gk", 6, GL_TEXTURE_2D, gk);
    tri();
}

/* the luma pyramid of frame id (source tex), built now unless kept: its index, or -1; `keep` is not evicted */
static int pyramid(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint tex, long long id, const int *w, const int *h, int keep)
{
    for (int i = 0; i < 3; i++) if (f->py[i].id == id && f->py[i].l[0].w == w[0] && f->py[i].l[0].h == h[0]) { f->py[i].used = ++f->tick; return i; }
    int k = -1;
    for (int i = 0; i < 3; i++) if (i != keep && (k < 0 || f->py[i].used < f->py[k].used)) k = i;
    f->py[k].id = -1;
    for (int i = 0; i < 4; i++) if (!rt_ensure(&f->py[k].l[i], w[i], h[i])) return -1;
    GLuint dp = f->down[ext ? 1 : 0];
    pass(dp, f->py[k].l[0].fbo, w[0], h[0]); bind(dp, "src", 0, ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D, tex); tri();
    for (int i = 1; i < 4; i++) {  /* the tent for the 1/8 and 1/16 levels (matched to a texel and below), the box for 1/32 */
        pass(f->half, f->py[k].l[i].fbo, w[i], h[i]); bind(f->half, "src", 0, GL_TEXTURE_2D, f->py[k].l[i - 1].tex);
        glUniform2f(glGetUniformLocation(f->half, "spx"), i < 3 ? 1.0f / (float)w[i - 1] : 0.0f, i < 3 ? 1.0f / (float)h[i - 1] : 0.0f);
        tri();
    }
    f->py[k].id = id;
    f->py[k].used = ++f->tick;
    return k;
}

#define NP 6  /* field passes after REFINE1: 3 propagation, 2 smoothing (6 then 4 texels apart), the edge snap */
/* the motion field of the pair (a, b) (frame numbers ida, idb): its cache entry, or -1 */
static int field(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, int ow, int oh, int light)
{
    int w[4], h[4];
    w[0] = (ow + 3) / 4; h[0] = (oh + 3) / 4;
    for (int i = 1; i < 4; i++) { w[i] = (w[i - 1] + 1) / 2; h[i] = (h[i - 1] + 1) / 2; }
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb && f->c[i].mv.w == w[1] && f->c[i].mv.h == h[1] && f->c[i].sm.w == ow && f->c[i].sm.h == oh) return i;
    int k = f->next;
    f->next ^= 1;
    f->c[k].ok = f->c[k].fine = 0;
    if (!rt_ensure(&f->mv32, w[3], h[3]) || !rt_ensure(&f->mv16, w[2], h[2]) || !rt_ensure(&f->tmv, w[1], h[1]) || !rt_ensure(&f->c[k].mv, w[1], h[1])
        || !rt_ensure(&f->gv, 8, 8) || !rt_ensure(&f->gm, 1, 1) || !rt_ensure(&f->gc[0], 33, 33) || !rt_ensure(&f->gcl[0], 33, 1) || !rt_ensure(&f->gp[0], 1, 1)
        || !rt_ensure(&f->gc[1], 17, 17) || !rt_ensure(&f->gcl[1], 17, 1) || !rt_ensure(&f->gp[1], 1, 1) || !rt_ensure(&f->c[k].gmv, 3, 1) || !rt_ensure(&f->c[k].oc, w[1], h[1]))
        return -1;
    int pa = pyramid(f, rt_ensure, ext, a, ida, w, h, -1);
    int pb = pa < 0 ? -1 : pyramid(f, rt_ensure, ext, b, idb, w, h, pa);
    if (pb < 0) return -1;
    struct rt *la = f->py[pa].l, *lb = f->py[pb].l, *fin = light ? &f->c[k].mv : &f->tmv, *oth = light ? &f->tmv : &f->c[k].mv;  /* fin: the field the passes end in (light: the pair's own, no FS_VERIFY after it) */
    if (!rt_ensure(&f->c[k].gk, 1, 1)) return -1;
    pass(f->gain, f->c[k].gk.fbo, 1, 1); bind(f->gain, "la", 0, GL_TEXTURE_2D, la[3].tex); bind(f->gain, "lb", 1, GL_TEXTURE_2D, lb[3].tex); tri();
    GLuint gk = f->c[k].gk.tex;
    pass(f->search, f->mv32.fbo, w[3], h[3]); bind(f->search, "la", 0, GL_TEXTURE_2D, la[3].tex); bind(f->search, "lb", 1, GL_TEXTURE_2D, lb[3].tex); bind(f->search, "gk", 6, GL_TEXTURE_2D, gk); tri();
    for (int m = 0; m < 2; m++) {
        GLuint p = m ? f->gmode : f->gvote;
        pass(p, m ? f->gm.fbo : f->gv.fbo, m ? 1 : 8, m ? 1 : 8); bind(p, "cmv", 0, GL_TEXTURE_2D, f->mv32.tex);
        if (m) bind(p, "gv", 1, GL_TEXTURE_2D, f->gv.tex);
        glUniform2f(glGetUniformLocation(p, "cpx"), 1.0f / (float)w[3], 1.0f / (float)h[3]); tri();
    }
    for (int m = 0; m < 2; m++) {  /* the global translation, then zoom / roll on top of it */
        int n = m ? 17 : 33;
        GLuint p = f->gcost[m];
        pass(p, f->gc[m].fbo, n, n); bind(p, "la", 0, GL_TEXTURE_2D, la[0].tex); bind(p, "lb", 1, GL_TEXTURE_2D, lb[0].tex);
        bind(p, "gm", 2, GL_TEXTURE_2D, f->gm.tex); bind(p, "gp", 3, GL_TEXTURE_2D, f->gp[0].tex);
        glUniform2f(glGetUniformLocation(p, "opx"), 1.0f / (float)ow, 1.0f / (float)oh); tri();
        pass(f->gcol[m], f->gcl[m].fbo, n, 1); bind(f->gcol[m], "gc", 0, GL_TEXTURE_2D, f->gc[m].tex); tri();
        pass(f->gmin[m], f->gp[m].fbo, 1, 1); bind(f->gmin[m], "gc", 0, GL_TEXTURE_2D, f->gc[m].tex); bind(f->gmin[m], "gcl", 1, GL_TEXTURE_2D, f->gcl[m].tex); tri();
    }
    pass(f->gfin, f->c[k].gmv.fbo, 3, 1); bind(f->gfin, "gm", 0, GL_TEXTURE_2D, f->gm.tex); bind(f->gfin, "gp", 1, GL_TEXTURE_2D, f->gp[0].tex);
    bind(f->gfin, "ga", 2, GL_TEXTURE_2D, f->gp[1].tex); glUniform2f(glGetUniformLocation(f->gfin, "opx"), 1.0f / (float)ow, 1.0f / (float)oh); tri();
    refine(f->refine, &la[2], &lb[2], &f->mv32, &f->c[k].gmv, &f->mv16, gk);
    refine(f->refine1, &la[1], &lb[1], &f->mv16, &f->c[k].gmv, NP % 2 ? oth : fin, gk);
    for (int it = 0; it < NP; it++) {  /* propagation, smoothing, the edge snap: ping-pong, ending in fin */
        int last = (NP - 1 - it) % 2 == 0;
        struct rt *src = last ? oth : fin, *dst = last ? fin : oth;
        GLuint pp = it == 2 ? f->propsub : it >= 5 ? f->snap : it > 2 ? f->smooth : f->prop;  /* pass 2 (the last propagation) also fits the sub-texel position, 3 and 4 smooth, 5 snaps edges */
        pass(pp, dst->fbo, w[1], h[1]);
        bind(pp, "la", 0, GL_TEXTURE_2D, la[1].tex); bind(pp, "lb", 1, GL_TEXTURE_2D, lb[1].tex); bind(pp, "mv", 2, GL_TEXTURE_2D, src->tex); bind(pp, "gmv", 5, GL_TEXTURE_2D, f->c[k].gmv.tex); bind(pp, "gk", 6, GL_TEXTURE_2D, gk);
        if (it == 3 || it == 4) glUniform1f(glGetUniformLocation(pp, "sp"), it == 3 ? 6.0f : 4.0f);
        if (it == 2 || it >= 5) { bind(pp, "la0", 3, GL_TEXTURE_2D, la[0].tex); bind(pp, "lb0", 4, GL_TEXTURE_2D, lb[0].tex); }
        tri();
    }
    GLenum target = ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    if (!light) {
        GLuint vp = f->verify[ext ? 1 : 0];
        pass(vp, f->c[k].mv.fbo, w[1], h[1]);
        bind(vp, "texA", 0, target, a); bind(vp, "texB", 1, target, b); bind(vp, "mv", 2, GL_TEXTURE_2D, f->tmv.tex); bind(vp, "gmv", 3, GL_TEXTURE_2D, f->c[k].gmv.tex); bind(vp, "gk", 4, GL_TEXTURE_2D, gk);
        glUniform2f(glGetUniformLocation(vp, "opx"), 1.0f / (float)ow, 1.0f / (float)oh); tri();
    }
    if (!rt_ensure(&f->c[k].gf, 3, 1)) return -1;
    pass(f->gfit, f->c[k].gf.fbo, 3, 1); bind(f->gfit, "mv", 0, GL_TEXTURE_2D, f->c[k].mv.tex); bind(f->gfit, "gmv", 1, GL_TEXTURE_2D, f->c[k].gmv.tex);
    glUniform2f(glGetUniformLocation(f->gfit, "cpx"), 1.0f / (float)w[1], 1.0f / (float)h[1]); glUniform2f(glGetUniformLocation(f->gfit, "opx"), 1.0f / (float)ow, 1.0f / (float)oh); tri();
    if (light) { glBindFramebuffer(GL_FRAMEBUFFER, f->c[k].oc.fbo); glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT); }  /* side 0: no occlusion */
    else {
        pass(f->occ, f->c[k].oc.fbo, w[1], h[1]);  /* the occlusion fill, from the final field */
        bind(f->occ, "mv", 2, GL_TEXTURE_2D, f->c[k].mv.tex);
        bind(f->occ, "gmv", 5, GL_TEXTURE_2D, f->c[k].gf.tex); bind(f->occ, "gk", 6, GL_TEXTURE_2D, gk); bind(f->occ, "la", 0, GL_TEXTURE_2D, la[0].tex); bind(f->occ, "lb", 1, GL_TEXTURE_2D, lb[0].tex); tri();
    }
    if (!mask_ensure(&f->c[k].sm, ow, oh) || !mask_ensure(&f->sm0, ow, oh) || !mask_ensure(&f->cm8, (ow + 7) / 8, (oh + 7) / 8) || !mask_ensure(&f->c[k].cm, (ow + 31) / 32, (oh + 31) / 32) || !mask_ensure(&f->c[k].hc, (ow + 7) / 8, (oh + 7) / 8)) return -1;
    GLuint mp = f->smask[ext ? 1 : 0];
    pass(mp, f->sm0.fbo, ow, oh);
    bind(mp, "texA", 0, target, a); bind(mp, "texB", 1, target, b); bind(mp, "mv", 2, GL_TEXTURE_2D, fin->tex); bind(mp, "gmv", 3, GL_TEXTURE_2D, f->c[k].gf.tex); bind(mp, "gk", 4, GL_TEXTURE_2D, gk);
    glUniform2f(glGetUniformLocation(mp, "msz"), (float)f->c[k].mv.w, (float)f->c[k].mv.h);
    tri();
    for (int i = 0; i < 2; i++) {  /* its cells: 8 pixels, then 32 */
        struct rt *src = i ? &f->cm8 : &f->sm0, *dst = i ? &f->c[k].cm : &f->cm8;
        pass(f->scell, dst->fbo, dst->w, dst->h); bind(f->scell, "sm", 2, GL_TEXTURE_2D, src->tex);
        glUniform2f(glGetUniformLocation(f->scell, "spx"), 1.0f / (float)src->w, 1.0f / (float)src->h); glUniform1f(glGetUniformLocation(f->scell, "d"), i ? 1.0f : 2.0f);
        tri();
    }
    GLuint fp = f->sfill[ext ? 1 : 0];  /* the mask's holes filled */
    pass(fp, f->c[k].sm.fbo, ow, oh);
    bind(fp, "texA", 0, target, a); bind(fp, "texB", 1, target, b); bind(fp, "sm", 2, GL_TEXTURE_2D, f->sm0.tex); bind(fp, "gk", 4, GL_TEXTURE_2D, gk); cells(fp, &f->c[k].cm, 7, ow, oh);
    tri();
    if (f->c[k ^ 1].ok && f->c[k ^ 1].b == ida) {  /* where this mask and the pair's before both have marks (without a pair before, FS_ZCAS asks nothing) */
        GLuint hp = f->hcell;
        pass(hp, f->c[k].hc.fbo, f->c[k].hc.w, f->c[k].hc.h); bind(hp, "sm", 2, GL_TEXTURE_2D, f->c[k].sm.tex); bind(hp, "sp", 3, GL_TEXTURE_2D, f->c[k ^ 1].sm.tex);
        glUniform2f(glGetUniformLocation(hp, "spx"), 1.0f / (float)ow, 1.0f / (float)oh); tri();
    }
    if (!rt_ensure(&f->cn, CUTW, CUTH)) return -1;
    pass(f->cutn, f->cn.fbo, CUTW, CUTH); bind(f->cutn, "la", 0, GL_TEXTURE_2D, la[0].tex); bind(f->cutn, "lb", 1, GL_TEXTURE_2D, lb[0].tex); bind(f->cutn, "mv", 2, GL_TEXTURE_2D, f->c[k].mv.tex);
    glUniform2f(glGetUniformLocation(f->cutn, "lpx"), 1.0f / (float)w[0], 1.0f / (float)h[0]); tri();
    glColorMask(GL_FALSE, GL_FALSE, GL_TRUE, GL_FALSE);    /* beside the gain: a texture of its own would be the picture pass's ninth (GLES 2 has eight) */
    pass(f->cut, f->c[k].gk.fbo, 1, 1); bind(f->cut, "cn", 0, GL_TEXTURE_2D, f->cn.tex); tri();
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glActiveTexture(GL_TEXTURE0);
    f->c[k].a = ida; f->c[k].b = idb;
    f->c[k].ok = 1;
    return k;
}

/* pair k's light field made finer (FS_LK) for pictures shown alone, once a pair: the field to draw with. Beside the pair's own: the hybrid may draw the pair again */
static struct rt *fine(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, int k, int ow, int oh)
{
    struct rt *mv = &f->c[k].mv, *fv = &f->c[k].fv;
    int w[4], h[4];
    if (f->c[k].fine) return fv;
    w[0] = (ow + 3) / 4; h[0] = (oh + 3) / 4;
    for (int i = 1; i < 4; i++) { w[i] = (w[i - 1] + 1) / 2; h[i] = (h[i - 1] + 1) / 2; }
    int pa = f->lk && rt_ensure(fv, mv->w, mv->h) ? pyramid(f, rt_ensure, ext, a, f->c[k].a, w, h, -1) : -1;
    int pb = pa < 0 ? -1 : pyramid(f, rt_ensure, ext, b, f->c[k].b, w, h, pa);
    if (pb < 0) return mv;
    pass(f->lk, fv->fbo, fv->w, fv->h);
    bind(f->lk, "la0", 0, GL_TEXTURE_2D, f->py[pa].l[0].tex); bind(f->lk, "lb0", 1, GL_TEXTURE_2D, f->py[pb].l[0].tex);
    bind(f->lk, "mv", 2, GL_TEXTURE_2D, mv->tex); bind(f->lk, "gk", 3, GL_TEXTURE_2D, f->c[k].gk.tex); tri();
    f->c[k].fine = 1;
    return fv;
}

void sflow_trim(struct sflow *f)
{
    if (!f) return;
    struct rt *r[] = { &f->mv32, &f->mv16, &f->tmv, &f->sm0, &f->cm8, &f->c[0].mv, &f->c[0].fv, &f->c[0].oc, &f->c[0].sm, &f->c[0].cm, &f->c[0].hc, &f->c[1].mv, &f->c[1].fv, &f->c[1].oc, &f->c[1].sm, &f->c[1].cm, &f->c[1].hc };
    for (unsigned i = 0; i < sizeof r / sizeof *r + 12; i++) {
        struct rt *t = i < sizeof r / sizeof *r ? r[i] : &f->py[(i - sizeof r / sizeof *r) / 4].l[(i - sizeof r / sizeof *r) % 4];
        if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
        if (t->tex) glDeleteTextures(1, &t->tex);
        memset(t, 0, sizeof *t);
    }
    f->c[0].ok = f->c[1].ok = 0;
    for (int i = 0; i < 3; i++) f->py[i].id = -1;
    sobj_trim(f->obj);
}

int sflow_draw(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, float t, float ag,
               int sharp, int ow, int oh, GLuint fbo)
{
    if (!f || ida < 0 || idb < 0 || ida == idb) return -1;
    int k = field(f, rt_ensure, ext, a, b, ida, idb, ow, oh, sharp < 0);
    if (k < 0) return -1;
    GLuint ip = (sharp > 0 || sharp == -2 || sharp == -4) && f->interp_cr[ext ? 1 : 0] ? f->interp_cr[ext ? 1 : 0] : f->interp[ext ? 1 : 0];
    GLenum target = ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    struct rt *mv = sharp <= -3 ? fine(f, rt_ensure, ext, a, b, k, ow, oh) : &f->c[k].mv;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, ow, oh);
    glUseProgram(ip);
    bind(ip, "texA", 0, target, a);
    bind(ip, "texB", 1, target, b);
    bind(ip, "mv", 2, GL_TEXTURE_2D, mv->tex);
    bind(ip, "sm", 3, GL_TEXTURE_2D, f->c[k].sm.tex); bind(ip, "gk", 4, GL_TEXTURE_2D, f->c[k].gk.tex); bind(ip, "gmv", 5, GL_TEXTURE_2D, f->c[k].gf.tex); bind(ip, "oc", 6, GL_TEXTURE_2D, f->c[k].oc.tex); cells(ip, &f->c[k].cm, 7, ow, oh);
    glUniform2f(glGetUniformLocation(ip, "opx"), 1.0f / (float)ow, 1.0f / (float)oh);
    glUniform2f(glGetUniformLocation(ip, "msz"), (float)f->c[k].mv.w, (float)f->c[k].mv.h);
    glUniform1f(glGetUniformLocation(ip, "t"), t < 0 ? 0 : t > 1 ? 1 : t);
    glUniform1f(glGetUniformLocation(ip, "ag"), ag);
    glUniform1f(glGetUniformLocation(ip, "al"), sharp <= -3 ? 1.0f : 0.0f);
    tri();
    glActiveTexture(GL_TEXTURE0);
    return 0;
}

GLuint sflow_static(struct sflow *f, long long ida, long long idb)
{
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb) return f->c[i].sm.tex;
    return 0;
}

void sflow_motion(struct sflow *f, long long ida, long long idb, GLuint *mv, GLuint *gmv)
{
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb) { *mv = f->c[i].mv.tex; *gmv = f->c[i].gf.tex; return; }
}

GLuint sflow_hud_cells(struct sflow *f, long long ida, long long idb, float *sx, float *sy)
{
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb) {
        *sx = (float)f->c[i].sm.w / (8.0f * (float)f->c[i].hc.w); *sy = (float)f->c[i].sm.h / (8.0f * (float)f->c[i].hc.h);
        return f->c[i].hc.tex;
    }
    return 0;
}

int sflow_objects(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, float t, int ow, int oh, GLuint fbo, GLuint o1, GLuint o2, int window)
{
    int k = -1, pa = -1, pb = -1;
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb) k = i;
    for (int i = 0; i < 3; i++) { if (f->py[i].id == ida) pa = i; if (f->py[i].id == idb) pb = i; }
    if (k < 0 || pa < 0 || pb < 0 || !f->prog) return -1;
    if (!f->obj && !(f->obj = sobj_create(f->prog, f->prog_2d, f->built))) { f->prog = NULL; return -1; }
    struct sobj_in in = { ext, a, b, f->py[pa].l[0].tex, f->py[pb].l[0].tex, f->c[k].mv.tex, f->c[k].gf.tex, f->c[k].gk.tex, f->c[k].sm.tex, o1, o2, f->py[pa].l[0].w, f->py[pa].l[0].h, ida, idb, window, 0, 0 };
    if (f->c[k ^ 1].ok && f->c[k ^ 1].b == ida) for (int i = 0; i < 3; i++) if (f->py[i].id == f->c[k ^ 1].a) { in.lp = f->py[i].l[0].tex; in.gp = f->c[k ^ 1].gf.tex; }
    return fbo ? sobj_draw(f->obj, rt_ensure, &in, t, ow, oh, fbo) : sobj_pair(f->obj, rt_ensure, &in, ow, oh);
}

GLuint sflow_static_before(struct sflow *f, long long ida)
{
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].b == ida) return f->c[i].sm.tex;
    return 0;
}

GLuint sflow_cut(struct sflow *f, long long ida, long long idb)
{
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb) return f->c[i].gk.tex;
    return 0;
}
