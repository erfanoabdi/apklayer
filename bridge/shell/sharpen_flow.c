/* Motion-compensated frame generation (apklayer patch; sharpen_flow.h). Written here: no local project has a GLES block matcher to reuse (Mesa,
 * AOSP and the reference trees carry none at this level), and it is small.
 *
 * Per pair (prev a, next b), once:
 *   1. pyramids of a and b holding luma Y and chroma Cb, Cr: 1/4 of the output size (a [1 3 3 1] tent over 8 x 8 pixels), 1/8 and 1/16 (tents),
 *      1/32 (a box). The tent aliases fine patterns less than a box and keeps the cost smooth for the sub-texel fits;
 *   2. at 1/32: for every texel the displacement D (prev -> next) of +-6 texels (~+-190 px at 3440 wide) whose 3x3 forward match
 *      a(x) - b(x + D) costs least, with a small cost per texel of length (flat areas stay still). Forward, because at this level the
 *      background is nearly flat, and a symmetric match there cannot tell +D from -D. The match cost everywhere: colour SAD (chroma x3: two
 *      surfaces of the same brightness differ in colour) plus a soft census of the luma (robust to a brightness change such as a flash);
 *   3. a global motion model (translation, zoom and roll about the centre) to a fraction of a pixel, from the most common 1/32 vector and two small
 *      grid searches on the 1/4 level: a candidate at every later step, so a camera pan, zoom or roll is not quantized to the field's texels;
 *   4. at 1/16, then 1/8: the symmetric 3x3 match a(x - D/2) - b(x + D/2) (taps 2.5 texels apart: a wider window for the same reads; every output
 *      position gets a vector, no holes) around the level above's vector, +-2 texels (the cost per texel counted from that vector, so flat areas
 *      inside a moving object follow it), the zero vector where it matches clearly better, and the global vector; at 1/8 then a sub-texel fit;
 *   5. three propagation passes at 1/8: every texel takes the vector of itself, a 4-neighbour or the global one that costs least with a smoothness
 *      term (the distance to the neighbours' vectors), so textureless areas take their surroundings' motion instead of noise; the last one refines
 *      the vector to a quarter of a 1/8 texel (2 output pixels) on the 1/4 level;
 *   6. two edge-aware smoothing passes (a weighted vector median over a wide 3x3): patches of wrong matches (an aliased grid) are outvoted.
 * The field is kept as 16 bits a component in an RGBA8 target (hi, lo bytes; the decode is linear, so LINEAR sampling interpolates vectors).
 * Per picture at t: D from the four field texels round the pixel (bilinear where they agree; where they differ by more than two output pixels, an edge
 * between motions such as a character over a moving world, the one of the four whose samples match best, not a blend of them), a at x - t D and
 * b at x + (1 - t) D, blended at t. Where those two disagree clearly, the vectors 6 field texels away (the background or the object beside it) and
 * the camera's global motion (a fine repeat the field took a period off) are tried too. Where they still disagree, the result moves halfway toward the nearer frame's warped sample (sharp, not a ghost: most misses are a
 * vector a little off); where standing still explains the pixel clearly better, the plain blend with the anti-ghost snap takes over (FS_MIX's rule).
 * Static content over a moving world (a HUD): once per pair a mask at the output size (GL_R8 where it renders) marks the pixels that are about the
 * same in a and b and whose patch neither their own motion nor the camera's carries (a patch, not a pixel: thin text over a moving world is not
 * "carried" by the next letter or a bright sky; a flat area that moves is; a motion under 1.5 pixels carries anything). The picture takes
 * the plain blend on the mask and its 1-pixel ring (anti-aliased HUD edges), and where a sample lands on it, the other sample alone (no dragged
 * copies of the HUD). A brightness change between a and b (a flash, a fade) is measured once per pair (FS_GAIN, from the 1/32 lumas, ignored
 * within 2 %): the match costs and the picture's misses compare a * k with b. */
#include "sharpen_flow.h"
#include <GLES2/gl2ext.h>
#include <stdlib.h>
#include <string.h>

#define VSCALE 4.0  /* a displacement of +-1/(2*VSCALE) uv (an eighth of the picture) fits the encoding */

struct sflow {
    GLuint gain, smask[2], down[2], half, search, refine, refine1, prop, propsub, smooth, interp[2], gmode, gcost[2], gcol[2], gmin[2], gfin;  /* [0] 2D sources, [1] external */
    struct { long long id; struct rt l[4]; int used; } py[3];  /* luma pyramids (1/4, 1/8, 1/16, 1/32) of the last frames, by the caller's frame number: a
                                                             * frame is the b of one pair and the a of the next, so each is built once */
    int tick;
    struct rt mv32, mv16, tmv;                             /* the coarse fields, the propagation's other target */
    struct rt gm, gc[2], gcl[2], gp[2];                    /* the global model's steps: the 1/32 mode, cost grids, column minima, grid minima */
    struct { long long a, b; struct rt mv, sm, gk, gmv; int ok; } c[2];  /* the last two pairs: field, static mask, brightness gain, global model */
    int next;
};

