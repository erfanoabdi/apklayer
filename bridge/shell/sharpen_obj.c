/* Small moving objects in the hybrid's pictures (apklayer patch; sharpen_obj.h).
 * Neither ZeroFG nor sharpen_flow.c finds the motion of something small (a damage number, a marker, a projectile): both search coarse levels and
 * smooth, so half way between a and b the background matches and the object shows double or not at all. This pass draws those over the finished mix.
 * Per pair, on the pyramid's 1/4 level and a grid of 16 x 16 pixel cells:
 *   1. what of a and of b neither standing still, the camera nor the field explains (FS_ORES); in a only what was unexplained the pair before too:
 *      an object, not background that came into view;
 *   2. each cell's most unexplained point (FS_OPICK); none where most of the surroundings are unexplained (FS_ODENS: a scene that changes; no
 *      objects lost by it, a third of the time saved); from that point a search over +-96 pixels among b's unexplained texels alone (FS_OSEARCH, FS_OBEST);
 *   3. a vector stays only where about half of its neighbours agree, on a line across it only, or alone if it matches very well (FS_OVOTE): this keeps lists and
 *      posts, which match one period off too, as they were;
 *   4. the vector fitted on the full-size frames, or dropped (FS_OFIT); a turn fitted to the cells round it (FS_OTURN: a swung sword);
 *   5. a window that b brings or that a had (FS_ONEW, FS_OBOX, FS_OGRO): shown whole from b, a dialogue does not come or go in halves (the
 *      game it uncovers stays where b has it: moved by the camera's model it was often wrong by far). Also on a cut that only the window makes
 *      (FS_ODIR; a large menu: the rest of b is mostly explained), and one with four straight sides that only one of the two frames has (FS_OEDGE to FS_OSUM:
 *      a menu over most of the picture leaves little beside it to judge by, and a fast turn of the camera looks the same but for these). Alone (sobj_in.window) it takes a
 *      third of the time;
 * per picture: the vectors at their place at t (FS_OAT), what each cell needs (FS_OCLS), and FS_ODRAW over the picture. Pixels without a trusted motion
 * keep the mix. */
#include "sharpen_obj.h"
#include <GLES2/gl2ext.h>
#include <stdlib.h>
#include <string.h>
#include "sharpen_obj_fs.h"

struct sobj {
    GLuint res, pack, dil, pick, dens, search, best, vote, fit[2], turn[2], isnew, box, gro, dir, edge, blk, side, sum, zone, move, cov, cls, draw[2];
    struct rt pk, lbr, o5, o4, o3, n1, n2, at, ta, cl, ed, eb, sd, su;
    struct { long long a, b; struct rt rs, rd, ob, nw, zn, cv, dr, tn; } c[2];
    int next;
};

