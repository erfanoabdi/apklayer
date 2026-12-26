/* The GLSL ES 1.00 sources of the small-object pass (apklayer patch): included by sharpen_obj.c alone, which describes the algorithm. */
#pragma once
#include "sharpen_flow_enc.h"  /* ENC, GLOB */
#define TR "0.1"  /* a 1/4-level texel the motion field does not carry over: how far outside the other picture's range (Y + 2 Cb + 2 Cr) */
#define GAINK "float gain() { return 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy); }\n"

#define RNG /* how far c is outside what s has round p */ \
    "const vec3 CW = vec3(1.0, 2.0, 2.0);\n" \
    "vec3 kk(vec3 c, float k) { return vec3(c.x * k, (c.yz - 0.5) * k + 0.5); }\n" \
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, p); return vec2(dec(e.xy), dec(e.zw)); }\n" \
    "float rng(sampler2D s, vec3 c, vec2 p) { vec3 a = texture2D(s, p).rgb, lo = a, hi = a; vec2 o = 0.5 * vec2(px.x, 0.0), q = 0.5 * vec2(0.0, px.y); if (dot(abs(a - c), CW) < 0.03) return 0.0;\n" \
    "  a = texture2D(s, p + o).rgb; lo = min(lo, a); hi = max(hi, a); a = texture2D(s, p - o).rgb; lo = min(lo, a); hi = max(hi, a);\n" \
    "  a = texture2D(s, p + q).rgb; lo = min(lo, a); hi = max(hi, a); a = texture2D(s, p - q).rgb; lo = min(lo, a); hi = max(hi, a);\n" \
    "  return dot(max(max(lo - c, c - hi), 0.0), CW); }\n"

static const char *FS_ORES =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D gk; uniform sampler2D pv; uniform vec2 px; varying vec2 uv;\n"
    ENC GLOB GAINK
    RNG
    "void main() { float k = gain(); vec3 a = kk(texture2D(la, uv).rgb, k), b = texture2D(lb, uv).rgb; vec2 g = glob(), f = fat(uv); float ra, rb;\n"
    "  vec2 p = texture2D(pv, uv).ga; ra = min(p.y, min(rng(lb, a, uv), rng(lb, a, uv + g)));\n"
    "  vec3 bk = kk(b, 1.0 / k); rb = min(rng(la, bk, uv), rng(la, bk, uv - g));\n"
    "  gl_FragColor = vec4(min(p.x, min(ra, min(rng(lb, a, uv + f), rng(lb, a, uv + fat(uv + 0.5 * f))))), min(rb, min(rng(la, bk, uv - f), rng(la, bk, uv - fat(uv - 0.5 * f)))), ra, rb); }\n";
static const char *FS_ODIL =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 px; varying vec2 uv;\n"
    "void main() { vec4 m = vec4(0.0); for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) m = max(m, texture2D(tex, uv + vec2(float(x), float(y)) * px).rgba); gl_FragColor = m; }\n";
static const char *FS_OPACK =  /* b's texel, and how unexplained it is in the alpha: one read a tap for the matches */
    "precision highp float;\n"
    "uniform sampler2D lb; uniform sampler2D rs; varying vec2 uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(lb, uv).rgb, texture2D(rs, uv).a); }\n";
/* 1/16: the most unexplained of a's 2 x 2 points in the cell (red: which), what to do with it (green: 0 nothing, 0.5 the field carries it, 1 search), and whether b has
 * something unexplained here (blue), how unexplained that point is (alpha) */
static const char *FS_OPICK =
    "precision highp float;\n"
    "uniform sampler2D rs; uniform sampler2D rd; uniform vec2 lpx;\n"
    "void main() { vec2 c = floor(gl_FragCoord.xy) * 4.0 + 1.0, uv = vec2(0.0); float rb = 0.0, n = 0.0, m = 0.0;\n"
    "  for (int i = 0; i < 4; i++) { vec2 p = (c + 2.0 * vec2(mod(float(i), 2.0), floor(float(i) * 0.5))) * lpx; float q = texture2D(rs, p).b; m = max(m, texture2D(rd, p).a); if (q > rb) { rb = q; uv = p; n = float(i); } }\n"
    "  vec4 r = texture2D(rd, uv); gl_FragColor = vec4(n / 3.0, rb == 0.0 || r.b < " TR " ? 0.0 : r.r < " TR " ? 0.5 : 1.0, m, rb); }\n";