/* the encoding of one component in [-1/(2 VSCALE), 1/(2 VSCALE)] uv as two bytes */
#define ENC \
    "vec2 enc(float v) { float u = clamp(v * " "4.0" " + 0.5, 0.0, 1.0) * 255.0; float hi = floor(u); return vec2(hi, fract(u) * 255.0) / 255.0; }\n" \
    "float dec(vec2 e) { return ((e.x * 255.0 + e.y) / 255.0 - 0.5) / " "4.0" "; }\n"

static const char *FS_DOWN =  /* Y, Cb, Cr of the source round one texel of the target: a [1 3 3 1] tent over 8 x 8 source pixels (4 x 4 bilinear taps, each the
                                * average of 2 x 2), not the 4 x 4 box: less aliasing of fine patterns, and a smoother cost for the sub-texel fits */
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES src; uniform vec2 px; varying vec2 uv;\n"
    "vec3 l(vec2 p) { return texture2D(src, p).rgb; }\n"
    "vec3 row(float y) { vec2 q = px * 0.25; return l(uv + vec2(-3.0 * q.x, y)) + 3.0 * (l(uv + vec2(-q.x, y)) + l(uv + vec2(q.x, y))) + l(uv + vec2(3.0 * q.x, y)); }\n"
    "void main() { float q = px.y * 0.25; vec3 c = (row(-3.0 * q) + 3.0 * (row(-q) + row(q)) + row(3.0 * q)) / 64.0;\n"  /* the tent of RGB, then Y, Cb, Cr (linear: the same as the tent of them) */
    "  float y = dot(c, vec3(0.299, 0.587, 0.114)); gl_FragColor = vec4(y, (c.b - y) * 0.564 + 0.5, (c.r - y) * 0.713 + 0.5, 1.0); }\n";

static const char *FS_HALF =  /* the [1 3 3 1]/8 tent over 4 x 4 source texels (4 bilinear taps at +-0.75 texel; spx = the source texel); spx = 0: the 2 x 2 box */
    "precision highp float;\n"
    "uniform sampler2D src; uniform vec2 spx; varying vec2 uv;\n"
    "void main() { vec2 q = spx * 0.75; vec3 v = 0.25 * (texture2D(src, uv - q).rgb + texture2D(src, uv + q).rgb + texture2D(src, uv + vec2(q.x, -q.y)).rgb + texture2D(src, uv + vec2(-q.x, q.y)).rgb);\n"
    "  gl_FragColor = vec4(v, 1.0); }\n";

/* the weights of Y, Cb, Cr in the match cost (chroma has the smaller range) */
#define CWV "const vec3 CW = vec3(1.0, 3.0, 3.0);\n"
#define PCOST /* SAD (colour) plus a soft census of the luma (each tap against the centre): robust to a brightness change (a flash) */ \
    "uniform sampler2D gk;\n"  /* the pair's brightness gain (FS_GAIN): the SAD compares a * k with b */ \
    "float pcost(vec3 A[9], vec3 B[9]) { float s = 0.0, r = 0.0; vec4 ge = texture2D(gk, vec2(0.5)); float k = 1.0 + 8.0 * (((ge.x * 255.0 + ge.y) / 255.0 - 0.5) / 4.0);\n" \
    "  for (int i = 0; i < 9; i++) { s += dot(abs(vec3(A[i].x * k, (A[i].yz - 0.5) * k + 0.5) - B[i]), CW); r += abs(clamp((A[i].x - A[4].x) * 50.0, -1.0, 1.0) - clamp((B[i].x - B[4].x) * 50.0, -1.0, 1.0)); }\n" \
    "  return 0.3 * s + 0.035 * r; }\n"
/* the symmetric 3x3 match cost of displacement d (uv) at uv, the taps 2.5 texels apart (a 6x6 window for 9 reads: more texture to match,
 * steadier on fine repeats than a dense 3x3) */
#define COST CWV PCOST \
    "float cost(vec2 d) { vec3 A[9], B[9]; vec2 h = d * 0.5;\n" \
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = vec2(float(x), float(y)) * (2.5 * px); int i = (y + 1) * 3 + x + 1;\n" \
    "    A[i] = texture2D(la, uv + k - h).rgb; B[i] = texture2D(lb, uv + k + h).rgb; }\n" \
    "  return pcost(A, B); }\n"

static const char *FS_SEARCH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform vec2 px; varying vec2 uv;\n"
    ENC CWV PCOST
    "vec3 A[9];\n"  /* a's window: fixed, read once */
    "float costf(vec2 d) { vec3 B[9];\n"
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { B[(y + 1) * 3 + x + 1] = texture2D(lb, uv + vec2(float(x), float(y)) * px + d).rgb; }\n"
    "  return pcost(A, B); }\n"
    "void main() { for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) A[(y + 1) * 3 + x + 1] = texture2D(la, uv + vec2(float(x), float(y)) * px).rgb;\n"
    "  vec2 best = vec2(0.0); float bc = costf(best);\n"
    "  for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 d = vec2(float(x), float(y)) * px; float c = costf(d) + 0.01 * length(d / px); if (c < bc) { bc = c; best = d; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the global motion: a candidate tested at every level, exact to a fraction of an output pixel, so a camera pan, zoom or
 * roll is not quantized to the field's texel steps. gmode: the most common 1/32 vector (8x8 samples); gcost(T): the robust forward cost over a
 * sparse grid (16x12) of the 1/4 level of 33x33 translations round it, GS output pixels apart; gcost(A): then 17x17 zoom s / roll r (AS apart)
 * about the centre on top of that translation; gcol / gmin: the least cost of a grid, refined by a parabola, as a position in grid steps;
 * gfin: the model as 3 texels (translation; s, r H/W; r W/H) for glob(). */
