/* The GLSL ES 1.00 sources of the motion pass (apklayer patch): included by sharpen_flow.c alone, which describes the algorithm and runs the passes. */
#ifndef SHARPEN_FLOW_FS_H
#define SHARPEN_FLOW_FS_H

/* the encoding of one component in [-1/(2 VSCALE), 1/(2 VSCALE)] uv as two bytes */
#include "sharpen_flow_enc.h"  /* ENC, GLOB */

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
#define CWV "const vec3 CW = vec3(1.0, 2.0, 2.0);\n"
#define PCOST /* SAD (colour) plus a soft census of the luma (each tap against the centre): robust to a brightness change (a flash) */ \
    "uniform sampler2D gk;\n"  /* the pair's brightness gain (FS_GAIN): the SAD compares a * k with b */ \
    "float pcost(vec3 A[9], vec3 B[9]) { float s = 0.0, r = 0.0; vec4 ge = texture2D(gk, vec2(0.5)); float k = 1.0 + 8.0 * (((ge.x * 255.0 + ge.y) / 255.0 - 0.5) / 4.0);\n" \
    "  for (int i = 0; i < 9; i++) { s += dot(abs(vec3(A[i].x * k, (A[i].yz - 0.5) * k + 0.5) - B[i]), CW); r += abs(clamp((A[i].x - A[4].x) * 50.0, -1.0, 1.0) - clamp((B[i].x - B[4].x) * 50.0, -1.0, 1.0)); }\n" \
    "  return 0.3 * s + 0.035 * r; }\n"
/* the symmetric 3x3 match cost of displacement d (uv) at uv, the taps 2.5 texels apart (a 6x6 window for 9 reads: more texture to match,
 * steadier on fine repeats than a dense 3x3) */
/* a tap off the frame (clamped: the edge, not the content there) costs a fixed 0.03 instead: an entering vector is neither lost nor favoured */
#define COST CWV PCOST \
    "float cost(vec2 d) { vec3 A[9], B[9]; vec2 h = d * 0.5; float n = 0.0;\n" \
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = vec2(float(x), float(y)) * (2.5 * px); int i = (y + 1) * 3 + x + 1;\n" \
    "    vec2 pa = uv + k - h, pb = uv + k + h; A[i] = texture2D(la, pa).rgb; B[i] = texture2D(lb, pb).rgb;\n" \
    "    if (any(greaterThan(abs(vec4(pa, pb) - 0.5), vec4(0.5)))) { B[i] = A[i]; n += 1.0; } }\n" \
    "  return pcost(A, B) + 0.03 * n; }\n"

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
    "  for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 d = vec2(float(x), float(y)) * px; float l = 0.01 * length(d / px); if (l >= bc) continue; float c = costf(d) + l; if (c < bc) { bc = c; best = d; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the global motion: a candidate tested at every level, exact to a fraction of an output pixel, so a camera pan, zoom or
 * roll is not quantized to the field's texel steps. gvote, gmode: the most common 1/32 vector (8x8 samples); gcost(T): the robust forward cost over a
 * sparse grid (16x12) of the 1/4 level of 33x33 translations round it, GS output pixels apart; gcost(A): then 17x17 zoom s / roll r (AS apart)
 * about the centre on top of that translation; gcol / gmin: the least cost of a grid, refined by a parabola, as a position in grid steps;
 * gfin: the model as 3 texels (translation; s, r H/W; r W/H) for glob(). */
#define GS "2.0"
#define AS "0.0075"
#define GMP "vec2 gp8(float x, float y) { vec2 p = 0.08 + 0.84 * (vec2(x, y) + 0.5) / 8.0; return (floor(p / cpx) + 0.5) * cpx; }\n"
static const char *FS_GVOTE =  /* 8x8: how many of the 64 vectors lie within 1.5 texels of this pixel's (gmode counted all 64 in its one pixel: 23 us on an RTX 5060 Ti) */
    "precision highp float;\n"
    "uniform sampler2D cmv; uniform vec2 cpx; varying vec2 uv;\n"
    ENC GMP
    "vec2 v(float x, float y) { vec4 e = texture2D(cmv, gp8(x, y)); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { vec2 c = floor(uv * 8.0), o = v(c.x, c.y); float n = 0.0;\n"
    "  for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { vec2 q = abs(o - v(float(x), float(y))) / cpx; n += max(q.x, q.y) < 1.5 ? 1.0 : 0.0; }\n"
    "  gl_FragColor = vec4(n / 255.0); }\n";
static const char *FS_GMODE =
    "precision highp float;\n"
    "uniform sampler2D cmv; uniform sampler2D gv; uniform vec2 cpx;\n"
    ENC GMP
    "void main() { vec2 b = vec2(0.0); float bn = 0.0;\n"
    "  for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x++) { vec2 c = vec2(float(x), float(y)); float n = texture2D(gv, (c + 0.5) / 8.0).r; if (n > bn) { bn = n; b = c; } }\n"
    "  vec4 e = texture2D(cmv, gp8(b.x, b.y)); gl_FragColor = vec4(enc(dec(e.xy)), enc(dec(e.zw))); }\n";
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

/* the camera model refit to the finished field, once per pair (for FS_OCC, the static mask and the picture): a least-squares similarity (translation, zoom,
 * roll about the centre, in pixels) over 16x12 field texels, reweighted four times (the vectors within 12, 3, 1.5, 1, 0.6 pixels of the model before it:
 * objects and HUDs drop out). The grid search above takes the translation before the zoom / roll and misses both by pixels at the borders; the
 * field, matched locally, has them to a fraction of a pixel. Written as gfin (3 texels) for glob(). */