/* the same, nothing to do where more than 0.45 of the 160 pixels round the cell are unexplained at least half as much as it: a changing scene, not a small object (at 0.25
 * the damage numbers went too). What stands out from a background that is itself badly predicted stays, marked in the alpha */
static const char *FS_ODENS =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 px; varying vec2 uv;\n"
    "void main() { vec4 c = texture2D(tex, uv); if (c.y > 0.0) { float m = 0.0, n = 0.0; for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) {\n"
    "    vec4 q = texture2D(tex, uv + (2.0 * vec2(float(x), float(y)) + 0.5) * px); float u = min(2.0 * q.y, 1.0); n += u; if (q.a > 0.5 * c.a) m += u; }\n"
    "  if (m > 25.0 * 0.45) c.y = 0.0; c.a = n > 25.0 * 0.45 ? 1.0 : 0.0; } gl_FragColor = c; }\n";
/* a cell's point on the 1/4 level, by FS_OPICK; pk.y as there */
#define PICK "uniform sampler2D pt; uniform vec2 cpx; vec4 pk;\n" \
    "vec2 pick(vec2 g) { pk = texture2D(pt, (g + 0.5) * cpx); float i = floor(pk.x * 3.0 + 0.5); return (g * 4.0 + 1.0 + 2.0 * vec2(mod(i, 2.0), floor(i * 0.5))) * lpx; }\n"
/* the match of a's 5 x 5 texels round p (AL, AH, RW: read once) with b's round p + d, weighted by how unexplained the texel is in a, or (at 0.3: that may be the
 * background) in b: the explained part (the weights' squares) in the result, the misses in str. A miss is how far b's texel is outside what a has a quarter texel round
 * its own: something about a texel wide seldom moves by whole texels */
#define OCOST \
    "const vec3 CW = vec3(1.0, 2.0, 2.0); vec3 AL[25]; vec3 AH[25]; float RW[25]; float str;\n" \
    "void ext(int i, vec2 p) { vec3 c = texture2D(la, p).rgb; c = vec3(c.x * kg, (c.yz - 0.5) * kg + 0.5); AL[i] = min(AL[i], c); AH[i] = max(AH[i], c); }\n" \
    "void win() { vec2 h = 0.25 * lpx; for (int i = 0; i < 25; i += 2) { vec2 p = uv + vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * lpx; AL[i] = vec3(9.0); AH[i] = vec3(-9.0);\n" \
    "    ext(i, p); ext(i, p + vec2(h.x, 0.0)); ext(i, p - vec2(h.x, 0.0)); ext(i, p + vec2(0.0, h.y)); ext(i, p - vec2(0.0, h.y)); RW[i] = texture2D(rs, p).b; } }\n" \
    "float tap(int i, vec2 d) { vec4 b = texture2D(lb, uv + vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * lpx + d); float q = min(max(RW[i], 0.3 * b.a), 0.4);\n" \
    "    str += q * min(dot(max(max(AL[i] - b.rgb, b.rgb - AH[i]), 0.0), CW), 0.4); return q * q; }\n" \
    "float ocost(vec2 d) { float w = 0.0; str = 0.0; for (int i = 0; i < 25; i += 2) w += tap(i, d); return w; }\n"

/* a's frame (of equal matches the nearest: a blade or a wire matches all along itself), one cell of 16 x 16 pixels as 12 x 12 fragments, each for 4 x 4 texels of b (fewer and larger ones are one long chain of reads each, and that is what takes
 * the time). The best vector from the cell's point, in texels (red, green), and how much it explains (blue, alpha) */
