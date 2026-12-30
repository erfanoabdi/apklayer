/* Feather, the cheap motion engine (apklayer patch; sharpen_feather.h). Fewer passes than sharpen_flow.c for GPUs that have little to spare. Per frame, once: Y, Cb, Cr at 1/4, 1/8,
 * 1/16 and 1/32 of the size. Per pair (prev a, next b), once:
 *   1. the brightness gain (a flash is no motion);
 *   2. at 1/32 a full search, at 1/16 and 1/8 the vectors round the texel, then single steps;
 *   3. a weighted vector median;
 *   4. two least-squares steps on the 1/4 level (a fraction of a pixel);
 *   5. the cut test, then all the picture needs in one texel: vector, static share (a HUD), gain or cut.
 * Per picture: one pass, three reads for most pixels (FS_LPIC). The fields are half floats: no encoding, and the picture's one read is filtered. */
#include "sharpen_feather.h"
#include "sharpen_smaa.h"  /* struct rt */
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sharpen_feather_fs.h"

#ifndef GL_RGBA16F
#define GL_RGBA16F 0x881A
#endif
#ifndef GL_HALF_FLOAT
#define GL_HALF_FLOAT 0x140B
#endif

enum { P_DOWN0, P_DOWN1, P_HALF, P_GAIN, P_TURN, P_TURNMIN, P_SEARCH, P_REF, P_LK, P_SMOOTH, P_CUTN, P_CUT, P_PACK0, P_PACK1, P_PIC0, P_PIC1, P_N };  /* 0: 2D sources, 1: external */
struct sfeather {
    GLuint p[P_N];
    struct { long long id; struct rt l[4]; int used; } py[3];
    int tick, next;
    struct rt gk, tn, tc, gl, mv32, mv16, t0, t1, cn, ct;
    struct { long long a, b; struct rt mf; int ok; } c[2];  /* the last two pairs */
};

static void rt_drop(struct rt *r)
{
    if (r->fbo) glDeleteFramebuffers(1, &r->fbo);
    if (r->tex) glDeleteTextures(1, &r->tex);
    memset(r, 0, sizeof *r);
}

/* a target of w x h, bytes or half floats: 1, or 0 */
static int target(struct rt *r, int w, int h, int half)
{
    if (r->fbo && r->w == w && r->h == h) return 1;
    rt_drop(r);
    glGenTextures(1, &r->tex);
    glBindTexture(GL_TEXTURE_2D, r->tex);
    if (half) glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA16F, w, h, 0, GL_RGBA, GL_HALF_FLOAT, NULL);
    else glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    for (int i = 0; i < 32 && glGetError() != GL_NO_ERROR; i++) {}  /* bounded: a lost context may answer for ever */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &r->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { rt_drop(r); return 0; }
    r->w = w; r->h = h;
    return 1;
}

struct sfeather *sfeather_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs), GLuint (*built)(GLuint prog))
{
    struct sfeather *l = calloc(1, sizeof *l);
    if (!l) return NULL;
    if (!target(&l->gk, 1, 1, 1)) { free(l); return NULL; }
    l->p[P_DOWN0] = prog_2d(FS_LDOWN); l->p[P_DOWN1] = prog(FS_LDOWN); l->p[P_HALF] = prog(FS_LHALF); l->p[P_GAIN] = prog(FS_LGAIN);
    l->p[P_TURN] = prog(FS_LTURN); l->p[P_TURNMIN] = prog(FS_LTURNMIN); l->p[P_SEARCH] = prog(FS_LSEARCH); l->p[P_REF] = prog(FS_LREF); l->p[P_LK] = prog(FS_LLK); l->p[P_SMOOTH] = prog(FS_LSMOOTH);
    l->p[P_CUTN] = prog(FS_LCUTN); l->p[P_CUT] = prog(FS_LCUT); l->p[P_PACK0] = prog_2d(FS_LPACK); l->p[P_PACK1] = prog(FS_LPACK); l->p[P_PIC0] = prog_2d(FS_LPIC); l->p[P_PIC1] = prog(FS_LPIC);
    int ok = 1;
    for (int i = 0; i < P_N; i++) if (!(l->p[i] = built(l->p[i]))) ok = 0;  /* after all were started: the driver builds them side by side */
    if (!ok) { rt_drop(&l->gk); free(l); return NULL; }  /* programs stay with the context */
    for (int i = 0; i < 3; i++) l->py[i].id = -1;
    fprintf(stderr, "[sharpen] frame generation: Feather, the cheap motion engine\n");
    return l;
}