#define GS "2.0"
#define AS "0.0075"
static const char *FS_GMODE =
    "precision highp float;\n"
    "uniform sampler2D cmv; uniform vec2 cpx; varying vec2 uv;\n"
    ENC
    "void main() { vec2 v[64];\n"
    "  for (int i = 0; i < 64; i++) { int r = i / 8; vec2 p = 0.08 + 0.84 * (vec2(float(i - r * 8), float(r)) + 0.5) / 8.0; p = (floor(p / cpx) + 0.5) * cpx;\n"
    "    vec4 e = texture2D(cmv, p); v[i] = vec2(dec(e.xy), dec(e.zw)); }\n"
    "  vec2 best = vec2(0.0); float bn = 0.0;\n"
    "  for (int i = 0; i < 64; i++) { float n = 0.0; for (int j = 0; j < 64; j++) { vec2 q = abs(v[i] - v[j]) / cpx; n += max(q.x, q.y) < 1.5 ? 1.0 : 0.0; }\n"
    "    if (n > bn) { bn = n; best = v[i]; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";
#define GCOST(N, H, D) \
    "precision highp float;\n" \
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D gm; uniform sampler2D gp; uniform vec2 opx; varying vec2 uv;\n" \
    ENC \
    "vec2 rd(sampler2D s) { vec4 e = texture2D(s, vec2(0.5)); return vec2(dec(e.xy), dec(e.zw)); }\n" \
    "void main() { vec2 o = floor(uv * " N ".0) - " H ", g = rd(gm); float c = 0.0, sa = 0.0, sb = 0.0;\n" \
    "  for (int y = 0; y < 6; y++) for (int x = 0; x < 8; x++) { vec2 p = 0.08 + 0.84 * (vec2(float(x), float(y)) + 0.5) / vec2(8.0, 6.0); sa += texture2D(la, p).r; sb += texture2D(lb, p).r; }\n" \
    "  float k = clamp(sb / max(sa, 0.01), 0.5, 2.0);\n"  /* the brightness gain from a to b (a flash, a fade): compare a * k with b */ \
    "  for (int y = 0; y < 12; y++) for (int x = 0; x < 16; x++) { vec2 p = 0.08 + 0.84 * (vec2(float(x), float(y)) + 0.5) / vec2(16.0, 12.0), q = p - 0.5;\n" \
    "    c += min(abs(texture2D(la, p).r * k - texture2D(lb, p + " D ").r), 0.1); }\n" \
    "  float u = c / 19.2 * 255.0; gl_FragColor = vec4(floor(u) / 255.0, fract(u), 0.0, 1.0); }\n"
static const char *FS_GCOST_T = GCOST("33", "16.0", "g + o * " GS " * opx");
static const char *FS_GCOST_A = GCOST("17", "8.0", "g + rd(gp) * 128.0 * " GS " * opx + o.x * " AS " * q + o.y * " AS " * vec2(-q.y * opx.x / opx.y, q.x * opx.y / opx.x)");
#define GCOL(N) /* per column: the least cost and its row */ \
    "precision highp float;\n" \
    "uniform sampler2D gc; varying vec2 uv;\n" \
    "void main() { float bc = 1e9, br = 0.0;\n" \
    "  for (int y = 0; y < " N "; y++) { vec4 e = texture2D(gc, vec2(uv.x, (float(y) + 0.5) / " N ".0)); float c = e.x * 255.0 + e.y; if (c < bc) { bc = c; br = float(y); } }\n" \
    "  float u = bc; gl_FragColor = vec4(floor(u) / 255.0, fract(u), br / 255.0, 1.0); }\n"
#define GMIN(N, H) \
    "precision highp float;\n" \
    "uniform sampler2D gc; uniform sampler2D gcl; varying vec2 uv;\n" \
    ENC \
    "float at(vec2 c) { vec4 e = texture2D(gc, (c + 0.5) / " N ".0); return e.x * 255.0 + e.y; }\n" \
    "void main() { float bc = 1e9; vec2 b = vec2(" H ");\n" \
    "  for (int x = 0; x < " N "; x++) { vec4 e = texture2D(gcl, vec2((float(x) + 0.5) / " N ".0, 0.5)); float c = e.x * 255.0 + e.y; if (c < bc) { bc = c; b = vec2(float(x), floor(e.z * 255.0 + 0.5)); } }\n" \
    "  vec2 s = vec2(0.0);\n" \
    "  if (b.x > 0.5 && b.x < " N ".0 - 1.5) { float l = at(b - vec2(1.0, 0.0)), r = at(b + vec2(1.0, 0.0)), q = l - 2.0 * bc + r; if (q > 0.0) s.x = clamp(0.5 * (l - r) / q, -0.5, 0.5); }\n" \
    "  if (b.y > 0.5 && b.y < " N ".0 - 1.5) { float l = at(b - vec2(0.0, 1.0)), r = at(b + vec2(0.0, 1.0)), q = l - 2.0 * bc + r; if (q > 0.0) s.y = clamp(0.5 * (l - r) / q, -0.5, 0.5); }\n" \
    "  vec2 p = (b + s - " H ") / 128.0; gl_FragColor = vec4(enc(p.x), enc(p.y)); }\n"