static const char *FS_OSEARCH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D gk; uniform vec2 lpx; vec2 uv; float kg;\n"
    ENC GAINK OCOST PICK
    "void main() { gl_FragColor = vec4(0.0); vec2 f = floor(gl_FragCoord.xy), g = floor(f / 12.0), k = g + f - g * 12.0 - 6.0; uv = pick(g);\n"
    "  if (pk.y < 0.8 || texture2D(pt, (k + 0.5) * cpx).b < " TR ") return;\n"
    "  k *= 4.0; kg = gain(); win(); vec2 best = vec2(0.0); float bc = 0.0;\n"
    "  for (int j = 0; j < 4; j++) { vec2 q = k + 2.0 * vec2(mod(float(j), 2.0), floor(float(j) * 0.5)) + 1.0; if (texture2D(rd, q * lpx).a < " TR ") continue;\n"
    "    for (int i = 0; i < 4; i++) { vec2 p = q + vec2(mod(float(i), 2.0), floor(float(i) * 0.5)) - 1.0, d = p * lpx - uv; str = 0.0; float c = tap(12, d); if (str > 0.6 * c) continue;\n"
    "      c += tap(6, d) + tap(18, d); if (str > 0.7 * c) continue; c += tap(8, d) + tap(16, d); if (str > 0.6 * c) continue; c += tap(2, d) + tap(10, d) + tap(14, d) + tap(22, d);\n"
    "      if (str > 0.5 * c) continue; vec2 l = d / lpx; c = (2.0 * str - c) * (1.0 - 0.01 * length(l)); if (c < bc) { bc = c; best = l; } } }\n"
    "  float u = min(-bc / 1.5, 1.0) * 255.0; if (bc < 0.0) gl_FragColor = vec4((best + 64.0) / 255.0, floor(u) / 255.0, fract(u)); }\n";