static GLuint begin(struct sfeather *l, int prog, const struct rt *dst)
{
    GLuint p = l->p[prog];
    glBindFramebuffer(GL_FRAMEBUFFER, dst->fbo);
    glViewport(0, 0, dst->w, dst->h);
    glUseProgram(p);
    glUniform2f(glGetUniformLocation(p, "px"), 1.0f / (float)dst->w, 1.0f / (float)dst->h);
    return p;
}

static void tex(GLuint p, const char *name, int unit, GLenum tgt, GLuint t)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(tgt, t);
    glUniform1i(glGetUniformLocation(p, name), unit);
}
static void tex2(GLuint p, const char *name, int unit, const struct rt *r) { tex(p, name, unit, GL_TEXTURE_2D, r->tex); }
static void size2(GLuint p, const char *name, int w, int h) { glUniform2f(glGetUniformLocation(p, name), 1.0f / (float)w, 1.0f / (float)h); }
static void tri(void) { glDrawArrays(GL_TRIANGLES, 0, 3); }

/* frame id's pyramid, built now unless kept (each frame is b of one pair and a of the next): its index, or -1; `keep` is not evicted */
static int pyramid(struct sfeather *l, int ext, GLuint src, long long id, const int *w, const int *h, int keep)
{
    int k = -1;
    for (int i = 0; i < 3; i++) if (l->py[i].id == id && l->py[i].l[0].w == w[0] && l->py[i].l[0].h == h[0]) { l->py[i].used = ++l->tick; return i; }
    for (int i = 0; i < 3; i++) if (i != keep && (k < 0 || l->py[i].used < l->py[k].used)) k = i;
    l->py[k].id = -1;
    for (int i = 0; i < 4; i++) if (!target(&l->py[k].l[i], w[i], h[i], 0)) return -1;
    GLuint p = begin(l, ext ? P_DOWN1 : P_DOWN0, &l->py[k].l[0]);
    tex(p, "src", 0, ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D, src); tri();
    for (int i = 1; i < 4; i++) { p = begin(l, P_HALF, &l->py[k].l[i]); tex2(p, "src", 0, &l->py[k].l[i - 1]); tri(); }
    l->py[k].id = id; l->py[k].used = ++l->tick;
    return k;
}

/* a search or refinement of la and lb into dst, below the coarser field cmv (NULL: none) */
static void match(struct sfeather *l, int prog, const struct rt *la, const struct rt *lb, const struct rt *cmv, const struct rt *dst)
{
    GLuint p = begin(l, prog, dst);
    tex2(p, "la", 0, la); tex2(p, "lb", 1, lb); tex2(p, "gk", 2, &l->gk);
    if (prog == P_SEARCH) tex2(p, "gl", 3, &l->gl);
    if (cmv) { tex2(p, "cmv", 3, cmv); size2(p, "cpx", cmv->w, cmv->h); }
    tri();
}

