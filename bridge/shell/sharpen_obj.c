/* Small moving objects in the hybrid's pictures (apklayer patch; sharpen_obj.h).
 * Neither ZeroFG nor sharpen_flow.c finds the motion of something small (a damage number, a marker, a projectile): both search coarse levels and
 * smooth, so half way between a and b the background matches and the object shows double or not at all. This pass draws those over the finished mix.
 * Per pair, on the 1/4 and 1/8 levels of the pyramid:
 *   1. what of a and of b neither standing still, the camera nor the field explains (FS_ORES); in a only what was unexplained the pair before too:
 *      an object, not background that came into view;
 *   2. from the most unexplained point of each 16 x 16 pixels, a search over +-96 pixels among b's unexplained texels alone (FS_OSEARCH, FS_OBEST);
 *   3. a vector stays only where most of its neighbours agree (FS_OVOTE, twice): this keeps lists and posts, which match one period off too, as they were;
 *   4. the vector fitted on the full-size frames, or dropped (FS_OFIT);
 *   5. a window that b brings (FS_ONEW, FS_OBOX, FS_OGRO): shown whole from b, a dialogue does not come in halves;
 * per picture: the vectors at their place at t (FS_OAT), and FS_ODRAW over the picture. Pixels without a trusted motion keep the mix. */
#include "sharpen_obj.h"
#include <GLES2/gl2ext.h>
#include <stdlib.h>
#include <string.h>
#include "sharpen_obj_fs.h"

struct sobj {
    GLuint res, pack, dil, max, search, best, vote, fit[2], isnew, box, gro, zone, at, cov, cls, draw[2];
    struct rt o4, lbr, r32, o5, o1, o2;
    struct { long long a, b; struct rt rs, rd, ob, nw, zn, cv; } c[2];
    int next;
};

struct sobj *sobj_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs))
{
    struct sobj *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    const struct { GLuint *p; const char *fs; } ps[] = { { &o->res, FS_ORES }, { &o->dil, FS_ODIL }, { &o->max, FS_OMAX }, { &o->pack, FS_OPACK }, { &o->best, FS_OBEST }, { &o->search, FS_OSEARCH }, { &o->vote, FS_OVOTE },
        { &o->isnew, FS_ONEW }, { &o->box, FS_OBOX }, { &o->gro, FS_OGRO }, { &o->zone, FS_OZONE }, { &o->at, FS_OAT }, { &o->cov, FS_OCOV }, { &o->cls, FS_OCLS }, { &o->fit[1], FS_OFIT }, { &o->draw[1], FS_ODRAW } };
    for (unsigned i = 0; i < sizeof ps / sizeof *ps; i++) if (!(*ps[i].p = prog(ps[i].fs))) { free(o); return NULL; }
    if (!(o->fit[0] = prog_2d(FS_OFIT)) || !(o->draw[0] = prog_2d(FS_ODRAW))) { free(o); return NULL; }
    o->c[0].a = o->c[1].a = -1;
    return o;
}
static GLuint P;
static void pass(GLuint prog, const struct rt *r) { glBindFramebuffer(GL_FRAMEBUFFER, r->fbo); glViewport(0, 0, r->w, r->h); glUseProgram(P = prog); glUniform2f(glGetUniformLocation(prog, "px"), 1.0f / (float)r->w, 1.0f / (float)r->h); }
static void bind(const char *n, int u, GLenum tg, GLuint tex) { glActiveTexture(GL_TEXTURE0 + u); glBindTexture(tg, tex); glUniform1i(glGetUniformLocation(P, n), u); }
static void T(const char *n, int u, GLuint tex) { bind(n, u, GL_TEXTURE_2D, tex); }
static void v2(const char *n, int w, int h) { glUniform2f(glGetUniformLocation(P, n), 1.0f / (float)w, 1.0f / (float)h); }
static void tri(void) { glDrawArrays(GL_TRIANGLES, 0, 3); }

