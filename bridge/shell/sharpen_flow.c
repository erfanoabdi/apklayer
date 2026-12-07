/* Motion-compensated frame generation (apklayer patch; sharpen_flow.h). Written here: no local project has a GLES block matcher to reuse (Mesa,
 * AOSP and the reference trees carry none at this level), and it is small.
 *
 * Per pair (prev a, next b), once:
 *   1. luma pyramids of a and b, exact box averages: 1/4 of the output size (4 bilinear taps a texel), then halved to 1/8, 1/16, 1/32 (one tap);
 *   2. at 1/32: for every texel the displacement D (prev -> next) of +-6 texels (~+-190 px at 3440 wide) whose 3x3 forward match
 *      |a(x) - b(x + D)| costs least, with a small cost per texel of length (flat areas stay still). Forward, because at this level the
 *      background is nearly flat, and a symmetric match there cannot tell +D from -D;
 *   3. at 1/16, then 1/8: the symmetric 3x3 match |a(x - D/2) - b(x + D/2)| (every output position gets a vector, no holes) around the
 *      level above's vector, +-2 texels (the cost per texel counted from that vector, so flat areas inside a moving object follow it), and the
 *      zero vector where it matches clearly better;
 *   4. two propagation passes at 1/8: every texel takes the vector of itself or a 4-neighbour that costs least with a smoothness term (the
 *      distance to the neighbours' vectors), so textureless areas take their surroundings' motion instead of noise.
 * The field is kept as 16 bits a component in an RGBA8 target (hi, lo bytes; the decode is linear, so LINEAR sampling interpolates vectors).
 * Per picture at t: D from the four field texels round the pixel (bilinear where they agree; where they differ by more than two output pixels, an edge
 * between motions such as a character over a moving world, the one of the four whose samples match best, not a blend of them), a at x - t D and b at x + (1 - t) D, blended at t; where those two disagree (an occlusion, a miss), or agree less than a and b
 * do in place (static content over moving content: a HUD), the plain blend with the anti-ghost snap takes over (FS_MIX's rule). */
#include "sharpen_flow.h"
#include <GLES2/gl2ext.h>
#include <stdlib.h>
#include <string.h>

#define VSCALE 4.0  /* a displacement of +-1/(2*VSCALE) uv (an eighth of the picture) fits the encoding */

struct sflow {
    GLuint down[2], half, search, refine, refine1, prop, interp[2];  /* [0] 2D sources, [1] external */
    struct { long long id; struct rt l[4]; int used; } py[3];  /* luma pyramids (1/4, 1/8, 1/16, 1/32) of the last frames, by the caller's frame number: a
                                                             * frame is the b of one pair and the a of the next, so each is built once */
    int tick;
    struct rt mv32, mv16, tmv;                             /* the coarse fields, the propagation's other target */
    struct { long long a, b; struct rt mv; int ok; } c[2];  /* the fields of the last two pairs */
    int next;
};

/* the encoding of one component in [-1/(2 VSCALE), 1/(2 VSCALE)] uv as two bytes */
#define ENC \
    "vec2 enc(float v) { float u = clamp(v * " "4.0" " + 0.5, 0.0, 1.0) * 255.0; float hi = floor(u); return vec2(hi, fract(u) * 255.0) / 255.0; }\n" \
    "float dec(vec2 e) { return ((e.x * 255.0 + e.y) / 255.0 - 0.5) / " "4.0" "; }\n"

static const char *FS_DOWN =  /* luma of the source over one texel of the target, 4 x 4 source pixels (4 bilinear taps, each the average of 2 x 2) */
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES src; uniform vec2 px; varying vec2 uv;\n"
    "float l(vec2 p) { return dot(texture2D(src, p).rgb, vec3(0.299, 0.587, 0.114)); }\n"
    "void main() { vec2 q = px * 0.25; float v = 0.25 * (l(uv + vec2(-q.x, -q.y)) + l(uv + vec2(q.x, -q.y)) + l(uv + vec2(-q.x, q.y)) + l(uv + q));\n"
    "  gl_FragColor = vec4(v, v, v, 1.0); }\n";

static const char *FS_HALF =  /* one bilinear tap at the corner of 2x2 source texels: their average */
    "precision highp float;\n"
    "uniform sampler2D src; varying vec2 uv;\n"
    "void main() { float v = texture2D(src, uv).r; gl_FragColor = vec4(v, v, v, 1.0); }\n";

/* the symmetric 3x3 match cost of displacement d (uv) at uv */
#define COST \
    "float cost(vec2 d) { float c = 0.0; vec2 h = d * 0.5;\n" \
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = vec2(float(x), float(y)) * px;\n" \
    "    c += abs(texture2D(la, uv + k - h).r - texture2D(lb, uv + k + h).r); }\n" \
    "  return c; }\n"

static const char *FS_SEARCH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform vec2 px; varying vec2 uv;\n"
    ENC
    "float costf(vec2 d) { float c = 0.0;\n"
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = uv + vec2(float(x), float(y)) * px; c += abs(texture2D(la, k).r - texture2D(lb, k + d).r); }\n"
    "  return c; }\n"
    "void main() { vec2 best = vec2(0.0); float bc = costf(best);\n"
    "  for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 d = vec2(float(x), float(y)) * px; float c = costf(d) + 0.01 * length(d / px); if (c < bc) { bc = c; best = d; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