/* the pair's field: its cache entry, or -1 */
static int field(struct sfeather *l, int ext, GLuint a, GLuint b, long long ida, long long idb, int ow, int oh)
{
    int w[4], h[4];
    w[0] = (ow + 3) / 4; h[0] = (oh + 3) / 4;
    for (int i = 1; i < 4; i++) { w[i] = (w[i - 1] + 1) / 2; h[i] = (h[i - 1] + 1) / 2; }
    for (int i = 0; i < 2; i++) if (l->c[i].ok && l->c[i].a == ida && l->c[i].b == idb && l->c[i].mf.w == w[1] && l->c[i].mf.h == h[1]) return i;
    int k = l->next;
    l->next ^= 1;
    l->c[k].ok = 0;
    if (!target(&l->gk, 1, 1, 1) || !target(&l->tn, 46, 24, 1) || !target(&l->tc, 46, 1, 1) || !target(&l->gl, 1, 1, 1) || !target(&l->mv32, w[3], h[3], 1) || !target(&l->mv16, w[2], h[2], 1) || !target(&l->t0, w[1], h[1], 1) || !target(&l->t1, w[1], h[1], 1)
        || !target(&l->cn, 32, 18, 0) || !target(&l->ct, 1, 1, 1) || !target(&l->c[k].mf, w[1], h[1], 1)) return -1;
    int pa = pyramid(l, ext, a, ida, w, h, -1), pb = pa < 0 ? -1 : pyramid(l, ext, b, idb, w, h, pa);
    if (pb < 0) return -1;
    struct rt *la = l->py[pa].l, *lb = l->py[pb].l;
    GLenum tgt = ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    GLuint p = begin(l, P_GAIN, &l->gk); tex2(p, "la", 0, &la[3]); tex2(p, "lb", 1, &lb[3]); tri();
    p = begin(l, P_TURN, &l->tn); tex2(p, "la", 0, &la[3]); tex2(p, "lb", 1, &lb[3]); tex2(p, "gk", 2, &l->gk); size2(p, "lpx", w[3], h[3]); tri();
    p = begin(l, P_TURNMIN, &l->tc); tex2(p, "cn", 0, &l->tn); glUniform2f(glGetUniformLocation(p, "st"), 0.0f, 1.0f / 24.0f); glUniform1f(glGetUniformLocation(p, "n"), 24.0f); tri();
    p = begin(l, P_TURNMIN, &l->gl); tex2(p, "cn", 0, &l->tc); glUniform2f(glGetUniformLocation(p, "st"), 1.0f / 46.0f, 0.0f); glUniform1f(glGetUniformLocation(p, "n"), 46.0f); tri();
    match(l, P_SEARCH, &la[3], &lb[3], NULL, &l->mv32);
    match(l, P_REF, &la[2], &lb[2], &l->mv32, &l->mv16);
    match(l, P_REF, &la[1], &lb[1], &l->mv16, &l->t0);
    p = begin(l, P_SMOOTH, &l->t1); tex2(p, "la", 0, &la[1]); tex2(p, "lb", 1, &lb[1]); tex2(p, "mv", 2, &l->t0); tex2(p, "gk", 3, &l->gk); glUniform1f(glGetUniformLocation(p, "sp"), 3.0f); tri();
    p = begin(l, P_LK, &l->t0); tex2(p, "la", 0, &la[0]); tex2(p, "lb", 1, &lb[0]); tex2(p, "mv", 2, &l->t1); tex2(p, "gk", 3, &l->gk); tri();
    p = begin(l, P_CUTN, &l->cn); tex2(p, "la", 0, &la[0]); tex2(p, "lb", 1, &lb[0]); tex2(p, "mv", 2, &l->t0); tex2(p, "gv", 3, &l->gl); size2(p, "lpx", w[0], h[0]); tri();
    p = begin(l, P_CUT, &l->ct); tex2(p, "cn", 0, &l->cn); tex2(p, "gk", 1, &l->gk); tri();
    p = begin(l, ext ? P_PACK1 : P_PACK0, &l->c[k].mf); tex(p, "texA", 0, tgt, a); tex(p, "texB", 1, tgt, b); tex2(p, "mv", 2, &l->t0); tex2(p, "ct", 3, &l->ct); size2(p, "opx", ow, oh); tri();
    l->c[k].a = ida; l->c[k].b = idb; l->c[k].ok = 1;
    return k;
}

int sfeather_draw(struct sfeather *l, int ext, GLuint a, GLuint b, long long ida, long long idb, float t, int ow, int oh, GLuint fbo)
{
    if (!l || ida < 0 || idb < 0 || ida == idb) return -1;
    int k = field(l, ext, a, b, ida, idb, ow, oh);
    if (k < 0) return -1;
    GLenum tgt = ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    const struct rt out = { .fbo = fbo, .w = ow, .h = oh };
    GLuint p = begin(l, ext ? P_PIC1 : P_PIC0, &out);
    tex(p, "texA", 0, tgt, a); tex(p, "texB", 1, tgt, b); tex2(p, "mf", 2, &l->c[k].mf);
    glUniform2f(glGetUniformLocation(p, "msz"), (float)l->c[k].mf.w, (float)l->c[k].mf.h);
    glUniform1f(glGetUniformLocation(p, "t"), t);
    tri();
    glActiveTexture(GL_TEXTURE0);
    return 0;
}

void sfeather_trim(struct sfeather *l)
{
    if (!l) return;
    struct rt *r[] = { &l->tn, &l->tc, &l->gl, &l->mv32, &l->mv16, &l->t0, &l->t1, &l->cn, &l->c[0].mf, &l->c[1].mf };
    for (unsigned i = 0; i < sizeof r / sizeof *r; i++) rt_drop(r[i]);
    for (int i = 0; i < 3; i++) { l->py[i].id = -1; for (int j = 0; j < 4; j++) rt_drop(&l->py[i].l[j]); }
    l->c[0].ok = l->c[1].ok = 0;
}