static const char *FS_GCOL_T = GCOL("33"), *FS_GCOL_A = GCOL("17");
static const char *FS_GMIN_T = GMIN("33", "16.0"), *FS_GMIN_A = GMIN("17", "8.0");
static const char *FS_GFIN =
    "precision highp float;\n"
    "uniform sampler2D gm; uniform sampler2D gp; uniform sampler2D ga; uniform vec2 opx; varying vec2 uv;\n"
    ENC
    "vec2 rd(sampler2D s) { vec4 e = texture2D(s, vec2(0.5)); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { vec2 g = rd(gm) + rd(gp) * 128.0 * " GS " * opx, a = rd(ga) * 128.0 * " AS ";\n"
    "  if (length(g / opx) < 0.25) g = vec2(0.0);\n"
    "  if (abs(a.x) < 0.0005 && abs(a.y) < 0.0005) a = vec2(0.0);\n"
    "  float i = floor(uv.x * 3.0);\n"
    "  gl_FragColor = i < 0.5 ? vec4(enc(g.x), enc(g.y)) : i < 1.5 ? vec4(enc(a.x * 0.5), enc(a.y * opx.x / opx.y * 0.5)) : vec4(enc(a.y * opx.y / opx.x * 0.5), enc(0.0)); }\n";

#define GLOB "vec2 gt(float x) { vec4 e = texture2D(gmv, vec2(x, 0.5)); return vec2(dec(e.xy), dec(e.zw)); }\n" \
    "vec2 glob() { vec2 g = gt(1.0 / 6.0), a = gt(0.5) * 2.0, q = uv - 0.5; float ry = dec(texture2D(gmv, vec2(5.0 / 6.0, 0.5)).xy) * 2.0;\n" \
    "  return g + vec2(a.x * q.x - a.y * q.y, ry * q.x + a.x * q.y); }\n"

#define GPEN "-0.01"  /* a small bonus for the global vector over a local one of the same cost */

/* FIT: the sub-texel part of a non-zero vector, from the costs one texel either side in x and in y (the equiangular fit: the SAD cost is V-shaped),
 * once (at most half a texel; the last propagation pass refines it on the 1/4 level: more steps here scored no better for 10 more costs) */
#define FIT \
    "  if (best != vec2(0.0)) {\n" \
    "    float c0 = cost(best), xm = cost(best - vec2(px.x, 0.0)), xp = cost(best + vec2(px.x, 0.0)), ym = cost(best - vec2(0.0, px.y)), yp = cost(best + vec2(0.0, px.y));\n" \
    "    vec2 dn = 2.0 * (max(vec2(xm, ym), vec2(xp, yp)) - c0);\n" \
    "    best += px * clamp((vec2(xm, ym) - vec2(xp, yp)) / max(dn, 1e-4), -0.5, 0.5) * step(1e-4, dn); }\n"