static const char *FS_GFIT =
    "precision highp float;\n"
    "uniform sampler2D mv; uniform sampler2D gmv; uniform vec2 cpx; uniform vec2 opx; varying vec2 uv;\n"
    ENC GLOB
    "vec2 g0, a0; float ry0;\n"  /* the model, read once: glob()'s reads per sample were half of the pass */
    "vec2 gl0(vec2 p) { vec2 q = p - 0.5; return g0 + vec2(a0.x * q.x - a0.y * q.y, ry0 * q.x + a0.x * q.y); }\n"
    "void main() { g0 = gt(1.0 / 6.0); a0 = gt(0.5) * 2.0; ry0 = dec(texture2D(gmv, vec2(5.0 / 6.0, 0.5)).xy) * 2.0;\n"
    "  vec2 hw = 0.5 / opx, T = g0 / opx; float s = a0.x, r = ry0 * opx.x / opx.y, th = 12.0;\n"
    "  for (int it = 0; it < 5; it++) { float sw = 0.0, sqq = 0.0, sqd = 0.0, spd = 0.0; vec2 sq = vec2(0.0), sd = vec2(0.0);\n"
    "    for (int y = 0; y < 12; y++) for (int x = 0; x < 16; x++) { vec2 p = 0.08 + 0.84 * (vec2(float(x), float(y)) + 0.5) / vec2(16.0, 12.0); p = (floor(p / cpx) + 0.5) * cpx;\n"
    "      vec4 e = texture2D(mv, p); vec2 d = vec2(dec(e.xy), dec(e.zw)) / opx, q = p / opx - hw, m = it == 0 ? gl0(p) / opx : T + s * q + r * vec2(-q.y, q.x);\n"
    "      if (length(d - m) < th) { sw += 1.0; sq += q; sd += d; sqq += dot(q, q); sqd += dot(q, d); spd += dot(vec2(-q.y, q.x), d); } }\n"
    "    th = it == 0 ? 3.0 : it == 1 ? 1.5 : it == 2 ? 1.0 : 0.6;\n"
    "    if (sw < 16.0) continue;\n"  /* too few agree: keep the model */
    "    vec2 qm = sq / sw, dm = sd / sw, pm = vec2(-qm.y, qm.x); float v = max(sqq / sw - dot(qm, qm), 1.0);\n"
    "    s = (sqd / sw - dot(qm, dm)) / v; r = (spd / sw - dot(pm, dm)) / v; T = dm - s * qm - r * pm; }\n"
    "  float no = 0.0, nn = 0.0;\n"  /* the grid search's model stays where it explains as much of the field (within a pixel) */
    "  for (int y = 0; y < 12; y++) for (int x = 0; x < 16; x++) { vec2 p = 0.08 + 0.84 * (vec2(float(x), float(y)) + 0.5) / vec2(16.0, 12.0); p = (floor(p / cpx) + 0.5) * cpx;\n"
    "    vec4 e = texture2D(mv, p); vec2 d = vec2(dec(e.xy), dec(e.zw)) / opx, q = p / opx - hw;\n"
    "    no += length(d - gl0(p) / opx) < 1.0 ? 1.0 : 0.0; nn += length(d - T - s * q - r * vec2(-q.y, q.x)) < 1.0 ? 1.0 : 0.0; }\n"
    "  if (no >= nn) { gl_FragColor = texture2D(gmv, vec2((floor(uv.x * 3.0) + 0.5) / 3.0, 0.5)); return; }\n"
    "  vec2 g = T * opx; if (length(T) < 0.25) g = vec2(0.0);\n"
    "  if (abs(s) < 0.0005 && abs(r) < 0.0005) { s = 0.0; r = 0.0; }\n"
    "  float i = floor(uv.x * 3.0);\n"
    "  gl_FragColor = i < 0.5 ? vec4(enc(g.x), enc(g.y)) : i < 1.5 ? vec4(enc(s * 0.5), enc(r * opx.x / opx.y * 0.5)) : vec4(enc(r * opx.y / opx.x * 0.5), enc(0.0)); }\n";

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
    "  for (int y = -" R "; y <= " R "; y++) for (int x = -" R "; x <= " R "; x++) { vec2 o = vec2(float(x), float(y)); vec2 d = c0 + o * px; float l = 0.01 * length(o); if (l >= bc) continue; float c = cost(d) + l; if (c < bc) { bc = c; best = d; } }\n" \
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
    "float cost0(vec2 d) { float c = 0.0, m = 0.0; vec2 h = d * 0.5; float e[9];\n"  /* zero-mean SAD: a flash or fade does not bias the fit */ \
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = vec2(float(x), float(y)) * px; int i = (y + 1) * 3 + x + 1;\n" \
    "    e[i] = texture2D(la0, uv + k - h).r - texture2D(lb0, uv + k + h).r; m += e[i]; }\n" \
    "  m /= 9.0; for (int i = 0; i < 9; i++) c += abs(e[i] - m);\n" \
    "  return c; }\n" \
    "float sfit(float m, float c, float p) { float den = max(m, p) - c; return den > 1e-4 ? clamp(0.5 * (m - p) / den, -0.5, 0.5) : 0.0; }\n" \
    "void main() { vec2 v[6]; v[0] = at(vec2(0.0)); v[1] = at(vec2(-1.0, 0.0)); v[2] = at(vec2(1.0, 0.0)); v[3] = at(vec2(0.0, -1.0)); v[4] = at(vec2(0.0, 1.0)); v[5] = glob();\n" \
    "  vec2 best = v[0]; float bc = 1e9;\n" \
    "  for (int i = 0; i < 6; i++) { bool sn = false; for (int j = 0; j < i; j++) sn = sn || v[i] == v[j]; if (sn) continue;\n"  /* the same vector again never wins: its cost is known */ \
    "    float sm = 0.0; for (int j = 1; j < 5; j++) sm += length((v[i] - v[j]) / px);\n" \
    "    if (0.03 * sm >= bc) continue;\n"  /* nor one whose other terms cost as much already */ \
    "    float c = cost(v[i]) + 0.03 * sm + (i == 0 ? 0.0 : 0.005); if (c < bc) { bc = c; best = v[i]; } }\n" \
    SUB \
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n"
static const char *FS_PROP = PROP("");
/* the last propagation pass also refines a non-zero vector on the 1/4 level (cost0: a 3x3 over every second 1/4 texel, zero-mean): an equiangular
 * (V) fit of the luma cost at +-1/2, then +-1/4 of a 1/8 texel on each axis, after REFINE1's whole-texel fit; the zero vector stays exact (HUDs, stills) */
static const char *FS_PROPSUB = PROP(
    "  if (dot(best, best) > 0.0) {\n"
    "    vec2 qx = vec2(0.5 * px.x, 0.0), qy = vec2(0.0, 0.5 * px.y); float c0 = cost0(best);\n"
    "    best += vec2(sfit(cost0(best - qx), c0, cost0(best + qx)), sfit(cost0(best - qy), c0, cost0(best + qy))) * 0.5 * px;\n"
    "    qx *= 0.5; qy *= 0.5; c0 = cost0(best);\n"
    "    best += vec2(sfit(cost0(best - qx), c0, cost0(best + qx)), sfit(cost0(best - qy), c0, cost0(best + qy))) * 0.25 * px; }\n");

/* edge-aware smoothing (two passes): a weighted vector median over 3x3 neighbours sp texels apart, 6 then 4 (wide enough to outvote patches of
 * wrong matches such as an aliased grid), weighted by confidence 1 / (|a k - b| + 0.02) times exp(-(5 (g_j - g_c))^2) (g: the motion-compensated
 * luma; little weight across object edges). The output is one of the candidates, never a blend (edges stay sharp). A neighbour's vector is first
 * moved to the centre along the camera's zoom / roll where that brings it nearer the centre's (the wide window does not bend a zoom field). */
static const char *FS_SMOOTH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D gk; uniform vec2 px; uniform float sp; varying vec2 uv;\n"
    ENC
    "vec2 gt(float x) { vec4 e = texture2D(gmv, vec2(x, 0.5)); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { vec2 v[9]; float g[9]; float w[9]; float k = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy);\n"  /* a * k against b (a flash): else every confidence drops alike */
    "  vec2 gz = gt(0.5) * 2.0; float ry = dec(texture2D(gmv, vec2(5.0 / 6.0, 0.5)).xy) * 2.0;\n"  /* the camera's zoom / roll (GLOB's linear part) */
    "  for (int i = 0; i < 9; i++) { vec2 q = uv + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * sp * px;\n"
    "    vec4 e = texture2D(mv, q); vec2 d = vec2(dec(e.xy), dec(e.zw));\n"
    "    v[i] = d; float ga = texture2D(la, q - d * 0.5).r, gb = texture2D(lb, q + d * 0.5).r; g[i] = 0.5 * (ga + gb); w[i] = 1.0 / (abs(ga * k - gb) + 0.02); }\n"
    "  for (int i = 0; i < 9; i++) { float dg = (g[i] - g[4]) * 5.0; w[i] *= exp(-dg * dg);\n"
    "    vec2 o = vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * sp * px, m = v[i] - vec2(gz.x * o.x - gz.y * o.y, ry * o.x + gz.x * o.y);\n"
    "    if (length(m - v[4]) < length(v[i] - v[4])) v[i] = m; }\n"
    "  vec2 best = v[4]; float bs = 1e9;\n"
    "  for (int i = 0; i < 9; i++) { float s = 0.0; for (int j = 0; j < 9; j++) s += w[j] * length((v[i] - v[j]) / px);\n"
    "    if (s < bs) { bs = s; best = v[i]; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the edge snap, after the smoothing: the ~48-pixel block windows let a textured object's vector spill 2-4 texels into its surroundings. A texel
 * takes one of 12 neighbours' vectors (2 or 4 texels away) or the global one where that matches clearly better on the 1/4 luma (3x3, 4 px steps):
 * by a margin, under half its own cost, under a bound and under half its window's texture (a flat window is no evidence). Not at the picture's edges. */
static const char *FS_SNAP =
    "precision highp float;\n"
    "uniform sampler2D mv; uniform sampler2D la0; uniform sampler2D lb0; uniform sampler2D gk; uniform sampler2D gmv; uniform vec2 px; varying vec2 uv; float kg;\n"
    ENC GLOB
    "float tx;\n"  /* the last fc's texture: how much its 3x3 varies (in a and in b) */
    "float fc(vec2 d) { float c = 0.0, A[9], B[9]; vec2 h = d * 0.5; tx = 0.0;\n"
    "  for (int i = 0; i < 9; i++) { vec2 k = vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * 0.5 * px;\n"
    "    A[i] = kg * texture2D(la0, uv + k - h).r; B[i] = texture2D(lb0, uv + k + h).r; c += abs(A[i] - B[i]); }\n"
    "  for (int i = 0; i < 9; i++) tx += abs(A[i] - A[4]) + abs(B[i] - B[4]);\n"
    "  return c; }\n"
    "bool inside(vec2 d) { vec2 m = abs(uv - 0.5) + abs(d) * 0.5 + px; return max(m.x, m.y) < 0.5; }\n"  /* both samples in the picture (at its edges, content that enters matches nothing) */
    "vec2 at(vec2 o) { vec4 e = texture2D(mv, uv + o * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "const float SM = 0.1; const float TX = 0.5;\n"
    "void main() { kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy); vec2 best = at(vec2(0.0)); float bc = fc(best), c0 = bc;\n"
    "  if (!inside(best)) { gl_FragColor = vec4(enc(best.x), enc(best.y)); return; }\n"
    "  for (int i = 0; i < 13; i++) { int j = i < 4 ? i : i + 1; vec2 o = 2.0 * vec2(float(j - (j / 3) * 3 - 1), float(j / 3 - 1));\n"  /* the 3x3 ring 2 apart, */
    "    if (i >= 8) o = i == 8 ? vec2(-4.0, 0.0) : i == 9 ? vec2(4.0, 0.0) : i == 10 ? vec2(0.0, -4.0) : vec2(0.0, 4.0);\n"  /* 4 apart on the axes, the global vector */
    "    vec2 v = i == 12 ? glob() : at(o); if (length((v - best) / px) < 0.5 || !inside(v)) continue;\n"
    "    float c = fc(v); if (c + SM < bc && c < 0.5 * c0 && c < 0.25 && c < TX * tx) { bc = c; best = v; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the last field pass (FS_GFIT and FS_OCC read its result), at the field's size on the full-resolution frames (the pyramid's tent blurs a fine repeat away: a fence's 3 px bars are
 * mush at 1/8, so the field there drifts a pixel or more, and along bars the cost is flat in their direction): per texel, its vector or the
 * camera's, whichever matches its 8 x 8 block better (8 bilinear taps at pixel corners, 2 x 2 each, symmetric as FS_INTERP samples at t = 1/2; only
 * where they differ by over half a pixel, else the camera's), then equiangular fits of a non-zero vector at +-1 and +-1/2 pixel on each axis on the
 * central 4 x 4 pixels (the camera's model is often 1/2 pixel off: its grid is on the 1/4 level). Bandwidth: each 8 x 8 cost reads both frames
 * whole once over the field, so the fits take the 4 x 4 (on mp100's Vega 8 the 8 x 8 everywhere cost 1.9 ms a pair, this 0.5) */
static const char *FS_VERIFY =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D gk; uniform vec2 opx; uniform vec2 px; varying vec2 uv; float kg;\n"
    ENC GLOB
    "float fc(vec2 d) { float c = 0.0; vec2 h = 0.5 * d;\n"  /* the sub-pixel fits: the central 4 x 4 pixels (4 bilinear taps) */
    "  for (int y = 0; y < 2; y++) for (int x = 0; x < 2; x++) { vec2 p = uv + (vec2(float(x), float(y)) * 2.0 - 1.0) * opx;\n"
    "    c += dot(abs(texture2D(texB, p + h).rgb - kg * texture2D(texA, p - h).rgb), vec3(1.0)); }\n"
    "  return c; }\n"
    "float fc8(vec2 d) { float c = 0.0; vec2 h = 0.5 * d;\n"  /* the choice of vector: the 8 x 8 block (8 taps, a checkerboard of 2 x 2): a small object's edge needs the wider window */
    "  for (int y = 0; y < 2; y++) for (int x = 0; x < 4; x++) { vec2 p = uv + (vec2(float(x), float(y * 2) + mod(float(x), 2.0)) * 2.0 - 3.0) * opx;\n"
    "    c += dot(abs(texture2D(texB, p + h).rgb - kg * texture2D(texA, p - h).rgb), vec3(1.0)); }\n"
    "  return c; }\n"
    "float sfit(float m, float c, float p, float l) { float den = max(m, p) - c; return den > 1e-4 ? clamp(0.5 * (m - p) / den, -l, l) : 0.0; }\n"
    "vec2 at(vec2 o) { vec4 e = texture2D(mv, uv + o * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy);\n"
    "  vec2 v = at(vec2(0.0)), g = glob(); float c = fc(v);\n"
    "  vec2 n = max(max(abs(at(vec2(-1.0, 0.0)) - v), abs(at(vec2(1.0, 0.0)) - v)), max(abs(at(vec2(0.0, -1.0)) - v), abs(at(vec2(0.0, 1.0)) - v))) / opx;\n"  /* an edge between motions: a block of two motions, no fit (it would settle between them) */
    "  if (length((g - v) / opx) > 0.5) { float k8 = fc8(g), c8 = fc8(v); if (k8 - 0.1 < c8) { v = g; c = fc(g); } } else if (g != v) { v = g; c = fc(g); }\n"
    "  if (dot(v, v) > 0.0 && max(n.x, n.y) < 4.0) { vec2 qx = vec2(opx.x, 0.0), qy = vec2(0.0, opx.y);\n"
    "    vec2 u = v + vec2(sfit(fc(v - qx), c, fc(v + qx), 1.0), sfit(fc(v - qy), c, fc(v + qy), 1.0)) * opx; float k = fc(u);\n"
    "    if (k < c) { v = u; c = k; }\n"  /* each step only where it matches better (an occlusion matches nowhere: the fit would wander) */
    "    qx *= 0.5; qy *= 0.5; u = v + vec2(sfit(fc(v - qx), c, fc(v + qx), 0.5), sfit(fc(v - qy), c, fc(v + qy), 0.5)) * 0.5 * opx;\n"
    "    if (fc(u) < c) v = u; }\n"
    "  gl_FragColor = vec4(enc(v.x), enc(v.y)); }\n";

/* the light field made finer where the light picture is shown alone (fine() in sharpen_flow.c): two least-squares (Lucas-Kanade) steps of each vector on 5 x 5 texels of the
 * 1/4 level, from the brightness gradients there. The V-shaped fits before it are a fraction of a pixel off, which the average with ZeroFG's picture hides. A zero
 * vector (a HUD, a still) stays, and a flat window hardly moves its vector (LAM). One read of 7 x 7 serves the differences and the gradients, the second step
 * keeps the gradients: 146 reads (two passes that read each gradient took 500: 0.05 ms a pair at 1080p on an RTX 5060 Ti) */
static const char *FS_LK =
    "precision highp float;\n"
    "uniform sampler2D mv; uniform sampler2D la0; uniform sampler2D lb0; uniform sampler2D gk; uniform vec2 px; varying vec2 uv;\n"
    ENC
    "const float LAM = 0.002;\n"
    "void main() { vec4 o = texture2D(mv, uv); vec2 v = vec2(dec(o.xy), dec(o.zw)), q = 0.5 * px, g[25]; float S[49], E[49];\n"
    "  if (v == vec2(0.0)) { gl_FragColor = o; return; }\n"
    "  float kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy);\n"
    "  for (int y = 0; y < 7; y++) for (int x = 0; x < 7; x++) { vec2 p = uv + (vec2(float(x), float(y)) - 3.0) * q; float a = kg * texture2D(la0, p - 0.5 * v).r, b = texture2D(lb0, p + 0.5 * v).r; S[y * 7 + x] = a + b; E[y * 7 + x] = b - a; }\n"
    "  for (int n = 0; n < 2; n++) { float xx = LAM, yy = LAM, xy = 0.0; vec2 r = vec2(0.0);\n"
    "    for (int y = 0; y < 5; y++) for (int x = 0; x < 5; x++) { int i = y * 5 + x, c = y * 7 + x + 8; float e;\n"
    "      if (n == 0) { g[i] = 0.25 * vec2(S[c + 1] - S[c - 1], S[c + 7] - S[c - 7]); e = E[c]; }\n"  /* the mean gradient of both frames, a texel */
    "      else { vec2 p = uv + (vec2(float(x), float(y)) - 2.0) * q; e = texture2D(lb0, p + 0.5 * v).r - kg * texture2D(la0, p - 0.5 * v).r; }\n"
    "      float w = 0.05 / (abs(e) + 0.05); vec2 h = g[i]; xx += w * h.x * h.x; yy += w * h.y * h.y; xy += w * h.x * h.y; r -= w * e * h; }\n"  /* w: what does not match (an occlusion) counts less */
    "    v += clamp(vec2(yy * r.x - xy * r.y, xx * r.y - xy * r.x) / max(xx * yy - xy * xy, 1e-9), -1.0, 1.0) * q; }\n"
    "  gl_FragColor = vec4(enc(v.x), enc(v.y)); }\n";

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

/* the static mask of a pair, once per pair at the output size: 1 where a pixel is about the same in a and b and its 3x3 patch (taps 2 pixels
 * apart) is carried, within a pixel, neither by its own motion nor by the camera's (refit; also tested where its own vector is ~0); a flat area
 * that moves is carried; or translucent text and thin lines (ovl). FS_INTERP reads it for the pixel, its ring and the two sample positions (no copies of a HUD) */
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
    "vec2 nb(int j) { vec2 q = vec2(0.125) / msz; return j == 0 ? vec2(0.0) : j == 1 ? vec2(q.x, 0.0) : j == 2 ? vec2(-q.x, 0.0) : j == 3 ? vec2(0.0, q.y) : vec2(0.0, -q.y); }\n"
    "float pc(vec3 x, vec2 r) { float m = 1.0; for (int j = 0; j < 5; j++) m = min(m, lum(abs(x - texture2D(texB, r + nb(j)).rgb))); return m; }\n"  /* how far colour x (of a) is from b at r or 1 pixel round it */
    "float pa(vec3 y, vec2 r) { float m = 1.0; for (int j = 0; j < 5; j++) m = min(m, lum(abs(kg * texture2D(texA, r + nb(j)).rgb - y))); return m; }\n"  /* the same for y (of b) in a */
    "float ovl(vec2 p, vec2 d, vec3 x, vec3 y, float e) {\n"  /* thin anti-aliased HUD text is translucent: the world shows through, so a and b differ there (e, 0 on an opaque line); pixel by pixel,
                                                                * no motion (its own, the camera's, either way) explains it as well as standing does */
    "  float c = pc(x, p + d); if (c - e < 0.02) return 0.0; c = min(c, pa(y, p - d)); if (c - e < 0.02) return 0.0;\n"  /* stop at the first motion that explains it (most of a moving world) */
    "  vec2 g = glob(); if (g != d) { c = min(c, pc(x, p + g)); if (c - e < 0.02) return 0.0; c = min(c, pa(y, p - g)); }\n"
    "  return smoothstep(0.02, 0.06, c - e); }\n"
    "float stat(vec2 p) { vec2 d = at(floor(p * msz)), dp = d * msz * 8.0; if (dot(dp, dp) < 2.25) { d = glob(); dp = d * msz * 8.0; if (dot(dp, dp) < 2.25) return 0.0; }\n"  /* p holds static content: about the same in a and b, and its patch carried by neither its own vector nor the camera's */
    "  vec3 x = kg * texture2D(texA, p).rgb, y = texture2D(texB, p).rgb; float e = lum(abs(x - y));\n"  /* a * k: a flash is not a change */
    "  float o = e < 0.2 ? ovl(p, d, x, y, e) : 0.0;\n"  /* above 0.2 it is the world. Exactly the same (e ~ 0) counts too: a thin line over a flat world, whose patch is mostly that world (car: carried) */
    "  if (e >= 0.06) return o;\n"  /* not the same in a and b: no patch carry search (most pixels of a moving world) */
    "  float c = car(p, p + d); if (c < SE0) return o;\n"  /* a's content at p carried forward */
    "  c = min(c, car(p - d, p)); if (c < SE0) return o;\n"  /* b's content at p carried from a */
    "  vec2 g = glob(); if (g != d) { c = min(c, car(p, p + g)); if (c < SE0) return o;\n"  /* the camera's motion carries it (a fine repeat the field took a period off) */
    "  c = min(c, car(p - g, p)); }\n"
    "  return max(o, (1.0 - smoothstep(0.03, 0.06, e)) * smoothstep(SE0, SE1, c)); }\n"
    "void main() { kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy); float v = stat(uv); gl_FragColor = vec4(v, v, v, 1.0); }\n";

/* where the static mask has marks at all, once per pair: 1 for a cell of 32 x 32 pixels with one over 0.1. Drawn in two steps of 4 x 4 taps,
 * 8 x 8 pixels (d = 2: each tap the mean of 2 x 2 texels), then 4 x 4 of those (d = 1): one step of 16 x 16 took twice the time. Read bilinearly at a pixel it is over 0 wherever a mark lies within 13 pixels to a side: FS_SFILL and FS_INTERP skip their mask reads elsewhere (most
 * of a moving world), the same pixels for less */
static const char *FS_SCELL =
    "precision highp float;\n"
    "uniform sampler2D sm; uniform vec2 spx; uniform float d;\n"
    "void main() { vec2 o = floor(gl_FragCoord.xy) * 4.0 * d + 0.5 * d; float m = 0.0;\n"
    "  for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) m = max(m, texture2D(sm, (o + d * vec2(float(x), float(y))) * spx).r);\n"
    "  gl_FragColor = vec4(step(0.02, m)); }\n";
/* where a pair and the one before both have marks (FS_ZCAS's HUD), once per pair: 1 for a cell of 8 x 8 pixels with a mark over 0.1 in both. Read bilinearly it is over
 * 0 wherever such a mark lies within 4 pixels: elsewhere (most of a moving world, whose lone marks do not stay) the mix reads neither mask */
static const char *FS_HCELL =
    "precision highp float;\n"
    "uniform sampler2D sm; uniform sampler2D sp; uniform vec2 spx;\n"
    "void main() { vec2 o = floor(gl_FragCoord.xy) * 8.0 + 1.0; float m = 0.0;\n"
    "  for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) { vec2 p = (o + 2.0 * vec2(float(x), float(y))) * spx; m = max(m, min(texture2D(sm, p).r, texture2D(sp, p).r)); }\n"
    "  gl_FragColor = vec4(step(0.02, m)); }\n";
#define NEAR "uniform sampler2D cm; uniform vec2 cs;\nbool near() { return texture2D(cm, uv * cs).r > 0.02; }\n"

/* the static mask's holes filled, once per pair at the output size: a pixel about the same in a and b (a flat bar, a glyph's inside, a stroke over
 * a bright sky the patch test cannot tell from the world) with marked pixels on both sides (left and right, or above and below, within 12 pixels) */
static const char *FS_SFILL =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D sm; uniform sampler2D gk; uniform vec2 px; varying vec2 uv;\n"
    ENC NEAR
    "const float FE = 0.04;\n"
    "float side(vec2 o) { float m = 0.0; for (int i = 1; i <= 6; i++) m = max(m, texture2D(sm, uv + float(i) * 2.0 * o).r); return m; }\n"
    "void main() { float m = texture2D(sm, uv).r;\n"
    "  if (m < 0.5 && near()) { float kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy);\n"
    "    float e = dot(abs(kg * texture2D(texA, uv).rgb - texture2D(texB, uv).rgb), vec3(0.299, 0.587, 0.114));\n"
    "    if (e < FE) { vec2 hx = vec2(px.x, 0.0), hy = vec2(0.0, px.y);\n"
    "      float f = side(hx), v = side(hy); if (f > 0.3) f = min(f, side(-hx)); if (v > 0.3) v = min(v, side(-hy)); f = max(f, v);\n"  /* a side of 0.3 or less fills nothing: the other one is not read */
    "      m = max(m, smoothstep(0.3, 0.7, f) * (1.0 - smoothstep(0.5 * FE, FE, e))); } }\n"
    "  gl_FragColor = vec4(m, m, m, 1.0); }\n";

/* occlusion (once per pair, field size): where the texel's own vector does not match (seen in one frame only), each neighbour vector v (3, 6, 10
 * texels away, and the camera's) that matches where it comes from is followed to a and b; a side whose landing shows content another such u carries
 * (the field at u's mid-time position is u, and u matches there) is hidden, so the texel is v seen in the other frame alone. Of those (one side
 * hidden, not both) the one nearest the camera's motion wins (the background an object covers). Output: the vector, the side in the 2 low bits of
 * x's low byte (0 none, 1 a alone, 2 b alone). Costs on the 1/4 level, taps 1 texel apart (wider taps marked an object's whole rim). */
#define OCT "0.5"
static const char *FS_OCC =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform sampler2D gmv; uniform vec2 px; varying vec2 uv;\n"
    ENC CWV PCOST GLOB
    "float costp(vec2 p, vec2 d) { vec3 A[9], B[9]; vec2 h = d * 0.5;\n"
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 k = vec2(float(x), float(y)) * (0.5 * px); int i = (y + 1) * 3 + x + 1;\n"
    "    A[i] = texture2D(la, p + k - h).rgb; B[i] = texture2D(lb, p + k + h).rgb; }\n"
    "  return pcost(A, B); }\n"
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, (floor(p / px) + 0.5) * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "vec2 V[13]; float ok[13];\n"
    "float hid(vec2 v, bool inb) {\n"  /* 1 if v's sample in b (inb) or a is content another candidate u carries reliably */
    "  vec2 p = inb ? uv + 0.5 * v : uv - 0.5 * v;\n"
    "  for (int i = 0; i < 13; i++) { if (ok[i] < 0.5) continue; vec2 u = V[i], du = (u - v) / px; if (dot(du, du) < 4.0) continue;\n"
    "    vec2 m = inb ? p - 0.5 * u : p + 0.5 * u, dc = (fat(m) - u) / px; if (dot(dc, dc) > 1.0) continue;\n"
    "    if (costp(m, u) < " OCT ") return 1.0; }\n"
    "  return 0.0; }\n"
    "void main() { vec2 v0 = fat(uv), best = v0; float sd = 0.0;\n"
    "  if (costp(uv, v0) >= " OCT ") { vec2 g = glob(); float bs = 1e9;\n"
    "    for (int i = 0; i < 13; i++) { float r = i < 4 ? 3.0 : i < 8 ? 6.0 : 10.0; int j = i - (i / 4) * 4; vec2 o = j == 0 ? vec2(r, 0.0) : j == 1 ? vec2(-r, 0.0) : j == 2 ? vec2(0.0, r) : vec2(0.0, -r);\n"
    "      V[i] = i == 12 ? g : fat(uv + o * px); ok[i] = i == 12 || costp(uv + o * px, V[i]) < " OCT " ? 1.0 : 0.0; }\n"  /* a candidate: reliable where it comes from */
    "    for (int i = 0; i < 13; i++) { if (ok[i] < 0.5) continue; vec2 v = V[i];\n"
    "      float ha = hid(v, false), hb = hid(v, true); if (ha == hb) continue;\n"
    "      float sc = length((v - g) / px) + (i < 4 ? 0.0 : i < 8 ? 0.3 : 0.6); if (sc < bs) { bs = sc; best = v; sd = hb > 0.5 ? 1.0 : 2.0; } } }\n"
    "  vec4 o = vec4(enc(best.x), enc(best.y)); o.y = (floor(o.y * 255.0 / 4.0 + 0.001) * 4.0 + sd) / 255.0; gl_FragColor = o; }\n";

/* FS_INTERP's two samples: bilinear, or (the sharp variant, the GPU budget permitting) Catmull-Rom in 5 bilinear taps, clamped to the 2 x 2 texels
 * round the sample (no ringing) and bilinear where those span a hard edge (a box-filtered 1-pixel line moves exactly under bilinear; the cubic
 * overshoots it). Bilinear at a fractional position blurs by up to half a pixel: the in-between pictures were softer than the app's own frames
 * (a pulse in sharpness while the camera moves). Taken from the source's texel grid (opx: the source is at the output size). The five taps are left out where the sample
 * falls on a texel (what stands still: the texel is the answer), where the four texels differ by one level at most, and where the bilinear one counts alone */
#define SAMPLES_BILINEAR "vec3 ca(vec2 p) { return texture2D(texA, p).rgb; }\nvec3 cb(vec2 p) { return texture2D(texB, p).rgb; }\n"
#define CR(N, S) \
    "vec3 " N "(vec2 p) { vec2 sp = p / opx, tp = floor(sp - 0.5) + 0.5, f = sp - tp, z = min(f, 1.0 - f);\n" \
    "  if (max(z.x, z.y) < 0.00390625) return texture2D(" S ", p).rgb;\n" \
    "  vec3 c00 = texture2D(" S ", tp * opx).rgb, c10 = texture2D(" S ", (tp + vec2(1.0, 0.0)) * opx).rgb, c01 = texture2D(" S ", (tp + vec2(0.0, 1.0)) * opx).rgb, c11 = texture2D(" S ", (tp + 1.0) * opx).rgb;\n" \
    "  vec3 lo = min(min(c00, c10), min(c01, c11)), hi = max(max(c00, c10), max(c01, c11)), bl = mix(mix(c00, c10, f.x), mix(c01, c11, f.x), f.y), e = hi - lo; float h = dot(e, vec3(0.299, 0.587, 0.114));\n" \
    "  if (max(e.x, max(e.y, e.z)) < 0.006 || h >= 0.5) return bl;\n" \
    "  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);\n" \
    "  vec2 w12 = w1 + w2, t0 = (tp - 1.0) * opx, t3 = (tp + 2.0) * opx, t12 = (tp + w2 / w12) * opx;\n" \
    "  vec3 r = texture2D(" S ", vec2(t12.x, t0.y)).rgb * (w12.x * w0.y) + texture2D(" S ", vec2(t0.x, t12.y)).rgb * (w0.x * w12.y) + texture2D(" S ", t12).rgb * (w12.x * w12.y)\n" \
    "    + texture2D(" S ", vec2(t3.x, t12.y)).rgb * (w3.x * w12.y) + texture2D(" S ", vec2(t12.x, t3.y)).rgb * (w12.x * w3.y);\n" \
    "  r = clamp(r / (w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y), lo, hi);\n" \
    "  return mix(r, bl, smoothstep(0.25, 0.5, h)); }\n"
#define SAMPLES_SHARP CR("ca", "texA") CR("cb", "texB")

/* A cut (a scene change, a menu, a turn past the search's reach): the finished field carries little of a into b. As zerofg/shaders/df/df_cut.comp, on this field.
 * FS_CUTN: at each of CUTW x CUTH points the correlation of a 5x5 patch (taps 2 texels apart on the 1/4 level, a window of 36 x 36 pixels) of a at p - d/2 with b's at
 * p + d/2 (zero mean: a flash or a fade does not count), or in place (a flash over a still picture spoils the field); whether there is texture to judge; how much the mean
 * changes. FS_CUT: a cut where under 40 % of the textured points correlate by over 0.5, or over 8 % of all points do not and change by over 0.15. On game footage unrelated
 * frames carry 16-29 % (up to 52 % under a HUD that stays: then a miss), frames 1/10 s apart 51 % and more. Under 5 % textured: no judgement, no cut */
#define CUTW 32
#define CUTH 18
static const char *FS_CUTN =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform vec2 lpx; varying vec2 uv;\n"
    ENC
    "vec3 fit(vec2 h) { float a = 0.0, b = 0.0, aa = 0.0, bb = 0.0, ab = 0.0;\n"
    "  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) { vec2 o = uv + vec2(float(x), float(y)) * 2.0 * lpx;\n"
    "    float p = texture2D(la, o - h).r, q = texture2D(lb, o + h).r; a += p; b += q; aa += p * p; bb += q * q; ab += p * q; }\n"
    "  a /= 25.0; b /= 25.0; float va = max(aa / 25.0 - a * a, 0.0), vb = max(bb / 25.0 - b * b, 0.0), c = ab / 25.0 - a * b;\n"
    "  return vec3(clamp(c / sqrt(max(va, 1.5e-5) * max(vb, 1.5e-5)), 0.0, 1.0), max(va, vb) > 0.00025 ? 1.0 : 0.0, abs(a - b)); }\n"
    "void main() { vec4 e = texture2D(mv, uv); vec3 m = fit(0.5 * vec2(dec(e.xy), dec(e.zw))); gl_FragColor = vec4(max(m.x, fit(vec2(0.0)).x), m.yz, 1.0); }\n";
static const char *FS_CUT =
    "precision highp float;\n"
    "uniform sampler2D cn; varying vec2 uv;\n"
    "void main() { float n = 0.0, g = 0.0, c = 0.0;\n"
    "  for (int y = 0; y < 18; y++) for (int x = 0; x < 32; x++) { vec4 e = texture2D(cn, (vec2(float(x), float(y)) + 0.5) / vec2(32.0, 18.0)); float k = step(0.5, e.r); n += e.g; g += e.g * k; c += e.g * (1.0 - k) * step(0.15, e.b); }\n"
    "  gl_FragColor = vec4(n >= 29.0 && (g < 0.4 * n || c > 46.0) ? 1.0 : 0.0); }\n";

static const char *FS_INTERP =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mv; uniform vec2 msz; uniform float t; uniform float ag; uniform sampler2D sm; uniform sampler2D gk; uniform sampler2D gmv; uniform sampler2D oc; uniform vec2 opx; uniform float al; varying vec2 uv; float kg;\n"  /* al: 1 where the light picture is shown alone */
    ENC GLOB NEAR
    "const float LO = 0.06; const float HI = 0.25; const float EM = 20.0; const float SS = 0.3; const float LQ = 0.0025;\n"  /* SS: a sample on the mask (translucent text is marked only partly) */
    "vec2 at(vec2 c) { vec4 e = texture2D(mv, (c + 0.5) / msz); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "float miss2(vec2 d) { vec2 pa = uv - t * d, pb = uv + (1.0 - t) * d; if (any(greaterThan(abs(pa - 0.5), vec2(0.5))) != any(greaterThan(abs(pb - 0.5), vec2(0.5)))) return 0.12;\n"  /* one sample outside: not verifiable, below a clear miss */
    "  return dot(abs(texture2D(texB, pb).rgb - kg * texture2D(texA, pa).rgb), vec3(0.299, 0.587, 0.114)); }\n"
    "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
    "float out1(vec2 p) { vec2 o = max(-p, p - 1.0) / opx; return max(o.x, o.y); }\n"  /* how many pixels p lies outside the picture */
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, p); return vec2(dec(e.xy), dec(e.zw)); }\n"
    SAMPLES_BILINEAR  /* sflow_create swaps it for SAMPLES_SHARP in the sharp variant */
    "vec3 layer(vec3 A, vec3 B, vec3 wt, vec2 d) {\n"  /* a translucent static layer (a HUD's anti-aliased text, a see-through panel) over the moving world:
                                                       * the world's share (1 - alpha) from how a and b differ against how the world itself changes there (b at
                                                       * p + d, a at p - d); only that share moves: the plain blend plus it times the world's warp minus the world's
                                                       * blend. Opaque: the plain blend; no layer: the warp */
    "  vec3 wa = texture2D(texB, uv + d).rgb / kg, wb = kg * texture2D(texA, uv - d).rgb, dn = wa - wb;\n"
    "  float q = dot(dn, dn); if (q < LQ) return mix(A, B, t);\n"
    "  return mix(A, B, t) + clamp(dot(A - B, dn) / q, 0.0, 1.0) * (wt - mix(wa, wb, t)); }\n"
    "void main() {\n"
    "  if (texture2D(gk, vec2(0.5)).b > 0.5) { gl_FragColor = vec4(texture2D(texB, uv).rgb, 1.0); return; }\n"  /* a cut has no middle: b whole, as ZeroFG */
    "  kg = 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy);\n"
    "  vec2 tc = uv * msz - 0.5, c = floor(tc), f = tc - c;\n"  /* the four field texels round the pixel */
    "  vec2 v00 = at(c), v10 = at(c + vec2(1.0, 0.0)), v01 = at(c + vec2(0.0, 1.0)), v11 = at(c + vec2(1.0));\n"
    "  vec2 d = mix(mix(v00, v10, f.x), mix(v01, v11, f.x), f.y);\n"
    "  vec2 lo = min(min(v00, v10), min(v01, v11)), hi = max(max(v00, v10), max(v01, v11));\n"
    "  bool blk = al > 0.5 && max((hi.x - lo.x) / opx.x, (hi.y - lo.y) / opx.y) > 1.0;\n"
    "  if (!blk && max(hi.x - lo.x, hi.y - lo.y) > 2.0 / msz.x) {\n"  /* an edge between motions (a character over a moving world): not a blend of them, the one that fits */
    "    float m = miss2(v00), k; d = v00;\n"
    "    k = miss2(v10); if (k < m) { m = k; d = v10; }\n"
    "    k = miss2(v01); if (k < m) { m = k; d = v01; }\n"
    "    k = miss2(v11); if (k < m) { m = k; d = v11; }\n"
    "  }\n"
    "  vec2 n = (0.5 * abs(d) / opx + EM) * msz * opx, ci = clamp(tc, n, msz - 1.0 - n);\n"  /* the field's match there reached off the picture (border texels: */
    "  if (ci != tc && dot(d, d) > 0.0) d = fat((ci + 0.5) / msz) + glob() - globat((ci + 0.5) / msz);\n"  /* corrupt): the vector inside plus the camera model's change (zoom, roll); a zero vector (a HUD) stays */
    "  if (dot(d, d) > 0.0) { vec2 g = glob(); d = mix(g, d, smoothstep(0.75 - 0.5 * al, 1.5 - 0.75 * al, length((d - g) / opx))); }\n"  /* within a pixel or so of the camera's model: the model (the field's noise off; FS_LK's field has less) */
    "  vec3 a, b;\n"
    "  if (blk) {\n"  /* alone, the four vectors differ by over a pixel: a pixel's own miss often cannot tell which one is right, and the choice changed from pixel to pixel. The
                    * pictures of all four and a little of the camera's, each by its distance and its miss, which the same two samples give (overlapped blocks): a clear miss
                    * leaves next to nothing of a wrong one. d, for the mask and the fallbacks: the one that counts most */
    "    float s = 1.0 - t, sw = 0.0, bw = 0.0; a = vec3(0.0); b = a;\n"
    "    for (int i = 0; i < 5; i++) { float q = i == 4 ? 0.1 : (i == 0 || i == 2 ? 1.0 - f.x : f.x) * (i < 2 ? 1.0 - f.y : f.y) + 0.1; vec2 v = i == 0 ? v00 : i == 1 ? v10 : i == 2 ? v01 : i == 3 ? v11 : glob();\n"
    "      vec3 A = texture2D(texA, uv - t * v).rgb, B = texture2D(texB, uv + s * v).rgb, e = abs(B - kg * A);\n"
    "      q *= exp(-40.0 * max(e.r, max(e.g, e.b))); a += q * A; b += q * B; sw += q; if (q > bw) { bw = q; d = v; } }\n"
    "    a /= sw; b /= sw;\n"
    "  } else { a = ca(uv - t * d); b = cb(uv + (1.0 - t) * d); }\n"
    "  vec3 w = mix(a, b, t);\n"
    "  float dw = dot(abs(b - kg * a), vec3(0.299, 0.587, 0.114));\n"
    "  float sa = texture2D(sm, uv - t * d).r, sb = texture2D(sm, uv + (1.0 - t) * d).r, hide = 0.0;\n"  /* a sample on static content (a HUD) the moving world passes under */
    "  if (sa > SS && sb > SS && dot(d, d) > 0.0) hide = 1.0;\n"  /* both: the plain blend of the pixel itself (no copy of the HUD) */
    "  else if (sa > SS || sb > SS) { w = sa > SS ? b : a; a = w; b = w; dw = 0.0; }\n"  /* one: the other sample alone */
    "  float oa = clamp(out1(uv - t * d), 0.0, 1.0), ob = clamp(out1(uv + (1.0 - t) * d), 0.0, 1.0);\n"  /* a sample off the picture (the clamped edge, not the content: an edge */
    "  if (oa + ob > 0.0) { vec3 s = (ob > oa ? a : b / kg) * mix(1.0, kg, t); float k = abs(ob - oa); w = mix(w, s, k); a = mix(a, s, k); b = mix(b, s, k); dw *= 1.0 - k; }\n"  /* entering or leaving view): the other sample alone, at the brightness of t */
    "  if (dw >= 0.15) {\n"  /* a miss: the vectors 4 field texels away (the background beside an object, the object beside it) and the camera's, each by its own miss;
                           * taken only where that is clearly lower (a ratio, not only a margin: at small misses a smooth field's neighbour or the global model's
                           * approximation of a zoom / roll would win by chance, pixel by pixel; the global model x2: it is near exact where the field is wrong) */
    "    const float R = 4.0; vec2 h[4]; h[0] = at(c + vec2(-R, 0.0)); h[1] = at(c + vec2(R + 1.0, 0.0)); h[2] = at(c + vec2(0.0, -R)); h[3] = at(c + vec2(0.0, R + 1.0));\n"
    "    vec2 bd = d; float bc = dw;\n"
    "    for (int i = 0; i < 4; i++) { float k = miss2(h[i]) * 1.5 + 0.02; if (k < bc) { bc = k; bd = h[i]; } }\n"
    "    { vec2 g = glob(); float k = miss2(g) * 2.0 + 0.01; if (k < bc) { bc = k; bd = g; } }\n"
    "    if (bd != d) { d = bd; a = texture2D(texA, uv - t * d).rgb; b = texture2D(texB, uv + (1.0 - t) * d).rgb; w = mix(a, b, t); dw = dot(abs(b - kg * a), vec3(0.299, 0.587, 0.114)); }\n"
    "    if (dw >= 0.15) {\n"  /* still a miss: a small object (a spark, a particle) the field does not carry, in one sample only, where the surround 5 pixels away matches */
    "      vec2 pa = uv - t * d, pb = uv + (1.0 - t) * d; float sa = 1.0, sb = 1.0, nb = 0.0;\n"
    "      for (int i = 0; i < 4; i++) { vec2 o = (i < 2 ? vec2(i == 0 ? 5.0 : -5.0, 0.0) : vec2(0.0, i == 2 ? 5.0 : -5.0)) * opx;\n"
    "        vec3 ao = texture2D(texA, pa + o).rgb, bo = texture2D(texB, pb + o).rgb; nb = max(nb, lum(abs(bo - kg * ao))); sa = min(sa, lum(abs(bo - kg * a))); sb = min(sb, lum(abs(b - kg * ao))); }\n"
    "      if (nb < 0.06) { w = sa < sb ? a * mix(1.0, kg, t) : b * mix(1.0 / kg, 1.0, t); a = w; b = w; dw = 0.0; }\n"  /* the sample that looks like the other frame's surround: the object is gone from here (not a smeared copy) */
    "    }\n"
    "    if (dw >= 0.15) {\n"  /* still a miss, on an occlusion (FS_OCC, at mid-time positions): its vector and the side that sees it, looked up where the content */
    "      vec2 cq = floor(uv * msz); vec4 e = texture2D(oc, (cq + 0.5) / msz); float s = floor(mod(e.y * 255.0 + 0.5, 4.0));\n"  /* sits at mid-time (it moves (0.5 - t) v) */
    "      vec2 v = s > 0.5 ? vec2(dec(e.xy), dec(e.zw)) : d; vec4 e2 = texture2D(oc, (floor((uv + (0.5 - t) * v) * msz) + 0.5) / msz); float s2 = floor(mod(e2.y * 255.0 + 0.5, 4.0));\n"
    "      if (s2 > 0.5) { e = e2; s = s2; }\n"
    "      if (s > 0.5) { d = vec2(dec(e.xy), dec(e.zw)); w = (s < 1.5 ? texture2D(texA, uv - t * d).rgb : texture2D(texB, uv + (1.0 - t) * d).rgb / kg) * mix(1.0, kg, t); a = w; b = w; dw = 0.0; } }\n"
    "  }\n"
    "  if (dot(d, d) == 0.0) { gl_FragColor = vec4(w, 1.0); return; }\n"  /* no motion: the same reads */
    "  float r = 0.0; if (near()) { vec2 q = 0.5 * opx; r = max(max(texture2D(sm, uv + q).r, texture2D(sm, uv - q).r), max(texture2D(sm, uv + vec2(q.x, -q.y)).r, texture2D(sm, uv + vec2(-q.x, q.y)).r)); r = max(r, texture2D(sm, uv).r); }\n"
    "  float st = max(smoothstep(0.1, 0.5, r), hide);\n"  /* static here or 1 pixel round (each diagonal tap covers 2 x 2, a 1-pixel
                                                                                           * stroke reads a quarter in it: the pixel's own tap too): the layer, also on a HUD's anti-aliased edge */
    "  if (st == 0.0 && dw < 0.1) { gl_FragColor = vec4(w, 1.0); return; }\n"  /* below 0.1 every fallback weight below is 0: no fallback reads (most pixels) */
    "  vec3 a0 = texture2D(texA, uv).rgb, b0 = texture2D(texB, uv).rgb;\n"
    "  float d0 = dot(abs(b0 - kg * a0), vec3(0.299, 0.587, 0.114));\n"
    "  vec3 l0 = st > 0.0 ? layer(kg * a0, b0, w, d) : w;\n"
    "  if (dw < 0.01) { gl_FragColor = vec4(mix(w, l0, st), 1.0); return; }\n"
    "  vec3 p = mix(mix(a0, b0, mix(t, step(0.5, t), ag * smoothstep(LO, HI, d0))), l0, st);\n"  /* the fallback: FS_MIX's blend with the snap; static: the layer */
    "  vec2 pb = uv + (1.0 - t) * d; vec3 ka = kg * a, b1 = texture2D(texB, pb + vec2(opx.x, 0.0)).rgb, b2 = texture2D(texB, pb - vec2(opx.x, 0.0)).rgb, b3 = texture2D(texB, pb + vec2(0.0, opx.y)).rgb, b4 = texture2D(texB, pb - vec2(0.0, opx.y)).rgb;\n"
    "  vec3 bn = min(min(b, b1), min(min(b2, b3), b4)), bx = max(max(b, b1), max(max(b2, b3), b4)); float ex = lum(max(max(bn - ka, ka - bx), 0.0));\n"
    "  vec3 o = mix(w, t < 0.5 ? a : b, smoothstep(0.15, 0.4, ex));\n"  /* a miss: toward the nearer frame, warped (sharp, no ghost), by the part of the miss
                           * a shift of a pixel does not explain (ex: a outside the range of b and its 4 neighbours; a fine pattern's phase miss, where the blend is right, is inside) */
    "  float still = max(smoothstep(0.1, 0.4, dw - d0), st);\n"
    "  gl_FragColor = vec4(mix(o, p, still), 1.0);\n"  /* standing still explains it clearly better, or it is static content the motion does not carry: the plain blend */  /* standing still explains it clearly better, or exactly (a HUD over a moving world): the plain blend */
    "}\n";

#endif