#define REFINE(R) \
    "precision highp float;\n" \
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D cmv; uniform vec2 px; varying vec2 uv;\n" \
    ENC COST \
    "void main() { vec4 e = texture2D(cmv, uv); vec2 c0 = vec2(dec(e.xy), dec(e.zw));\n" \
    "  c0 = floor(c0 / px + 0.5) * px;\n" \
    "  vec2 best = vec2(0.0); float bc = cost(best) + 0.01 * length(c0 / px) + 0.02;\n" \
    "  for (int y = -" R "; y <= " R "; y++) for (int x = -" R "; x <= " R "; x++) { vec2 o = vec2(float(x), float(y)); vec2 d = c0 + o * px; float c = cost(d) + 0.01 * length(o); if (c < bc) { bc = c; best = d; } }\n" \
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n"
static const char *FS_REFINE1 = REFINE("1");  /* the 1/8 level: +-1 around the 1/16 vector (+-2 cost 3x the reads; the 1/16 step already lands within a texel) */
static const char *FS_REFINE2 = REFINE("2");  /* the 1/16 level: +-2 around the 1/32 vector */

static const char *FS_PROP =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform vec2 px; varying vec2 uv;\n"
    ENC COST
    "vec2 at(vec2 o) { vec4 e = texture2D(mv, uv + o * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { vec2 v[5]; v[0] = at(vec2(0.0)); v[1] = at(vec2(-1.0, 0.0)); v[2] = at(vec2(1.0, 0.0)); v[3] = at(vec2(0.0, -1.0)); v[4] = at(vec2(0.0, 1.0));\n"
    "  vec2 best = v[0]; float bc = 1e9;\n"
    "  for (int i = 0; i < 5; i++) { float sm = 0.0; for (int j = 1; j < 5; j++) sm += length((v[i] - v[j]) / px);\n"
    "    float c = cost(v[i]) + 0.03 * sm + (i == 0 ? 0.0 : 0.005); if (c < bc) { bc = c; best = v[i]; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

static const char *FS_INTERP =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mv; uniform vec2 msz; uniform float t; uniform float ag; varying vec2 uv;\n"
    ENC
    "const float LO = 0.06; const float HI = 0.25;\n"
    "vec2 at(vec2 c) { vec4 e = texture2D(mv, (c + 0.5) / msz); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "float miss2(vec2 d) { return dot(abs(texture2D(texB, uv + (1.0 - t) * d).rgb - texture2D(texA, uv - t * d).rgb), vec3(0.299, 0.587, 0.114)); }\n"
    "void main() {\n"
    "  vec2 tc = uv * msz - 0.5, c = floor(tc), f = tc - c;\n"  /* the four field texels round the pixel */
    "  vec2 v00 = at(c), v10 = at(c + vec2(1.0, 0.0)), v01 = at(c + vec2(0.0, 1.0)), v11 = at(c + vec2(1.0));\n"
    "  vec2 d = mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);\n"
    "  vec2 lo = min(min(v00, v10), min(v01, v11)), hi = max(max(v00, v10), max(v01, v11));\n"
    "  if (max(hi.x - lo.x, hi.y - lo.y) > 2.0 / msz.x) {\n"  /* an edge between motions (a character over a moving world): not a blend of them, the one that fits */
    "    float m = miss2(v00), k; d = v00;\n"
    "    k = miss2(v10); if (k < m) { m = k; d = v10; }\n"
    "    k = miss2(v01); if (k < m) { m = k; d = v01; }\n"
    "    k = miss2(v11); if (k < m) { m = k; d = v11; }\n"
    "  }\n"
    "  vec3 a = texture2D(texA, uv - t * d).rgb, b = texture2D(texB, uv + (1.0 - t) * d).rgb;\n"
    "  vec3 w = mix(a, b, t);\n"
    "  float dw = dot(abs(b - a), vec3(0.299, 0.587, 0.114));\n"
    "  if (dw < 0.01 || dot(d, d) == 0.0) { gl_FragColor = vec4(w, 1.0); return; }\n"  /* explained (or no motion: the same reads): no fallback reads (most pixels) */
    "  vec3 a0 = texture2D(texA, uv).rgb, b0 = texture2D(texB, uv).rgb;\n"  /* the fallback: FS_MIX's blend with the snap */
    "  float d0 = dot(abs(b0 - a0), vec3(0.299, 0.587, 0.114));\n"
    "  vec3 p = mix(a0, b0, mix(t, step(0.5, t), ag * smoothstep(LO, HI, d0)));\n"
    "  float miss = max(smoothstep(LO, HI, dw), step(d0 + 0.01, dw));\n"  /* the motion explains it worse than standing still (a HUD over a moving world): the plain blend */
    "  gl_FragColor = vec4(mix(w, p, miss), 1.0);\n"
    "}\n";

struct sflow *sflow_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs))
{
    struct sflow *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->down[1] = prog(FS_DOWN); f->down[0] = prog_2d(FS_DOWN);
    f->half = prog(FS_HALF); f->search = prog(FS_SEARCH); f->refine = prog(FS_REFINE2); f->refine1 = prog(FS_REFINE1); f->prop = prog(FS_PROP);
    f->interp[1] = prog(FS_INTERP); f->interp[0] = prog_2d(FS_INTERP);
    if (!f->down[0] || !f->down[1] || !f->half || !f->search || !f->refine || !f->refine1 || !f->prop || !f->interp[0] || !f->interp[1]) { free(f); return NULL; }  /* programs stay with the context */
    for (int i = 0; i < 3; i++) f->py[i].id = -1;
    return f;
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

static void tri(void) { glDrawArrays(GL_TRIANGLES, 0, 3); }

static void refine(GLuint prog, struct rt *la, struct rt *lb, struct rt *coarse, struct rt *dst)
{
    pass(prog, dst->fbo, dst->w, dst->h);
    bind(prog, "la", 0, GL_TEXTURE_2D, la->tex); bind(prog, "lb", 1, GL_TEXTURE_2D, lb->tex); bind(prog, "cmv", 2, GL_TEXTURE_2D, coarse->tex);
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
    for (int i = 1; i < 4; i++) { pass(f->half, f->py[k].l[i].fbo, w[i], h[i]); bind(f->half, "src", 0, GL_TEXTURE_2D, f->py[k].l[i - 1].tex); tri(); }
    f->py[k].id = id;
    f->py[k].used = ++f->tick;
    return k;
}

/* the motion field of the pair (a, b) (frame numbers ida, idb): its cache entry, or -1 */
static int field(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, int ow, int oh)
{
    int w[4], h[4];
    w[0] = (ow + 3) / 4; h[0] = (oh + 3) / 4;
    for (int i = 1; i < 4; i++) { w[i] = (w[i - 1] + 1) / 2; h[i] = (h[i - 1] + 1) / 2; }
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb && f->c[i].mv.w == w[1] && f->c[i].mv.h == h[1]) return i;
    int k = f->next;
    f->next ^= 1;
    f->c[k].ok = 0;
    if (!rt_ensure(&f->mv32, w[3], h[3]) || !rt_ensure(&f->mv16, w[2], h[2]) || !rt_ensure(&f->tmv, w[1], h[1]) || !rt_ensure(&f->c[k].mv, w[1], h[1]))
        return -1;
    int pa = pyramid(f, rt_ensure, ext, a, ida, w, h, -1);
    int pb = pa < 0 ? -1 : pyramid(f, rt_ensure, ext, b, idb, w, h, pa);
    if (pb < 0) return -1;
    struct rt *la = f->py[pa].l, *lb = f->py[pb].l;
    pass(f->search, f->mv32.fbo, w[3], h[3]); bind(f->search, "la", 0, GL_TEXTURE_2D, la[3].tex); bind(f->search, "lb", 1, GL_TEXTURE_2D, lb[3].tex); tri();
    refine(f->refine, &la[2], &lb[2], &f->mv32, &f->mv16);
    refine(f->refine1, &la[1], &lb[1], &f->mv16, &f->tmv);
    for (int it = 0; it < 3; it++) {  /* propagation: tmv -> field -> tmv -> field */
        struct rt *src = it % 2 ? &f->c[k].mv : &f->tmv, *dst = it % 2 ? &f->tmv : &f->c[k].mv;
        pass(f->prop, dst->fbo, w[1], h[1]);
        bind(f->prop, "la", 0, GL_TEXTURE_2D, la[1].tex); bind(f->prop, "lb", 1, GL_TEXTURE_2D, lb[1].tex); bind(f->prop, "mv", 2, GL_TEXTURE_2D, src->tex);
        tri();
    }
    glActiveTexture(GL_TEXTURE0);
    f->c[k].a = ida; f->c[k].b = idb;
    f->c[k].ok = 1;
    return k;
}

int sflow_draw(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, float t, float ag,
               int ow, int oh, GLuint fbo)
{
    if (!f || ida < 0 || idb < 0 || ida == idb) return -1;
    int k = field(f, rt_ensure, ext, a, b, ida, idb, ow, oh);
    if (k < 0) return -1;
    GLuint ip = f->interp[ext ? 1 : 0];
    GLenum target = ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, ow, oh);
    glUseProgram(ip);
    bind(ip, "texA", 0, target, a);
    bind(ip, "texB", 1, target, b);
    bind(ip, "mv", 2, GL_TEXTURE_2D, f->c[k].mv.tex);
    glUniform2f(glGetUniformLocation(ip, "msz"), (float)f->c[k].mv.w, (float)f->c[k].mv.h);
    glUniform1f(glGetUniformLocation(ip, "t"), t < 0 ? 0 : t > 1 ? 1 : t);
    glUniform1f(glGetUniformLocation(ip, "ag"), ag);
    tri();
    glActiveTexture(GL_TEXTURE0);
    return 0;
}