#define REFINE(R, F) \
    "precision highp float;\n" \
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D cmv; uniform sampler2D gmv; uniform vec2 px; varying vec2 uv;\n" \
    ENC COST GLOB \
    "void main() { vec4 e = texture2D(cmv, uv); vec2 c0 = vec2(dec(e.xy), dec(e.zw));\n" \
    "  c0 = floor(c0 / px + 0.5) * px;\n" \
    "  vec2 best = vec2(0.0); float bc = cost(best) + 0.01 * length(c0 / px) + 0.02;\n" \
    "  for (int y = -" R "; y <= " R "; y++) for (int x = -" R "; x <= " R "; x++) { vec2 o = vec2(float(x), float(y)); vec2 d = c0 + o * px; float c = cost(d) + 0.01 * length(o); if (c < bc) { bc = c; best = d; } }\n" \
    "  { vec2 g = glob(); float c = cost(g) + " GPEN "; if (c < bc) { bc = c; best = g; } }\n" \
    F \
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n"
static const char *FS_REFINE1 = REFINE("1", FIT);  /* the 1/8 level: +-1 around the 1/16 vector (+-2 cost 3x the reads; the 1/16 step already lands within a texel), then sub-texel */
static const char *FS_REFINE2 = REFINE("2", "");  /* the 1/16 level: +-2 around the 1/32 vector */

#define PROP(SUB) \
    "precision highp float;\n" \
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform sampler2D gmv; uniform vec2 px; varying vec2 uv;\n" \
    ENC COST GLOB \
    "vec2 at(vec2 o) { vec4 e = texture2D(mv, uv + o * px); return vec2(dec(e.xy), dec(e.zw)); }\n" \
    "uniform sampler2D la0; uniform sampler2D lb0;\n" \
    "float cost0(vec2 d) { float c = 0.0; vec2 h = d * 0.5;\n" \
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = vec2(float(x), float(y)) * px;\n" \
    "    c += abs(texture2D(la0, uv + k - h).r - texture2D(lb0, uv + k + h).r); }\n" \
    "  return c; }\n" \
    "float sfit(float m, float c, float p) { float den = max(m, p) - c; return den > 1e-4 ? clamp(0.5 * (m - p) / den, -0.5, 0.5) : 0.0; }\n" \
    "void main() { vec2 v[6]; v[0] = at(vec2(0.0)); v[1] = at(vec2(-1.0, 0.0)); v[2] = at(vec2(1.0, 0.0)); v[3] = at(vec2(0.0, -1.0)); v[4] = at(vec2(0.0, 1.0)); v[5] = glob();\n" \
    "  vec2 best = v[0]; float bc = 1e9;\n" \
    "  for (int i = 0; i < 6; i++) { float sm = 0.0; for (int j = 1; j < 5; j++) sm += length((v[i] - v[j]) / px);\n" \
    "    float c = cost(v[i]) + 0.03 * sm + (i == 0 ? 0.0 : 0.005); if (c < bc) { bc = c; best = v[i]; } }\n" \
    SUB \
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n"
static const char *FS_PROP = PROP("");
/* the last propagation pass also refines a non-zero vector on the 1/4 level (cost0: a 3x3 over every second 1/4 texel): an equiangular (V) fit
 * of the luma cost at +-1/2, then +-1/4 of a 1/8 texel on each axis, after REFINE1's whole-texel fit; the zero vector stays exact (HUDs, stills) */
static const char *FS_PROPSUB = PROP(
    "  if (dot(best, best) > 0.0) {\n"
    "    vec2 qx = vec2(0.5 * px.x, 0.0), qy = vec2(0.0, 0.5 * px.y); float c0 = cost0(best);\n"
    "    best += vec2(sfit(cost0(best - qx), c0, cost0(best + qx)), sfit(cost0(best - qy), c0, cost0(best + qy))) * 0.5 * px;\n"
    "    qx *= 0.5; qy *= 0.5; c0 = cost0(best);\n"
    "    best += vec2(sfit(cost0(best - qx), c0, cost0(best + qx)), sfit(cost0(best - qy), c0, cost0(best + qy))) * 0.25 * px; }\n");

/* edge-aware smoothing of the field (two passes after the propagation): a weighted vector median over 3x3 neighbours 4 texels apart
 * (32 output pixels: wide enough to outvote patches of wrong matches, such as an aliased grid), each neighbour j weighted by its confidence
 * 1 / (|a - b| + 0.02) (its own vector's motion-compensated luma difference) times exp(-(5 (g_j - g_c))^2) (g: the motion-compensated luma; little
 * weight across object edges). The output is the candidate with the least weighted distance to the others: one of them, never a blend, so motion
 * edges stay sharp. (Adding each candidate's match cost scored about the same for 3x the reads.) */
static const char *FS_SMOOTH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform vec2 px; varying vec2 uv;\n"
    ENC
    "void main() { vec2 v[9]; float g[9]; float w[9];\n"
    "  for (int i = 0; i < 9; i++) { vec2 q = uv + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * 4.0 * px;\n"
    "    vec4 e = texture2D(mv, q); vec2 d = vec2(dec(e.xy), dec(e.zw)); v[i] = d;\n"
    "    float ga = texture2D(la, q - d * 0.5).r, gb = texture2D(lb, q + d * 0.5).r; g[i] = 0.5 * (ga + gb); w[i] = 1.0 / (abs(ga - gb) + 0.02); }\n"
    "  for (int i = 0; i < 9; i++) { float dg = (g[i] - g[4]) * 5.0; w[i] *= exp(-dg * dg); }\n"
    "  vec2 best = v[4]; float bs = 1e9;\n"
    "  for (int i = 0; i < 9; i++) { float s = 0.0; for (int j = 0; j < 9; j++) s += w[j] * length((v[i] - v[j]) / px);\n"
    "    if (s < bs) { bs = s; best = v[i]; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the static mask of a pair, once per pair at the output size: 1 where a pixel is about the same in a and b and its 3x3 patch (taps 2 pixels
 * apart) is carried, within a pixel, neither by its own motion nor by the camera's (a HUD over a moving world); a flat area that moves is carried. FS_INTERP reads it for the pixel, its 1-pixel ring (anti-aliased
 * HUD edges) and the two sample positions (no ghost copies of a HUD) */
/* the brightness gain from a to b (a flash, a fade), 1x1 per pair from the 1/32 lumas, as enc((k - 1) / 8): FS_INTERP measures its misses
 * against a * k, so a flash does not read as a miss everywhere */
static const char *FS_GAIN =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; varying vec2 uv;\n"
    ENC
    "void main() { float sa = 0.0, sb = 0.0;\n"
    "  for (int y = 0; y < 12; y++) for (int x = 0; x < 16; x++) { vec2 p = 0.04 + 0.92 * (vec2(float(x), float(y)) + 0.5) / vec2(16.0, 12.0); sa += texture2D(la, p).r; sb += texture2D(lb, p).r; }\n"
    "  float k = clamp(sb / max(sa, 0.01), 0.5, 1.5); k = 1.0 + sign(k - 1.0) * max(abs(k - 1.0) - 0.02, 0.0);\n"  /* within 2 %: motion changes what the samples see, not a flash */
    "  gl_FragColor = vec4(enc((k - 1.0) * 0.125), 0.0, 1.0); }\n";