struct sobj *sobj_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs), GLuint (*built)(GLuint prog))
{
    struct sobj *o = calloc(1, sizeof *o);
    if (!o) return NULL;
    const struct { GLuint *p; const char *fs; } ps[] = { { &o->res, FS_ORES }, { &o->dil, FS_ODIL }, { &o->pick, FS_OPICK }, { &o->dens, FS_ODENS }, { &o->pack, FS_OPACK }, { &o->best, FS_OBEST }, { &o->search, FS_OSEARCH }, { &o->vote, FS_OVOTE },
        { &o->isnew, FS_ONEW }, { &o->box, FS_OBOX }, { &o->gro, FS_OGRO }, { &o->dir, FS_ODIR }, { &o->edge, FS_OEDGE }, { &o->blk, FS_OBLK }, { &o->side, FS_OSIDE }, { &o->sum, FS_OSUM }, { &o->zone, FS_OZONE }, { &o->move, FS_OAT }, { &o->cov, FS_OCOV }, { &o->cls, FS_OCLS }, { &o->fit[1], FS_OFIT }, { &o->turn[1], FS_OTURN }, { &o->draw[1], FS_ODRAW } };
    unsigned n = sizeof ps / sizeof *ps;
    for (unsigned i = 0; i < n; i++) *ps[i].p = prog(ps[i].fs);
    o->fit[0] = prog_2d(FS_OFIT); o->turn[0] = prog_2d(FS_OTURN); o->draw[0] = prog_2d(FS_ODRAW);
    int ok = !!(o->fit[0] = built(o->fit[0])) & !!(o->turn[0] = built(o->turn[0])) & !!(o->draw[0] = built(o->draw[0]));
    for (unsigned i = 0; i < n; i++) ok &= !!(*ps[i].p = built(*ps[i].p));  /* after all were started: the driver builds them side by side */
    if (!ok) { free(o); return NULL; }
    o->c[0].a = o->c[1].a = -1;
    return o;
}
static GLuint P;
static void pass(GLuint prog, const struct rt *r) { glBindFramebuffer(GL_FRAMEBUFFER, r->fbo); glViewport(0, 0, r->w, r->h); glUseProgram(P = prog); glUniform2f(glGetUniformLocation(prog, "px"), 1.0f / (float)r->w, 1.0f / (float)r->h); }
static void bind(const char *n, int u, GLenum tg, GLuint tex) { glActiveTexture(GL_TEXTURE0 + u); glBindTexture(tg, tex); glUniform1i(glGetUniformLocation(P, n), u); }
static void T(const char *n, int u, GLuint tex) { bind(n, u, GL_TEXTURE_2D, tex); }
static void v2(const char *n, int w, int h) { glUniform2f(glGetUniformLocation(P, n), 1.0f / (float)w, 1.0f / (float)h); }
static void tri(void) { glDrawArrays(GL_TRIANGLES, 0, 3); }

static void clear(const struct rt *r, int vec)  /* to no vector (enc(0)), or to nothing */
{
    glBindFramebuffer(GL_FRAMEBUFFER, r->fbo); glClearColor(vec ? 127.0f / 255.0f : 0, vec ? 0.5f : 0, vec ? 127.0f / 255.0f : 0, vec ? 0.5f : 0); glClear(GL_COLOR_BUFFER_BIT);
}

/* the menu's sides, one of four passes */
static void menu(struct sobj *o, const struct sobj_in *i, int step)
{
    struct rt *r[] = { &o->ed, &o->eb, &o->sd, &o->su };
    const GLuint p[] = { o->edge, o->blk, o->side, o->sum };
    pass(p[step], r[step]); glUniform2f(glGetUniformLocation(P, "sz"), (float)i->lw, (float)i->lh);
    if (step == 0 || step == 3) { T("la", 0, i->la); T("lb", 1, i->lb); if (step) T("sd", 2, o->sd.tex); }
    else { T("ed", 0, r[step - 1]->tex); glUniform1f(glGetUniformLocation(P, "ew"), 1.0f / (float)r[step - 1]->w); }
    tri();
}