int sobj_pair(struct sobj *o, GLuint (*ens)(struct rt *, int, int), const struct sobj_in *i, int ow, int oh)
{
    GLenum tg = i->ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    int k = -1;
    for (int j = 0; j < 2; j++) if (o->c[j].a == i->ida && o->c[j].b == i->idb) k = j;
    if (k < 0) {
        k = o->next; o->next ^= 1; o->c[k].a = -1;
        int w = i->lw, h = i->lh, w1 = (w + 1) / 2, h1 = (h + 1) / 2, w3 = (w + 7) / 8, h3 = (h + 7) / 8;
        struct rt *rs = &o->c[k].rs, *rd = &o->c[k].rd, *ob = &o->c[k].ob, *zn = &o->c[k].zn, *nw = &o->c[k].nw, *cv = &o->c[k].cv, *o1 = &o->o1, *o2 = &o->o2;
        if (!ens(rs, w, h) || !ens(&o->o4, (w + 3) / 4, (h + 3) / 4) || !ens(&o->lbr, w, h) || !ens(rd, w, h) || !ens(ob, w1, h1) || !ens(nw, w1, h1) || !ens(cv, w1, h1) || !ens(zn, w3, h3) || !ens(&o->r32, w3, h3) || !ens(&o->o5, (w + 3) / 4 * 7, (h + 3) / 4 * 7) || !ens(o1, w1, h1) || !ens(o2, w1, h1)) return -1;
        int pv = o->c[k ^ 1].a >= 0 && o->c[k ^ 1].b == i->ida;
        GLuint pt = pv ? o->c[k ^ 1].rs.tex : 0;
        pass(o->res, rs); T("la", 0, i->la); T("lb", 1, i->lb); T("mv", 2, i->mv); T("gmv", 3, i->gmv); T("gk", 4, i->gk); T("pv", 5, pt); tri();
        pass(o->dil, rd); T("tex", 0, rs->tex); tri();
        pass(o->pack, &o->lbr); T("lb", 0, i->lb); T("rs", 1, rs->tex); tri();
        pass(o->max, &o->r32); T("tex", 0, rd->tex); v2("spx", w, h); tri();
        pass(o->search, &o->o5); T("la", 0, i->la); T("lb", 1, o->lbr.tex); T("rs", 2, rs->tex); T("rd", 3, rd->tex); T("rm", 4, o->r32.tex); T("gk", 5, i->gk); v2("lpx", w, h); v2("rpx", w3, h3); tri();
        pass(o->best, &o->o4); T("tex", 0, o->o5.tex); T("rs", 1, rs->tex); T("rd", 2, rd->tex); T("mv", 3, i->mv); v2("spx", o->o5.w, o->o5.h); v2("lpx", w, h); tri();
        for (int q = 0; q < 2; q++) {
            pass(o->vote, q ? o1 : o2); T("la", 0, i->la); T("lb", 1, o->lbr.tex); T("rs", 2, rs->tex); T("ob", 3, q ? o2->tex : o->o4.tex);
            if (!q) { glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST); glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); }
            glUniform1f(glGetUniformLocation(P, "sp"), q ? 1.0f : 2.0f); T("gk", 4, i->gk); T("rd", 5, rd->tex); v2("lpx", w, h); tri();
        }
        pass(o->fit[i->ext ? 1 : 0], ob); bind("texA", 0, tg, i->a); bind("texB", 1, tg, i->b); T("ob", 3, o1->tex); T("gk", 4, i->gk); T("gmv", 5, i->gmv); v2("opx", ow, oh); tri();
        if (pv) {
            pass(o->isnew, o1); T("rs", 0, rs->tex); T("ob", 1, ob->tex); T("pv", 2, pt); tri();
            for (int q = 0; q < 4; q++) {
                GLuint p = q < 2 ? o->box : o->gro;
                pass(p, q == 3 ? nw : q % 2 ? o1 : o2); T("tex", 0, q % 2 ? o2->tex : o1->tex);
                glUniform2f(glGetUniformLocation(p, "ax"), q % 2 ? 0.0f : 1.0f / (float)w1, q % 2 ? 1.0f / (float)h1 : 0.0f); glUniform1f(glGetUniformLocation(p, "last"), (float)(q == 1)); tri();
            }
        } else { glBindFramebuffer(GL_FRAMEBUFFER, nw->fbo); glClearColor(0, 0, 0, 0); glClear(GL_COLOR_BUFFER_BIT); }
        pass(o->zone, zn); T("ob", 0, ob->tex); T("nw", 1, nw->tex); T("gk", 2, i->gk); v2("spx", w1, h1); tri();
        pass(o->at, o1); T("ob", 0, ob->tex); T("zn", 1, zn->tex); glUniform1f(glGetUniformLocation(P, "t"), 1.0f); tri();
        pass(o->cov, cv); T("ob", 0, ob->tex); T("at", 1, o1->tex); T("rd", 2, rd->tex); tri();
        o->c[k].a = i->ida; o->c[k].b = i->idb;
    }
    glActiveTexture(GL_TEXTURE0);
    return k;
}

int sobj_draw(struct sobj *o, GLuint (*ens)(struct rt *, int, int), const struct sobj_in *i, float t, int ow, int oh, GLuint fbo)
{
    GLenum tg = i->ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    int k = sobj_pair(o, ens, i, ow, oh);
    if (k < 0) return -1;
    struct rt *ob = &o->c[k].ob, *rs = &o->c[k].rs, *rd = &o->c[k].rd, *cv = &o->c[k].cv, *zn = &o->c[k].zn, *at = &o->o1, *cl = &o->o2;
    if (!ens(at, ob->w, ob->h) || !ens(cl, ob->w, ob->h)) return -1;
    pass(o->at, at); T("ob", 0, ob->tex); T("zn", 1, zn->tex); glUniform1f(glGetUniformLocation(P, "t"), t); tri();
    pass(o->cls, cl); T("at", 0, at->tex); T("cv", 1, cv->tex); T("nw", 2, o->c[k].nw.tex); T("zn", 3, zn->tex); T("gmv", 4, i->gmv); glUniform1f(glGetUniformLocation(P, "t"), t); tri();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, ow, oh); glUseProgram(P = o->draw[i->ext ? 1 : 0]);
    bind("texA", 0, tg, i->a); bind("texB", 1, tg, i->b); T("at", 2, at->tex); T("rs", 3, rs->tex); T("rd", 4, rd->tex); T("cl", 5, cl->tex); T("cv", 6, cv->tex); T("gmv", 7, i->gmv); T("gk", 8, i->gk); T("sm", 9, i->sm); T("zf", 10, i->zf); T("of", 11, i->of);
    v2("opx", ow, oh); glUniform2f(glGetUniformLocation(P, "msz"), (float)ob->w, (float)ob->h); glUniform1f(glGetUniformLocation(P, "t"), t); tri();
    glActiveTexture(GL_TEXTURE0);
    return 0;
}

void sobj_trim(struct sobj *o)
{
    if (!o) return;
    struct rt *r[] = { &o->o4, &o->lbr, &o->r32, &o->o5, &o->o1, &o->o2 };
    for (unsigned i = 0; i < sizeof r / sizeof *r + 12; i++) {
        unsigned j = i - sizeof r / sizeof *r;
        struct rt *c = &o->c[j / 6 & 1].rs, *t = i < sizeof r / sizeof *r ? r[i] : c + j % 6;
        if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
        if (t->tex) glDeleteTextures(1, &t->tex);
        memset(t, 0, sizeof *t);
    }
    o->c[0].a = o->c[1].a = -1;
}