static const char *FS_SMASK =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D gk; uniform vec2 msz; varying vec2 uv; float kg;\n"
    ENC GLOB
    "const float SE0 = 0.03; const float SE1 = 0.08;\n"
    "vec2 at(vec2 c) { vec4 e = texture2D(mv, (c + 0.5) / msz); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "float car(vec2 p, vec2 r) {\n"  /* how far a's 3x3 patch at p (taps 2 pixels apart) is from b's at r, or 1 pixel round r (a vector a little off still carries it): small = carried */
    "  vec2 o = 2.0 * vec2(0.125) / msz, q = vec2(0.125) / msz; float A[9], m = 1.0;\n"
    "  for (int i = 0; i < 9; i++) A[i] = kg * lum(texture2D(texA, p + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * o).rgb);\n"
    "  for (int j = 0; j < 5; j++) { vec2 k = j == 0 ? vec2(0.0) : j == 1 ? vec2(q.x, 0.0) : j == 2 ? vec2(-q.x, 0.0) : j == 3 ? vec2(0.0, q.y) : vec2(0.0, -q.y); float s = 0.0;\n"
    "    for (int i = 0; i < 9; i++) s += abs(A[i] - lum(texture2D(texB, r + k + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * o).rgb));\n"
    "    m = min(m, s / 9.0); if (m < SE0) break; }\n"
    "  return m; }\n"
    "float stat(vec2 p) { vec2 d = at(floor(p * msz)), dp = d * msz * 8.0; if (dot(dp, dp) < 2.25) return 0.0;\n"  /* p holds static content: about the same in a and b, and its patch carried by neither its own vector nor the camera's */
    "  vec3 x = texture2D(texA, p).rgb, y = texture2D(texB, p).rgb; float e = lum(abs(x - y));\n"
    "  if (e >= 0.06) return 0.0;\n"  /* not the same in a and b: no carry search (most pixels of a moving world) */
    "  float c = car(p, p + d); if (c < SE0) return 0.0;\n"  /* a's content at p carried forward */
    "  c = min(c, car(p - d, p)); if (c < SE0) return 0.0;\n"  /* b's content at p carried from a */
    "  vec2 g = glob(); c = min(c, car(p, p + g)); if (c < SE0) return 0.0;\n"  /* the camera's motion carries it (a fine repeat the field took a period off) */
    "  c = min(c, car(p - g, p));\n"
    "  return (1.0 - smoothstep(0.03, 0.06, e)) * smoothstep(SE0, SE1, c); }\n"
    "void main() { kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy); float v = stat(uv); gl_FragColor = vec4(v, v, v, 1.0); }\n";

static const char *FS_INTERP =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mv; uniform vec2 msz; uniform float t; uniform float ag; uniform sampler2D sm; uniform sampler2D gk; uniform sampler2D gmv; uniform vec2 opx; varying vec2 uv; float kg;\n"
    ENC GLOB
    "const float LO = 0.06; const float HI = 0.25;\n"
    "vec2 at(vec2 c) { vec4 e = texture2D(mv, (c + 0.5) / msz); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "float miss2(vec2 d) { return dot(abs(texture2D(texB, uv + (1.0 - t) * d).rgb - kg * texture2D(texA, uv - t * d).rgb), vec3(0.299, 0.587, 0.114)); }\n"
    "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, p); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "float occ(vec2 p, vec2 d, bool inb) {\n"  /* 1 if the sample at p (in b, else in a) is explained by another motion u (the other frame has it at p -+ u): an occluder there */
    "  vec2 u = fat(p); u = fat(inb ? p - 0.5 * u : p + 0.5 * u); vec2 du = (u - d) / opx; if (dot(du, du) < 9.0) return 0.0;\n"
    "  float e = inb ? lum(abs(texture2D(texB, p).rgb - kg * texture2D(texA, p - u).rgb)) : lum(abs(texture2D(texB, p + u).rgb - kg * texture2D(texA, p).rgb));\n"
    "  return 1.0 - smoothstep(0.04, 0.1, e); }\n"
    "void main() {\n"
    "  kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy);\n"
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
    "  float dw = dot(abs(b - kg * a), vec3(0.299, 0.587, 0.114));\n"
    "  float sa = texture2D(sm, uv - t * d).r, sb = texture2D(sm, uv + (1.0 - t) * d).r, hide = 0.0;\n"  /* a sample on static content (a HUD) the moving world passes under */
    "  if (sa > 0.5 && sb > 0.5 && dot(d, d) > 0.0) hide = 1.0;\n"  /* both: the plain blend of the pixel itself (no copy of the HUD) */
    "  else if (sa > 0.5 || sb > 0.5) { w = sa > 0.5 ? b : a; a = w; b = w; dw = 0.0; }\n"  /* one: the other sample alone */
    "  if (dw >= 0.15) {\n"  /* a clear miss: the vectors 6 field texels away (the background beside an object, the object beside it), each by its own miss */
    "    const float R = 6.0; vec2 h[4]; h[0] = at(c + vec2(-R, 0.0)); h[1] = at(c + vec2(R + 1.0, 0.0)); h[2] = at(c + vec2(0.0, -R)); h[3] = at(c + vec2(0.0, R + 1.0));\n"
    "    vec2 bd = d; float bc = dw;\n"
    "    for (int i = 0; i < 4; i++) { float k = miss2(h[i]) + 0.02; if (k < bc) { bc = k; bd = h[i]; } }\n"
    "    { vec2 g = glob(); float k = miss2(g) + 0.01; if (k < bc) { bc = k; bd = g; } }\n"
    "    if (bd != d) { d = bd; a = texture2D(texA, uv - t * d).rgb; b = texture2D(texB, uv + (1.0 - t) * d).rgb; w = mix(a, b, t); dw = dot(abs(b - kg * a), vec3(0.299, 0.587, 0.114)); }\n"
    "  }\n"
    "  if (dot(d, d) == 0.0) { gl_FragColor = vec4(w, 1.0); return; }\n"  /* no motion: the same reads */
    "  vec2 q = 0.5 * opx; float r = max(max(texture2D(sm, uv + q).r, texture2D(sm, uv - q).r), max(texture2D(sm, uv + vec2(q.x, -q.y)).r, texture2D(sm, uv + vec2(-q.x, q.y)).r));\n"
    "  float st = max(smoothstep(0.1, 0.5, r), hide);\n"  /* static here or 1 pixel round (each bilinear tap covers 2 x 2): the plain blend, also on a HUD's anti-aliased edge */
    "  if (st == 0.0 && dw < 0.1) { gl_FragColor = vec4(w, 1.0); return; }\n"  /* below 0.1 every fallback weight below is 0: no fallback reads (most pixels) */
    "  vec3 a0 = texture2D(texA, uv).rgb, b0 = texture2D(texB, uv).rgb;\n"
    "  float d0 = dot(abs(b0 - kg * a0), vec3(0.299, 0.587, 0.114));\n"
    "  if (dw < 0.01) { gl_FragColor = vec4(mix(w, mix(a0, b0, t), st), 1.0); return; }\n"
    "  vec3 p = mix(a0, b0, mix(t, step(0.5, t), ag * smoothstep(LO, HI, d0)));\n"  /* the fallback: FS_MIX's blend with the snap */
    "  vec3 o = mix(w, t < 0.5 ? a : b, 0.5 * smoothstep(0.15, 0.4, dw));\n"  /* a miss: halfway toward the nearer frame, warped (sharp, no ghost) */
    "  float still = max(smoothstep(0.1, 0.4, dw - d0), st);\n"
    "  gl_FragColor = vec4(mix(o, p, still), 1.0);\n"  /* standing still explains it clearly better, or it is static content the motion does not carry: the plain blend */  /* standing still explains it clearly better, or exactly (a HUD over a moving world): the plain blend */
    "}\n";

struct sflow *sflow_create(GLuint (*prog)(const char *fs), GLuint (*prog_2d)(const char *fs))
{
    struct sflow *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->down[1] = prog(FS_DOWN); f->down[0] = prog_2d(FS_DOWN);
    f->half = prog(FS_HALF); f->search = prog(FS_SEARCH); f->refine = prog(FS_REFINE2); f->refine1 = prog(FS_REFINE1); f->prop = prog(FS_PROP);
    f->propsub = prog(FS_PROPSUB); f->smooth = prog(FS_SMOOTH);
    f->gmode = prog(FS_GMODE); f->gcost[0] = prog(FS_GCOST_T); f->gcol[0] = prog(FS_GCOL_T); f->gmin[0] = prog(FS_GMIN_T);
    f->gcost[1] = prog(FS_GCOST_A); f->gcol[1] = prog(FS_GCOL_A); f->gmin[1] = prog(FS_GMIN_A); f->gfin = prog(FS_GFIN);
    f->interp[1] = prog(FS_INTERP); f->interp[0] = prog_2d(FS_INTERP); f->smask[1] = prog(FS_SMASK); f->smask[0] = prog_2d(FS_SMASK); f->gain = prog(FS_GAIN);
    if (!f->down[0] || !f->down[1] || !f->half || !f->search || !f->refine || !f->refine1 || !f->prop || !f->propsub || !f->smooth || !f->interp[0] || !f->interp[1] || !f->smask[0] || !f->smask[1] || !f->gain
        || !f->gmode || !f->gcost[0] || !f->gcol[0] || !f->gmin[0] || !f->gcost[1] || !f->gcol[1] || !f->gmin[1] || !f->gfin) { free(f); return NULL; }  /* programs stay with the context */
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
        while (glGetError() != GL_NO_ERROR) {}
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

/* the motion field of the pair (a, b) (frame numbers ida, idb): its cache entry, or -1 */
static int field(struct sflow *f, GLuint (*rt_ensure)(struct rt *, int, int), int ext, GLuint a, GLuint b, long long ida, long long idb, int ow, int oh)
{
    int w[4], h[4];
    w[0] = (ow + 3) / 4; h[0] = (oh + 3) / 4;
    for (int i = 1; i < 4; i++) { w[i] = (w[i - 1] + 1) / 2; h[i] = (h[i - 1] + 1) / 2; }
    for (int i = 0; i < 2; i++) if (f->c[i].ok && f->c[i].a == ida && f->c[i].b == idb && f->c[i].mv.w == w[1] && f->c[i].mv.h == h[1] && f->c[i].sm.w == ow && f->c[i].sm.h == oh) return i;
    int k = f->next;
    f->next ^= 1;
    f->c[k].ok = 0;
    if (!rt_ensure(&f->mv32, w[3], h[3]) || !rt_ensure(&f->mv16, w[2], h[2]) || !rt_ensure(&f->tmv, w[1], h[1]) || !rt_ensure(&f->c[k].mv, w[1], h[1])
        || !rt_ensure(&f->gm, 1, 1) || !rt_ensure(&f->gc[0], 33, 33) || !rt_ensure(&f->gcl[0], 33, 1) || !rt_ensure(&f->gp[0], 1, 1)
        || !rt_ensure(&f->gc[1], 17, 17) || !rt_ensure(&f->gcl[1], 17, 1) || !rt_ensure(&f->gp[1], 1, 1) || !rt_ensure(&f->c[k].gmv, 3, 1))
        return -1;
    int pa = pyramid(f, rt_ensure, ext, a, ida, w, h, -1);
    int pb = pa < 0 ? -1 : pyramid(f, rt_ensure, ext, b, idb, w, h, pa);
    if (pb < 0) return -1;
    struct rt *la = f->py[pa].l, *lb = f->py[pb].l;
    if (!rt_ensure(&f->c[k].gk, 1, 1)) return -1;
    pass(f->gain, f->c[k].gk.fbo, 1, 1); bind(f->gain, "la", 0, GL_TEXTURE_2D, la[3].tex); bind(f->gain, "lb", 1, GL_TEXTURE_2D, lb[3].tex); tri();
    GLuint gk = f->c[k].gk.tex;
    pass(f->search, f->mv32.fbo, w[3], h[3]); bind(f->search, "la", 0, GL_TEXTURE_2D, la[3].tex); bind(f->search, "lb", 1, GL_TEXTURE_2D, lb[3].tex); bind(f->search, "gk", 6, GL_TEXTURE_2D, gk); tri();
    pass(f->gmode, f->gm.fbo, 1, 1); bind(f->gmode, "cmv", 0, GL_TEXTURE_2D, f->mv32.tex);
    glUniform2f(glGetUniformLocation(f->gmode, "cpx"), 1.0f / (float)w[3], 1.0f / (float)h[3]); tri();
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
    refine(f->refine1, &la[1], &lb[1], &f->mv16, &f->c[k].gmv, &f->tmv, gk);
    for (int it = 0; it < 5; it++) {  /* propagation, then smoothing: ping-pong tmv / field, ending in the field */
        struct rt *src = it % 2 ? &f->c[k].mv : &f->tmv, *dst = it % 2 ? &f->tmv : &f->c[k].mv;
        GLuint pp = it == 2 ? f->propsub : it > 2 ? f->smooth : f->prop;  /* pass 2 (the last propagation) also fits the sub-texel position, 3 and 4 smooth */
        pass(pp, dst->fbo, w[1], h[1]);
        bind(pp, "la", 0, GL_TEXTURE_2D, la[1].tex); bind(pp, "lb", 1, GL_TEXTURE_2D, lb[1].tex); bind(pp, "mv", 2, GL_TEXTURE_2D, src->tex); bind(pp, "gmv", 5, GL_TEXTURE_2D, f->c[k].gmv.tex); bind(pp, "gk", 6, GL_TEXTURE_2D, gk);
        if (it == 2) { bind(pp, "la0", 3, GL_TEXTURE_2D, la[0].tex); bind(pp, "lb0", 4, GL_TEXTURE_2D, lb[0].tex); }
        tri();
    }
    if (!mask_ensure(&f->c[k].sm, ow, oh)) return -1;
    GLuint mp = f->smask[ext ? 1 : 0];
    GLenum target = ext ? GL_TEXTURE_EXTERNAL_OES : GL_TEXTURE_2D;
    pass(mp, f->c[k].sm.fbo, ow, oh);
    bind(mp, "texA", 0, target, a); bind(mp, "texB", 1, target, b); bind(mp, "mv", 2, GL_TEXTURE_2D, f->c[k].mv.tex); bind(mp, "gmv", 3, GL_TEXTURE_2D, f->c[k].gmv.tex); bind(mp, "gk", 4, GL_TEXTURE_2D, gk);
    glUniform2f(glGetUniformLocation(mp, "msz"), (float)f->c[k].mv.w, (float)f->c[k].mv.h);
    tri();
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
    bind(ip, "sm", 3, GL_TEXTURE_2D, f->c[k].sm.tex); bind(ip, "gk", 4, GL_TEXTURE_2D, f->c[k].gk.tex); bind(ip, "gmv", 5, GL_TEXTURE_2D, f->c[k].gmv.tex);
    glUniform2f(glGetUniformLocation(ip, "opx"), 1.0f / (float)ow, 1.0f / (float)oh);
    glUniform2f(glGetUniformLocation(ip, "msz"), (float)f->c[k].mv.w, (float)f->c[k].mv.h);
    glUniform1f(glGetUniformLocation(ip, "t"), t < 0 ? 0 : t > 1 ? 1 : t);
    glUniform1f(glGetUniformLocation(ip, "ag"), ag);
    tri();
    glActiveTexture(GL_TEXTURE0);
    return 0;
}