int sobj_pair(struct sobj *o, GLuint (*ens)(struct rt *, int, int), const struct sobj_in *i, int ow, int oh)
{
    GLenum tg = i->ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    int k = -1;
    for (int j = 0; j < 2; j++) if (o->c[j].a == i->ida && o->c[j].b == i->idb) k = j;
    if (k < 0) {
        k = o->next; o->next ^= 1; o->c[k].a = -1;
        int w = i->lw, h = i->lh, w2 = (w + 3) / 4, h2 = (h + 3) / 4, w3 = (w + 7) / 8, h3 = (h + 7) / 8;
        struct rt *rs = &o->c[k].rs, *rd = &o->c[k].rd, *ob = &o->c[k].ob, *zn = &o->c[k].zn, *nw = &o->c[k].nw, *cv = &o->c[k].cv, *dr = &o->c[k].dr, *tn = &o->c[k].tn, *pk = &o->pk, *o3 = &o->o3, *o4 = &o->o4, *n1 = &o->n1, *n2 = &o->n2;
        if (!ens(rs, w, h) || !ens(rd, w, h) || !ens(&o->lbr, w, h) || !ens(pk, w2, h2) || !ens(o3, w2, h2) || !ens(o4, w2, h2) || !ens(ob, w2, h2) || !ens(cv, w2, h2) || !ens(&o->at, w2, h2)
            || !ens(&o->o5, w2 * 12, h2 * 12) || !ens(zn, w3, h3) || !ens(nw, w2, h2) || !ens(n1, w2, h2) || !ens(n2, w2, h2) || !ens(tn, w2, h2) || !ens(dr, 1, 1) || !ens(&o->ed, w > h ? w : h, 4) || !ens(&o->eb, (o->ed.w + 15) / 16, 2) || !ens(&o->sd, 2, 2) || !ens(&o->su, 2, 2)) return -1;
        int pv = i->lp && o->c[k ^ 1].a >= 0 && o->c[k ^ 1].b == i->ida;
        GLuint pt = pv ? o->c[k ^ 1].rs.tex : 0;
        pass(o->res, rs); T("la", 0, i->la); T("lb", 1, i->lb); T("mv", 2, i->mv); T("gmv", 3, i->gmv); T("gk", 4, i->gk); T("pv", 5, pt); tri();
        if (!i->window) {
            pass(o->dil, rd); T("tex", 0, rs->tex); tri();
            pass(o->pack, &o->lbr); T("lb", 0, i->lb); T("rs", 1, rs->tex); tri();
            pass(o->pick, o4); T("rs", 0, rs->tex); T("rd", 1, rd->tex); v2("lpx", w, h); tri();
            pass(o->dens, pk); T("tex", 0, o4->tex); tri();
            pass(o->search, &o->o5); T("la", 0, i->la); T("lb", 1, o->lbr.tex); T("rs", 2, rs->tex); T("rd", 3, rd->tex); T("gk", 5, i->gk); T("pt", 6, pk->tex); v2("cpx", w2, h2); v2("lpx", w, h); tri();
            pass(o->best, o4); T("tex", 0, o->o5.tex); T("mv", 1, i->mv); T("pt", 2, pk->tex); v2("cpx", w2, h2); v2("spx", w2 * 12, h2 * 12); v2("lpx", w, h); tri();
            pass(o->vote, o3); T("la", 0, i->la); T("lb", 1, o->lbr.tex); T("rs", 2, rs->tex); T("ob", 3, o4->tex); T("gk", 4, i->gk); T("rd", 5, rd->tex); T("pt", 6, pk->tex); v2("cpx", w2, h2); v2("lpx", w, h); tri();
            pass(o->fit[i->ext ? 1 : 0], n1); bind("texA", 0, tg, i->a); bind("texB", 1, tg, i->b); T("ob", 3, o3->tex); T("gk", 4, i->gk); T("gmv", 5, i->gmv); T("pt", 6, pk->tex); v2("cpx", w2, h2); v2("lpx", w, h); v2("opx", ow, oh); tri();
            for (int j = 0; j < 2; j++) {
                pass(o->turn[i->ext ? 1 : 0], j ? tn : ob); bind("texA", 0, tg, i->a); bind("texB", 1, tg, i->b); T("ob", 3, n1->tex); T("gk", 4, i->gk); T("gmv", 5, i->gmv); T("pt", 6, pk->tex); T("od", 7, j ? ob->tex : pk->tex);  /* always bound: unit 0 may hold an external texture */
                v2("cpx", w2, h2); v2("lpx", w, h); v2("opx", ow, oh); glUniform1f(glGetUniformLocation(P, "rot"), (float)j); tri();
            }
        } else { clear(ob, 1); clear(tn, 1); }
        if (pv) {
            pass(o->isnew, n1); T("rs", 0, rs->tex); T("ob", 1, ob->tex); T("pv", 2, pt); T("la", 3, i->la); T("lb", 4, i->lb); T("mv", 5, i->mv); T("gmv", 6, i->gmv); T("gk", 7, i->gk); T("lp", 8, i->lp); v2("px", w, h); tri();
            pass(o->box, n2); T("tex", 0, n1->tex); tri();
            for (int j = 0; j < 4; j++) menu(o, i, j);
            for (int j = 0; j < 2; j++) {
                pass(j ? o->dir : o->gro, j ? dr : nw); T("tex", 0, n2->tex); T("nw", 1, j ? nw->tex : n2->tex); T("rs", 2, rs->tex); T("sd", 3, o->su.tex); glUniform2f(glGetUniformLocation(P, "sz"), (float)w, (float)h); tri();
            }
        } else { clear(nw, 0); clear(dr, 0); }
        pass(o->zone, zn); T("ob", 0, ob->tex); T("nw", 1, nw->tex); T("gk", 2, i->gk); T("dr", 3, dr->tex); v2("spx", w2, h2); tri();
        if (i->window) clear(cv, 0);
        else { pass(o->cov, cv); T("ob", 0, ob->tex); T("zn", 1, zn->tex); tri(); }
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
    struct rt *ob = &o->c[k].ob, *rs = &o->c[k].rs, *rd = &o->c[k].rd, *cv = &o->c[k].cv, *zn = &o->c[k].zn, *tn = &o->c[k].tn, *at = &o->at, *ta = &o->ta, *cl = &o->cl;
    if (!ens(at, ob->w, ob->h) || !ens(ta, ob->w, ob->h) || !ens(cl, ob->w, ob->h)) return -1;
    for (int j = 0; j < 2; j++) {
        pass(o->move, j ? ta : at); T("ob", 0, ob->tex); T("zn", 1, zn->tex); T("tn", 2, tn->tex); glUniform1f(glGetUniformLocation(P, "t"), t); glUniform1f(glGetUniformLocation(P, "rot"), (float)j); tri();
    }
    pass(o->cls, cl); T("at", 0, at->tex); T("cv", 1, cv->tex); T("nw", 2, o->c[k].nw.tex); T("zn", 3, zn->tex); T("gmv", 4, i->gmv); T("rd", 5, i->window ? o->c[k].nw.tex : rd->tex); glUniform1f(glGetUniformLocation(P, "t"), t); tri();
    glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, ow, oh); glUseProgram(P = o->draw[i->ext ? 1 : 0]);
    bind("texA", 0, tg, i->a); bind("texB", 1, tg, i->b); T("at", 2, at->tex); T("rs", 3, rs->tex); T("rd", 4, rd->tex); T("cl", 5, cl->tex); T("cv", 6, cv->tex); T("gmv", 7, i->gmv); T("gk", 8, i->gk); T("sm", 9, i->sm); T("zf", 10, i->zf); T("of", 11, i->of); T("tn", 12, ta->tex);
    v2("opx", ow, oh); glUniform2f(glGetUniformLocation(P, "msz"), (float)ob->w, (float)ob->h); glUniform1f(glGetUniformLocation(P, "t"), t); tri();
    glActiveTexture(GL_TEXTURE0);
    return 0;
}

void sobj_trim(struct sobj *o)
{
    if (!o) return;
    struct rt *r[] = { &o->pk, &o->lbr, &o->o5, &o->o4, &o->o3, &o->n1, &o->n2, &o->at, &o->ta, &o->cl, &o->ed, &o->eb, &o->sd, &o->su };
    for (unsigned i = 0; i < sizeof r / sizeof *r + 16; i++) {
        unsigned j = i - sizeof r / sizeof *r;
        struct rt *c = &o->c[j / 8 & 1].rs, *t = i < sizeof r / sizeof *r ? r[i] : c + j % 8;
        if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
        if (t->tex) glDeleteTextures(1, &t->tex);
        memset(t, 0, sizeof *t);
    }
    o->c[0].a = o->c[1].a = -1;
}