/* the best of the 144; the field's own vector where that carries the texel */
static const char *FS_OBEST =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform sampler2D mv; uniform vec2 spx; uniform vec2 lpx;\n"
    ENC PICK
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, p); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { vec2 g = floor(gl_FragCoord.xy), uv = pick(g), d = vec2(0.0); float bc = 0.0;\n"
    "  if (pk.y > 0.8) { for (int y = 0; y < 12; y++) for (int x = 0; x < 12; x++) { vec4 e = texture2D(tex, (g * 12.0 + vec2(float(x), float(y)) + 0.5) * spx); float u = e.b * 255.0 + e.a; if (u > bc) { bc = u; d = (floor(e.rg * 255.0 + 0.5) - 64.0) * lpx; } } }\n"
    "  else if (pk.y > 0.2) { d = fat(uv); d = fat(uv + 0.5 * d); }\n"
    "  gl_FragColor = vec4(enc(d.x), enc(d.y)); }\n";

/* the neighbours' vectors tried too; only where about half of those round it agree, or a vector with no other near it matches very well (a shot is one cell). On a line (a
 * blade, a wire: the unexplained texels' second moments, l1 along it, l2 across) only the part across it is compared; along it any vector matches. A turning blade's
 * vectors differ from cell to cell: 2 texels for the 8 cells round it, 3 for the 4 beyond */
static const char *FS_OVOTE =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D ob; uniform sampler2D gk; uniform vec2 lpx; uniform vec2 px; vec2 uv; float kg;\n"
    ENC GAINK OCOST PICK
    "vec2 at(vec2 o) { vec4 e = texture2D(ob, (gl_FragCoord.xy + o) * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { gl_FragColor = vec4(enc(0.0), enc(0.0)); uv = pick(floor(gl_FragCoord.xy)); if (pk.y == 0.0) return;\n"
    "  vec2 v[13]; float any = 0.0; for (int i = 0; i < 13; i++) { v[i] = at(i < 9 ? vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) : i == 9 ? vec2(-2.0, 0.0) : i == 10 ? vec2(2.0, 0.0) : i == 11 ? vec2(0.0, -2.0) : vec2(0.0, 2.0)) / lpx; if (dot(v[i], v[i]) > 0.09) any += 1.0; }\n"
    "  if (any < 0.5) return; kg = gain(); win(); vec2 best = vec2(0.0), c1 = best, al = best; float bc = 0.0, sw = 1e-4; vec3 m = vec3(0.0);\n"
    "  for (int i = 0; i < 25; i += 2) { vec2 p = vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)); float w = RW[i] * RW[i]; sw += w; c1 += w * p; m += w * vec3(p * p, p.x * p.y); }\n"
    "  c1 /= sw; m = m / sw - vec3(c1 * c1, c1.x * c1.y); float h = 0.5 * (m.x - m.y), rt = sqrt(h * h + m.z * m.z), l1 = 0.5 * (m.x + m.y) + rt, l2 = l1 - 2.0 * rt;\n"
    "  if (l1 > 0.5 && l2 < 0.35 * l1) al = abs(m.z) > 1e-4 ? normalize(vec2(l1 - m.y, m.z)) : m.x > m.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0);\n"
    "  for (int i = 0; i < 13; i++) { if (dot(v[i], v[i]) < 0.09) continue; bool sn = false; float n = 0.0;\n"
    "    for (int j = 0; j < 13; j++) { vec2 q = v[i] - v[j]; if (j < i && dot(q, q) < 0.01) sn = true; q -= al * dot(al, q); if (dot(q, q) < (i < 9 && j < 9 || i == 4 || j == 4 ? 4.0 : 9.0)) n += 1.0; } if (sn || n < 0.45 * any) continue;\n"
    "    vec2 d = v[i] * lpx; if (texture2D(rd, uv + d).a < " TR ") continue;\n"
    "    float c = ocost(d); if (str > (n > 1.5 ? 0.5 : 0.3) * c) continue; c = (2.0 * str - c) * (1.0 + 0.03 * min(n, 12.0)); if (c < bc) { bc = c; best = d; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the vector fitted to a pixel on the full-resolution pictures, and dropped unless it carries what the camera does not (0.25 dropped thin things, which cover little of the 13 points);
 * in a badly predicted background also where a has little contrast: walls and skies match anywhere */
static const char *FS_OFIT =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D ob; uniform sampler2D gk; uniform sampler2D gmv; uniform vec2 opx; uniform vec2 lpx; uniform vec2 px; vec2 uv; float kg; vec3 AW[13]; float RW[13]; vec2 gg;\n"
    ENC GLOB GAINK PICK
    "vec2 of(int i) { i *= 2; return vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * 3.0 * opx; }\n"
    "float df(vec3 a, vec3 b) { return min(dot(abs(a - b), vec3(1.0)), 0.8); }\n"
    "float fc(vec2 d) { float s = 0.0, w = 0.0; for (int i = 0; i < 13; i++) { vec2 p = uv + of(i) + d; vec3 B = texture2D(texB, p).rgb; float q = RW[i]; s += q * df(AW[i], B); w += q * q; }\n"
    "  return w < 0.025 ? 9.0 : s / w; }\n"
    "void main() { vec4 e = texture2D(ob, gl_FragCoord.xy * px); vec2 d = vec2(dec(e.xy), dec(e.zw)) / opx; if (dot(d, d) < 1.0) { gl_FragColor = vec4(enc(0.0), enc(0.0)); return; }\n"
    "  uv = pick(floor(gl_FragCoord.xy)); kg = gain(); gg = glob(); for (int i = 0; i < 13; i++) { AW[i] = kg * texture2D(texA, uv + of(i)).rgb; RW[i] = df(AW[i], texture2D(texB, uv + of(i) + gg).rgb); }\n"
    "  d = floor(d + 0.5); float bc = fc(d * opx);\n"
    "  for (int s = 0; s < 2; s++) { vec2 c0 = d; float st = s == 0 ? 2.0 : 1.0;\n"
    "    for (int i = 1; i < 9; i += 2) { vec2 v = c0 + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * st; float c = fc(v * opx); if (c < bc) { bc = c; d = v; } } }\n"
    "  vec3 lo = AW[0], hi = lo; for (int i = 1; i < 13; i++) { lo = min(lo, AW[i]); hi = max(hi, AW[i]); }\n"
    "  if (bc > 0.5 || (pk.a > 0.5 && dot(hi - lo, vec3(1.0)) < 1.1)) d = vec2(0.0); d *= opx; gl_FragColor = vec4(enc(d.x), enc(d.y)); }\n";

/* the window b brings, or what one that a had uncovers: neither frame has it, and that place was explained the pair before. Per 1/16 cell, of its 2 x 2 points: how many are so (red), how much they
 * differ (green) */
static const char *FS_ONEW =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D gk; uniform sampler2D rs; uniform sampler2D ob; uniform sampler2D pv; uniform sampler2D lp; uniform vec2 px; varying vec2 uv;\n"
    ENC GLOB GAINK RNG
    "void main() { vec4 e = texture2D(ob, uv); vec2 d = vec2(dec(e.xy), dec(e.zw)), m = vec2(0.0), g = glob(); if (dot(d, d) > 1e-7) { gl_FragColor = vec4(0.0); return; } float k = gain();\n"
    "  for (int i = 0; i < 4; i++) { vec2 p = uv + (2.0 * vec2(mod(float(i), 2.0), floor(float(i) * 0.5)) - 1.0) * px, f = fat(p); vec3 a0 = texture2D(la, p).rgb, a = kk(a0, k);\n"
    "    float r = texture2D(rs, p).g; if (rng(lp, a0, p) == 0.0) r = max(r, min(min(rng(lb, a, p), rng(lb, a, p + g)), min(rng(lb, a, p + f), rng(lb, a, p + fat(p + 0.5 * f)))));\n"  /* what stood still in a and is gone counts too */
    "    m += vec2(r > 0.03 && texture2D(pv, p).g < 0.1 ? 0.25 : 0.0, 0.25 * r); }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";
static const char *FS_OBOX =  /* 7 x 7 cells round it nearly all new, and strong */
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 px; varying vec2 uv;\n"
    "void main() { vec2 m = vec2(0.0); for (int y = -3; y <= 3; y++) for (int x = -3; x <= 3; x++) m += texture2D(tex, uv + vec2(float(x), float(y)) * px).rg; m /= 49.0; gl_FragColor = vec4(m.x > 0.9 && m.y > 0.2 ? 1.0 : 0.0); }\n";
static const char *FS_OGRO =  /* the square back, a cell wider */
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 px; varying vec2 uv;\n"
    "void main() { float m = 0.0; for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) { vec2 o = vec2(float(x), float(y)); m = max(m, texture2D(tex, uv + (2.0 * o - 0.5 * sign(o)) * px).r); } gl_FragColor = vec4(step(0.2, m)); }\n";

static const char *FS_ODIR =  /* 1 x 1: whether b is explained outside it: the pair is no cut but for the window (green; 0.2 to 0.4 beside a menu of 40 % of the picture).
 * Or the window is over 0.7 of the picture: too little is left beside it to judge. A fast turn that ZeroFG still follows brings less (0.46 where this test decided) */
    "precision highp float;\n"
    "uniform sampler2D nw; uniform sampler2D rs;\n"
    "void main() { vec2 n = vec2(0.0); for (int y = 0; y < 18; y++) for (int x = 0; x < 32; x++) { vec2 p = (vec2(float(x), float(y)) + 0.5) / vec2(32.0, 18.0); if (texture2D(nw, p).r < 0.5) n += vec2(step(0.1, texture2D(rs, p).g), 1.0); }\n"
    "  gl_FragColor = vec4(0.0, n.x < 0.45 * n.y || n.y < 173.0 ? 1.0 : 0.0, 0.0, 1.0); }\n";

static const char *FS_OZONE =  /* 1/32: an object near (red), a new window (green) */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D nw; uniform sampler2D gk; uniform sampler2D dr; uniform vec2 spx; varying vec2 uv;\n"
    ENC
    "void main() { vec2 m = vec2(0.0); float cut = step(0.5, texture2D(gk, vec2(0.5)).b); if (cut > texture2D(dr, vec2(0.5)).g) { gl_FragColor = vec4(0.0); return; } for (int y = -5; y < 5; y++) for (int x = -5; x < 5; x++) { vec2 o = vec2(float(x), float(y)) + 0.5; vec4 e = texture2D(ob, uv + o * spx); if (abs(e.x + e.z - 1.0) + e.y + e.w > 0.0) { vec2 d = vec2(dec(e.xy), dec(e.zw)) / spx; if (dot(d, d) > 0.005) m.x = 1.0 - cut; } if (max(abs(o.x), abs(o.y)) < 2.0) m.y = max(m.y, texture2D(nw, uv + o * spx).r); }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";

static const char *FS_OAT =  /* 1/8: the vectors where their objects are at t (red green blue alpha), the one nearest the cell */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D zn; uniform vec2 px; uniform float t; varying vec2 uv;\n"
    ENC
    "void main() { gl_FragColor = vec4(enc(0.0), enc(0.0)); if (texture2D(zn, uv).r == 0.0) return; float bc = 1.0;\n"
    "  for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 o = vec2(float(x), float(y)); if (max(abs(o.x), abs(o.y)) > 6.0 * t + 1.0) continue; vec4 e = texture2D(ob, uv + o * px); vec2 d = vec2(dec(e.xy), dec(e.zw)) / px; if (dot(d, d) < 0.005) continue;\n"
    "    vec2 p = o + t * d; float c = dot(p, p); if (c < bc) { bc = c; gl_FragColor = e; } } }\n";

static const char *FS_OCOV =  /* 1/16: the objects' places in a (red) and in b (green), a cell wider */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D zn; uniform vec2 px; varying vec2 uv;\n"
    ENC
    "void main() { vec2 m = vec2(0.0); if (texture2D(zn, uv).r > 0.0) for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 o = vec2(float(x), float(y)); vec4 e = texture2D(ob, uv + o * px);\n"
    "    vec2 d = vec2(dec(e.xy), dec(e.zw)) / px, p = abs(o + d); if (dot(d, d) < 1.25) continue; if (dot(o, o) < 2.5) m.r = 1.0; if (max(p.x, p.y) < 1.5) m.g = 1.0; }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";

static const char *FS_OCLS =  /* 1/16, per picture: what FS_ODRAW has to look at here, tried at four points: an object (red), what one hides in b (green), in a (blue), a new window (alpha) */
    "precision highp float;\n"
    "uniform sampler2D at; uniform sampler2D cv; uniform sampler2D nw; uniform sampler2D zn; uniform sampler2D rd; uniform sampler2D gmv; uniform vec2 px; uniform float t; varying vec2 uv;\n"
    ENC GLOB
    "void main() { if (dot(texture2D(zn, uv).rg, vec2(1.0)) == 0.0) { gl_FragColor = vec4(0.0); return; } vec3 m = vec3(0.0); vec2 g = glob(), q[4];\n"
    "  q[0] = vec2(-0.25) * px; q[1] = -q[0]; q[2] = vec2(-0.25, 0.25) * px; q[3] = -q[2];\n"
    "  for (int i = 0; i < 5; i++) { vec2 o = i == 0 ? vec2(0.0) : i == 1 ? vec2(-1.0, 0.0) : i == 2 ? vec2(1.0, 0.0) : i == 3 ? vec2(0.0, -1.0) : vec2(0.0, 1.0);\n"
    "    vec4 e = texture2D(at, uv + o * px); vec2 d = vec2(dec(e.xy), dec(e.zw)); if (dot(d / px, d / px) < 0.005) continue;\n"
    "    for (int j = 0; j < 4; j++) { vec2 p = uv + q[j]; if (min(texture2D(rd, p - t * d).b, texture2D(rd, p + (1.0 - t) * d).a) > 0.03) m.r = 1.0; } }\n"
    "  for (int j = 0; j < 4; j++) { vec2 a = uv + q[j] - t * g, b = uv + q[j] + (1.0 - t) * g; m.g = max(m.g, min(texture2D(cv, a).r, texture2D(rd, a).r)); m.b = max(m.b, min(texture2D(cv, b).g, texture2D(rd, b).g)); }\n"
    "  gl_FragColor = vec4(m.r, m.g > 0.15 ? 1.0 : 0.0, m.b > 0.15 ? 1.0 : 0.0, texture2D(nw, uv).r); }\n";

/* the output size, over the hybrid's picture: an object where its vector carries it from a to b; beside it the frame that shows what it hides in the other */
static const char *FS_ODRAW =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D at; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D cl; uniform sampler2D cv; uniform sampler2D gmv; uniform sampler2D gk; uniform sampler2D sm; uniform sampler2D zf; uniform sampler2D of;\n"
    "uniform vec2 opx; uniform vec2 msz; uniform float t; varying vec2 uv; float kg;\n"
    ENC GLOB GAINK
    "vec3 A(vec2 p) { return texture2D(texA, p).rgb; } vec3 B(vec2 p) { return texture2D(texB, p).rgb; }\n"
    "float df(vec2 pa, vec2 pb) { return dot(abs(kg * A(pa) - B(pb)), vec3(1.0 / 3.0)); }\n"
    "vec3 ca, cb;\n"
    "float pat(vec2 pa, vec2 pb) { vec2 o = 1.5 * opx, q = vec2(o.x, -o.y); ca = A(pa); cb = B(pb); return 0.2 * (dot(abs(kg * ca - cb), vec3(1.0 / 3.0)) + df(pa + o, pb + o) + df(pa - o, pb - o) + df(pa + q, pb + q) + df(pa - q, pb - q)); }\n"
    "void main() { vec4 w = texture2D(cl, uv); if (w == vec4(0.0)) discard; if (w.a > 0.5) { gl_FragColor = vec4(B(uv), 1.0); return; }\n"
    "  float s = texture2D(sm, uv).r; if (s > 0.7) discard;\n"  /* a HUD that stays */
    "  if (w.r > 0.0) { kg = gain(); vec2 c = floor(uv * msz), best = vec2(0.0), last = best; float bc = 0.2, e = dot(abs(texture2D(zf, uv).rgb - texture2D(of, uv).rgb), vec3(1.0 / 3.0)); bool in1 = false; vec3 col = vec3(0.0);\n"
    "    for (int i = 0; i < 5; i++) { vec2 o = i == 0 ? vec2(0.0) : i == 1 ? vec2(-1.0, 0.0) : i == 2 ? vec2(1.0, 0.0) : i == 3 ? vec2(0.0, -1.0) : vec2(0.0, 1.0);\n"
    "      vec4 v = texture2D(at, (c + o + 0.5) / msz); vec2 d = vec2(dec(v.xy), dec(v.zw)); if (dot(d / opx, d / opx) < 1.0 || d == last) continue; last = d;\n"
    "      vec2 pa = uv - t * d, pb = uv + (1.0 - t) * d; vec4 ra = texture2D(rd, pa), rb = texture2D(rd, pb);\n"
    "      if (min(ra.b, rb.a) < 0.06 || (e < 0.06 && min(ra.r, rb.g) < 0.06)) continue;\n"  /* only what the camera does not carry; what our field carries, where ZeroFG says otherwise */
    "      if (min(texture2D(rs, pa).r, texture2D(rs, pb).g) > " TR ") in1 = true; float m = pat(pa, pb); if (m < bc) { bc = m; best = d; col = mix(ca, cb, t); } }\n"
    "    if (best != vec2(0.0)) { gl_FragColor = vec4(col, 1.0); return; }\n"
    "    if (in1) discard; }\n"  /* inside an object, but no match: left alone */
    "  if (s > 0.2 || w.g + w.b == 0.0) discard;\n"
    "  vec2 g = glob(), pa = uv - t * g, pb = uv + (1.0 - t) * g; float ha = min(texture2D(rd, pa).r, texture2D(cv, pa).r), hb = min(texture2D(rd, pb).g, texture2D(cv, pb).g);\n"
    "  if (max(ha, hb) < 0.3 || min(ha, hb) > " TR " || (hb > ha && texture2D(rs, pa).r > " TR ")) discard;\n"
    "  gl_FragColor = vec4(ha > hb ? B(pb) : A(pa), 1.0); }\n";
