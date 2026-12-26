/* The GLSL ES 1.00 sources of the small-object pass (apklayer patch): included by sharpen_obj.c alone, which describes the algorithm. */
#pragma once
#include "sharpen_flow_enc.h"  /* ENC, GLOB */
#define TR "0.1"  /* a 1/4-level texel the motion field does not carry over: how far outside the other picture's range (Y + 2 Cb + 2 Cr) */
#define GAINK "float gain() { return 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy); }\n"

#define TURN "vec2 tw(vec2 q, float a) { float c = cos(a), s = sin(a); return vec2(c * q.x - s * q.y, s * q.x + c * q.y); }\n"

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
/* the main direction of weighted points from their second moments, times its variance, and the variance across */
#define MOM \
    "vec3 mom(vec3 m, float w, vec2 c) { m = m / w - vec3(c * c, c.x * c.y); float h = 0.5 * (m.x - m.y), rt = sqrt(h * h + m.z * m.z), l1 = 0.5 * (m.x + m.y) + rt; vec2 a = abs(m.z) > 1e-4 ? normalize(vec2(l1 - m.y, m.z)) : m.x > m.y ? vec2(1.0, 0.0) : vec2(0.0, 1.0);\n" \
    "  return vec3(a * l1, l1 - 2.0 * rt); }\n"
/* the match of a's 5 x 5 texels round p (AL, AH, RW: read once) with b's round p + d, weighted by how unexplained the texel is in a, or (at 0.3: that may be the
 * background) in b: the explained part (the weights' squares) in the result, the misses in str. A miss is how far b's texel is outside what a has a quarter texel round
 * its own: something about a texel wide seldom moves by whole texels */
#define OCOST \
    MOM \
    "const vec3 CW = vec3(1.0, 2.0, 2.0); vec3 AL[25]; vec3 AH[25]; float RW[25]; float str;\n" \
    "void ext(int i, vec2 p) { vec3 c = texture2D(la, p).rgb; c = vec3(c.x * kg, (c.yz - 0.5) * kg + 0.5); AL[i] = min(AL[i], c); AH[i] = max(AH[i], c); }\n" \
    "void win() { vec2 h = 0.25 * lpx; for (int i = 0; i < 25; i += 2) { vec2 p = uv + vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * lpx; AL[i] = vec3(9.0); AH[i] = vec3(-9.0);\n" \
    "    ext(i, p); ext(i, p + vec2(h.x, 0.0)); ext(i, p - vec2(h.x, 0.0)); ext(i, p + vec2(0.0, h.y)); ext(i, p - vec2(0.0, h.y)); RW[i] = texture2D(rs, p).b; } }\n" \
    "vec2 ROT = vec2(1.0, 0.0); float tap(int i, vec2 d) { vec2 o = vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)); vec4 b = texture2D(lb, uv + vec2(ROT.x * o.x - ROT.y * o.y, ROT.y * o.x + ROT.x * o.y) * lpx + d); float q = min(max(RW[i], 0.3 * b.a), 0.4);\n" \
    "    str += q * min(dot(max(max(AL[i] - b.rgb, b.rgb - AH[i]), 0.0), CW), 0.4); return q * q; }\n" \
    "vec3 line() { float sw = 1e-4; vec2 c = vec2(0.0); vec3 m = vec3(0.0); for (int i = 0; i < 25; i += 2) { vec2 p = vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)); float w = RW[i] * RW[i]; sw += w; c += w * p; m += w * vec3(p * p, p.x * p.y); }\n" \
    "  return mom(m, sw, c / sw); }\n" \
    "float ocost(vec2 d) { float w = 0.0; str = 0.0; for (int i = 0; i < 25; i += 2) w += tap(i, d); return w; }\n"

/* a's frame (of equal matches the nearest: a blade or a wire matches all along itself), one cell of 16 x 16 pixels as 12 x 12 fragments, each for 4 x 4 texels of b (fewer and larger ones are one long chain of reads each, and that is what takes
 * the time). The best vector from the cell's point, in texels (red, green), and how much it explains (blue, alpha) */
static const char *FS_OSEARCH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D gk; uniform vec2 lpx; vec2 uv; float kg;\n"
    ENC GAINK OCOST PICK
    "void main() { gl_FragColor = vec4(0.0); vec2 f = floor(gl_FragCoord.xy), g = floor(f / 12.0), k = g + f - g * 12.0 - 6.0; uv = pick(g);\n"
    "  if (pk.y < 0.8 || texture2D(pt, (k + 0.5) * cpx).b < " TR ") return;\n"
    "  k *= 4.0; kg = gain(); win(); vec2 best = vec2(0.0); float bc = 0.0; vec3 ln = line(); float far = length(ln.xy) > 1.5 && ln.z < 0.35 * length(ln.xy) ? 0.02 : 0.01;\n"
    "  for (int j = 0; j < 4; j++) { vec2 q = k + 2.0 * vec2(mod(float(j), 2.0), floor(float(j) * 0.5)) + 1.0; if (texture2D(rd, q * lpx).a < " TR ") continue;\n"
    "    for (int i = 0; i < 4; i++) { vec2 p = q + vec2(mod(float(i), 2.0), floor(float(i) * 0.5)) - 1.0, d = p * lpx - uv; str = 0.0; float c = tap(12, d); if (str > 0.6 * c) continue;\n"
    "      c += tap(6, d) + tap(18, d); if (str > 0.7 * c) continue; c += tap(8, d) + tap(16, d); if (str > 0.6 * c) continue; c += tap(2, d) + tap(10, d) + tap(14, d) + tap(22, d);\n"
    "      if (str > 0.5 * c) continue; vec2 l = d / lpx; c = (2.0 * str - c) * (1.0 - far * length(l)); if (c < bc) { bc = c; best = l; } } }\n"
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
 * vectors differ from cell to cell: 2 texels for the 8 cells round it, 3 for the 4 beyond, half as much again on a line, whose window is tried turned by 0.3 either way too */
static const char *FS_OVOTE =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D ob; uniform sampler2D gk; uniform vec2 lpx; uniform vec2 px; vec2 uv; float kg;\n"
    ENC GAINK OCOST PICK
    "vec2 at(vec2 o) { vec4 e = texture2D(ob, (gl_FragCoord.xy + o) * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { gl_FragColor = vec4(enc(0.0), enc(0.0)); uv = pick(floor(gl_FragCoord.xy)); if (pk.y == 0.0) return;\n"
    "  vec2 v[13]; float any = 0.0; for (int i = 0; i < 13; i++) { v[i] = at(i < 9 ? vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) : i == 9 ? vec2(-2.0, 0.0) : i == 10 ? vec2(2.0, 0.0) : i == 11 ? vec2(0.0, -2.0) : vec2(0.0, 2.0)) / lpx; if (dot(v[i], v[i]) > 0.09) any += 1.0; }\n"
    "  if (any < 0.5) return; kg = gain(); win(); vec2 best = vec2(0.0), al = best; float bc = 0.0;\n"
    "  float wide = 1.0; vec3 l = line(); float l1 = length(l.xy); if (l1 > 0.5 && l.z < 0.35 * l1) { al = l.xy / l1; wide = 2.25; }\n"
    "  for (int i = 0; i < 13; i++) { if (dot(v[i], v[i]) < 0.09) continue; bool sn = false; float n = 0.0;\n"
    "    for (int j = 0; j < 13; j++) { vec2 q = v[i] - v[j]; if (j < i && dot(q, q) < 0.01) sn = true; q -= al * dot(al, q); if (dot(q, q) < (i < 9 && j < 9 || i == 4 || j == 4 ? 4.0 : 9.0) * wide) n += 1.0; } if (sn || n < 0.45 * any) continue;\n"
    "    vec2 d = v[i] * lpx; if (texture2D(rd, uv + d).a < " TR ") continue;\n"
    "    for (int k = 0; k < 3; k++) { if (k > 0 && wide == 1.0) continue; ROT = k == 0 ? vec2(1.0, 0.0) : vec2(0.955, k == 1 ? 0.296 : -0.296); float c = ocost(d); if (str > (n > 1.5 ? 0.5 : 0.3) * c) continue; c = (2.0 * str - c) * (1.0 + 0.03 * min(n, 12.0)); if (c < bc) { bc = c; best = d; } } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the vector fitted to a pixel on the full-resolution pictures (with a turn where it does not match without), and dropped unless it carries what the camera does not (0.25 dropped thin things, which cover little of the 13 points);
 * in a badly predicted background also where a has little contrast: walls and skies match anywhere */
#define FITC(TURN) \
    "#extension GL_OES_EGL_image_external : require\n" \
    "precision highp float;\n" \
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D ob; uniform sampler2D gk; uniform sampler2D gmv; uniform vec2 opx; uniform vec2 lpx; uniform vec2 px; vec2 uv; float kg; vec3 AW[13]; float RW[13]; vec2 gg;\n" \
    ENC GLOB GAINK PICK \
    "vec2 of(int i) { i *= 2; return vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * 3.0 * opx; }\n" \
    "float df(vec3 a, vec3 b) { return min(dot(abs(a - b), vec3(1.0)), 0.8); }\n" \
    TURN \
    "  return w < 0.025 ? 9.0 : s / w; }\n" \
    "void winf() { kg = gain(); gg = glob(); for (int i = 0; i < 13; i++) { AW[i] = kg * texture2D(texA, uv + of(i)).rgb; RW[i] = df(AW[i], texture2D(texB, uv + of(i) + gg).rgb); } }\n"
static const char *FS_OFIT =
    FITC(TURN "float A = 0.0; float fc(vec2 d) { float s = 0.0, w = 0.0; for (int i = 0; i < 13; i++) { vec2 p = uv + tw(of(i) / opx, A) * opx + d; vec3 B = texture2D(texB, p).rgb; float q = RW[i]; s += q * df(AW[i], B); w += q * q; }\n")
    "void main() { vec4 e = texture2D(ob, gl_FragCoord.xy * px); vec2 d = vec2(dec(e.xy), dec(e.zw)) / opx; if (dot(d, d) < 1.0) { gl_FragColor = vec4(enc(0.0), enc(0.0)); return; }\n"
    "  uv = pick(floor(gl_FragCoord.xy)); winf();\n"
    "  d = floor(d + 0.5); float bc = 9.0; vec2 d0 = d;\n"
    "  for (int k = 0; k < 5; k++) { if (bc <= 0.5) break; A = k == 0 ? 0.0 : k == 1 ? 0.2 : k == 2 ? -0.2 : k == 3 ? 0.4 : -0.4; d = d0; bc = fc(d * opx); for (int s = 0; s < 2; s++) { vec2 c0 = d; float st = s == 0 ? 2.0 : 1.0;\n"
    "    for (int i = 1; i < 9; i += 2) { vec2 v = c0 + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * st; float c = fc(v * opx); if (c < bc) { bc = c; d = v; } } } }\n"
    "  vec3 lo = AW[0], hi = lo; for (int i = 1; i < 13; i++) { lo = min(lo, AW[i]); hi = max(hi, AW[i]); }\n"
    "  if (bc > 0.5 || (pk.a > 0.5 && dot(hi - lo, vec3(1.0)) < 1.1)) d = vec2(0.0); d *= opx; gl_FragColor = vec4(enc(d.x), enc(d.y)); }\n";

/* a turning thing's vectors differ from cell to cell. Out comes the vector at the cell's middle (rot 0) or the angle of the turn (rot 1), fitted to the 5 x 5 cells round this one without
 * those that do not follow it, where the pictures agree. On a line (a blade) any place along it matches, so only the line through the cells in a and the one through where they are in b
 * count, and the cell goes to the nearest place; at a tip its own place along the line stays. Else a turn and a scale */
static const char *FS_OTURN =
    FITC(TURN MOM "float fc(vec2 d, float a) { float s = 0.0, w = 0.0; for (int i = 0; i < 13; i++) { vec2 p = uv + tw(of(i) / opx, a) * opx + d; vec3 B = texture2D(texB, p).rgb; float q = RW[i]; s += q * df(AW[i], B); w += q * q; }\n")
    "uniform float rot; uniform sampler2D od; vec2 A0 = vec2(0.0);\n"
    "void main() { vec2 g = floor(gl_FragCoord.xy), P[25], V[25]; float n = 0.0, W[25]; vec4 e = texture2D(ob, gl_FragCoord.xy * px), keep = rot > 0.5 ? vec4(enc(0.0), enc(0.0)) : e; gl_FragColor = keep;\n"
    "  if (rot > 0.5 && texture2D(od, gl_FragCoord.xy * px) == e) return; uv = pick(g); vec2 me = uv, v0 = vec2(dec(e.xy), dec(e.zw)) / opx; if (pk.y == 0.0 || dot(v0, v0) < 1.0) return;\n"
    "  for (int i = 0; i < 25; i++) { vec2 o = vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)); W[i] = 0.0; vec4 q = texture2D(ob, (g + o + 0.5) * px); V[i] = vec2(dec(q.xy), dec(q.zw)) / opx; if (dot(V[i], V[i]) < 1.0) continue;\n"
    "    P[i] = (pick(g + o) - me) / opx; W[i] = 1.0; n += 1.0; }\n"
    "  if (n < 3.0) return; vec2 d = vec2(0.0), mp, mq, ua, ub; float a = 9.0, ok = 0.0, w, lo, hi; vec3 A1, B1;\n"
    "  for (int j = 0; j < 4; j++) { w = 1e-4; mp = vec2(0.0); mq = mp; vec3 ma = vec3(0.0), mb = ma; vec2 na = j == 0 ? vec2(0.0) : vec2(-ua.y, ua.x), nb = j == 0 ? na : vec2(-ub.y, ub.x), p0 = A0;\n"
    "    for (int i = 0; i < 25; i++) if (W[i] > 0.0) { float f = W[i]; vec2 p = P[i], q = p + V[i] - dot(na, p - p0) * nb; w += f; mp += f * p; mq += f * q; ma += f * vec3(p * p, p.x * p.y); mb += f * vec3(q * q, q.x * q.y); }\n"
    "    mp /= w; mq /= w; A1 = mom(ma, w, mp); B1 = mom(mb, w, mq); ua = normalize(A1.xy); ub = normalize(B1.xy); if (dot(ua, ub) < 0.0) ub = -ub; A0 = mp; na = vec2(-ua.y, ua.x); nb = vec2(-ub.y, ub.x);\n"
    "    for (int i = 0; i < 25; i++) if (W[i] > 0.0) { float o = dot(na, P[i] - mp), r = dot(nb, P[i] + V[i] - mq) - o; W[i] = 1.0 / (1.0 + 0.25 * r * r + 0.02 * o * o); } }\n"
    "  if (w > 2.0 && length(A1.xy) > 100.0 && length(B1.xy) > 36.0 && A1.z < 0.1 * length(A1.xy) && B1.z < min(6.0, 0.1 * length(B1.xy))) {\n"
    "    ok = 0.05; a = atan(ua.x * ub.y - ua.y * ub.x, dot(ua, ub)); vec2 p = mp - ua * dot(ua, mp); d = mq + ub * dot(ub, p - mq) + tw(-p, a); lo = 0.0; hi = 0.0;\n"
    "    for (int i = 0; i < 25; i++) if (W[i] > 0.3) { float x = dot(ua, P[i]); lo = min(lo, x); hi = max(hi, x); } if (min(-lo, hi) < 8.0) d += ub * dot(ub, v0 - d); }\n"
    "  else { for (int i = 0; i < 25; i++) if (dot(V[i], V[i]) >= 1.0) { vec2 r = V[i] - v0; W[i] = length(r) > 0.6 * length(P[i]) + 3.0 ? 0.0 : 1.0; }\n"
    "  vec2 mv, c; float k = 0.0;\n"
    "  for (int j = 0; j < 3; j++) { float w = 1e-4, z = 1.0; mp = vec2(0.0); mv = mp; c = mp; for (int i = 0; i < 25; i++) if (W[i] > 0.0) { w += W[i]; mp += W[i] * P[i]; mv += W[i] * V[i]; } mp /= w; mv /= w;\n"
    "    for (int i = 0; i < 25; i++) if (W[i] > 0.0) { vec2 q = P[i] - mp, v = V[i] - mv; z += W[i] * dot(q, q); c += W[i] * vec2(dot(q, v), q.x * v.y - q.y * v.x); } c /= z; k = w;\n"
    "    for (int i = 0; i < 25; i++) if (W[i] > 0.0) { vec2 q = P[i] - mp, r = V[i] - mv - vec2(c.x * q.x - c.y * q.y, c.y * q.x + c.x * q.y); W[i] = 1.0 / (1.0 + dot(r, r) / 9.0); } }\n"
    "  a = atan(c.y, 1.0 + c.x); if (k < 2.0) return; vec2 q = -mp; d = mv + vec2(c.x * q.x - c.y * q.y, c.y * q.x + c.x * q.y); }\n"
    "  if (abs(a) < 0.03 || abs(a) > 0.9) return; vec2 q;\n"
    "  uv = me; winf(); if (fc(d * opx, a) > fc(v0 * opx, 0.0) + ok) return;\n"
    "  q = ((g + 0.5) * px - me) / opx; d += tw(q, a) - q; d *= opx; gl_FragColor = rot > 0.5 ? vec4(enc(a * 0.125), enc(0.0)) : vec4(enc(d.x), enc(d.y)); }\n";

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
/* A menu's four sides. FS_OEDGE, per column (rows 0 and 1: half the points each, read as their mean) and per row (rows 2 and 3) of the 1/4 level, but for the middle sixth: how much of 32 points along it has an edge there that the other frame
 * has not: of a window b brings (red), of one that a had (green). Along the picture's middle, which every large menu covers. FS_OBLK: the best of 16, and which (one long loop in
 * FS_OSIDE took 0.04 ms). FS_OSIDE: the best column left and right (x 0), the best row above and below (x 1), for the two
 * kinds (y): how much of it in 31sts, and where. FS_OSUM: the same places, how much of the whole side. RECT: a menu found, and where: together 0.85 of the four sides (menus 0.9 to 1, the turns and cuts of the test footage up to 0.77),
 * and not one of each kind: a panel that moves or grows, or another in its place, is not a new one */
#define SIDES "uniform sampler2D sd; vec4 S; vec4 side(float k) { vec4 u = floor(texture2D(sd, vec2(0.25, 0.25 + 0.5 * k)) * 255.0 + 0.5), v = floor(texture2D(sd, vec2(0.75, 0.25 + 0.5 * k)) * 255.0 + 0.5); vec4 h = vec4(u.x, v.x, u.z, v.z); S = floor(h / 8.0) / 31.0; return mod(h, 8.0) * 256.0 + vec4(u.y, v.y, u.w, v.w); }\n"
#define RECT SIDES \
    "uniform vec2 sz; vec4 R;\n" \
    "float sum(float k) { side(k); return min(min(S.x, S.y), min(S.z, S.w)) < 0.44 ? 0.0 : dot(S, vec4(0.25)); }\n" \
    "bool rect() { float a = sum(0.0), b = sum(1.0); if (max(a, b) < 0.85 || min(a, b) > 0.8) return false; R = (side(a > b ? 0.0 : 1.0) + 1.0) / sz.xyxy; return true; }\n"
#define EDGE "uniform sampler2D la; uniform sampler2D lb; uniform vec2 sz;\n" \
    "vec2 two(vec2 p) { return vec2(texture2D(la, p / sz).r, texture2D(lb, p / sz).r); }\n" \
    "vec2 edge(vec2 p, vec2 o) { p = floor(p) + 0.5; vec2 d = two(p + o) - two(p); return step(0.04, min(abs(d.yx), abs(d.y - d.x))) / 32.0; }\n"
static const char *FS_OEDGE =
    "precision highp float;\n" EDGE
    "void main() { gl_FragColor = vec4(0.0); vec2 c = floor(gl_FragCoord.xy), m = vec2(0.0); bool up = c.y < 1.5; float n = up ? sz.x : sz.y; if (c.x < 1.0 || c.x > n - 3.0 || abs(c.x + 1.0 - 0.5 * n) < 0.08 * n) return;\n"
    "  for (int i = 0; i < 16; i++) { float f = (2.0 * float(i) + mod(c.y, 2.0) + 0.5) / 32.0; m += 2.0 * (up ? edge(vec2(c.x, mix(0.38, 0.62, f) * sz.y), vec2(1.0, 0.0)) : edge(vec2(mix(0.36, 0.64, f) * sz.x, c.x), vec2(0.0, 1.0))); }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";
static const char *FS_OSUM =
    "precision highp float;\n" EDGE SIDES
    "void main() { vec2 c = floor(gl_FragCoord.xy); vec4 r = side(c.y); gl_FragColor = vec4(0.0); if (min(min(S.x, S.y), min(S.z, S.w)) < 0.4) return; vec2 m = vec2(0.0), a = r.xy + 3.0, b = r.zw - 2.0;\n"
    "  for (int i = 0; i < 32; i++) { vec2 p = mix(a, b, (float(i) + 0.5) / 32.0), u, v; if (c.x < 0.5) { u = edge(vec2(r.x, p.y), vec2(1.0, 0.0)); v = edge(vec2(r.z, p.y), vec2(1.0, 0.0)); } else { u = edge(vec2(p.x, r.y), vec2(0.0, 1.0)); v = edge(vec2(p.x, r.w), vec2(0.0, 1.0)); }\n"
    "    m += c.y < 0.5 ? vec2(u.x, v.x) : vec2(u.y, v.y); }\n"
    "  vec4 q = texture2D(sd, (c + 0.5) * 0.5), h = floor(q * 255.0 + 0.5); gl_FragColor = vec4((mod(h.x, 8.0) + 8.0 * floor(m.x * 31.0 + 0.5)) / 255.0, q.y, (mod(h.z, 8.0) + 8.0 * floor(m.y * 31.0 + 0.5)) / 255.0, q.w); }\n";
static const char *FS_OBLK =  /* of equal ones the outermost */
    "precision highp float;\n"
    "uniform sampler2D ed; uniform float ew; uniform vec2 sz;\n"
    "void main() { vec2 c = floor(gl_FragCoord.xy), m = vec2(0.0), at = m; float far = c.x * 16.0 > 0.5 * (c.y < 0.5 ? sz.x : sz.y) ? 0.001 : -0.001;\n"
    "  for (int i = 0; i < 16; i++) { float f = float(i); vec2 e = texture2D(ed, vec2((c.x * 16.0 + f + 0.5) * ew, 0.25 + 0.5 * c.y)).rg, q = e + far * f; if (e.x > 0.0 && q.x > m.x + far * at.x) { m.x = e.x; at.x = f; } if (e.y > 0.0 && q.y > m.y + far * at.y) { m.y = e.y; at.y = f; } }\n"
    "  gl_FragColor = vec4(m.x, at.x / 255.0, m.y, at.y / 255.0); }\n";
static const char *FS_OSIDE =
    "precision highp float;\n"
    "uniform sampler2D ed; uniform float ew; uniform vec2 sz;\n"
    "vec2 pack(vec2 m) { return vec2(floor(m.x * 31.0 + 0.5) * 8.0 + floor(m.y / 256.0), mod(m.y, 256.0)) / 255.0; }\n"
    "void main() { vec2 c = floor(gl_FragCoord.xy), a = vec2(0.0), b = a; float n = c.x < 0.5 ? sz.x : sz.y;\n"
    "  float l = ceil(n / 16.0) - 1.0; for (int i = 0; i < 64; i++) { float f = float(i); if (2.0 * f > l) break; vec4 e = floor(texture2D(ed, vec2((f + 0.5) * ew, 0.25 + 0.5 * c.x)) * 255.0 + 0.5), g = floor(texture2D(ed, vec2((l - f + 0.5) * ew, 0.25 + 0.5 * c.x)) * 255.0 + 0.5);\n"
    "    vec2 q = (c.y < 0.5 ? e.xy : e.zw) * vec2(1.0 / 255.0, 1.0) + vec2(0.0, f * 16.0), r = (c.y < 0.5 ? g.xy : g.zw) * vec2(1.0 / 255.0, 1.0) + vec2(0.0, (l - f) * 16.0); if (q.x > a.x && q.y < 0.5 * n) a = q; if (r.x > b.x && r.y > 0.5 * n) b = r; }\n"
    "  gl_FragColor = vec4(pack(a), pack(b)); }\n";

static const char *FS_OGRO =  /* the square back, a cell wider; or the menu */
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 px; varying vec2 uv;\n" RECT
    "void main() { if (rect()) { gl_FragColor = vec4(all(greaterThan(uv + 0.5 * px, R.xy)) && all(lessThan(uv - 0.5 * px, R.zw)) ? 1.0 : 0.0); return; } float m = 0.0; for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) { vec2 o = vec2(float(x), float(y)); m = max(m, texture2D(tex, uv + (2.0 * o - 0.5 * sign(o)) * px).r); } gl_FragColor = vec4(step(0.2, m)); }\n";

static const char *FS_ODIR =  /* 1 x 1: whether b is explained outside it: the pair is no cut but for the window (green; 0.2 to 0.4 beside a menu of 40 % of the picture) */
    "precision highp float;\n"
    "uniform sampler2D nw; uniform sampler2D rs;\n" RECT
    "void main() { if (rect()) { gl_FragColor = vec4(0.0, 1.0, 0.0, 1.0); return; } vec2 n = vec2(0.0); for (int y = 0; y < 18; y++) for (int x = 0; x < 32; x++) { vec2 p = (vec2(float(x), float(y)) + 0.5) / vec2(32.0, 18.0); if (texture2D(nw, p).r < 0.5) n += vec2(step(0.1, texture2D(rs, p).g), 1.0); }\n"
    "  gl_FragColor = vec4(0.0, n.x < 0.45 * n.y ? 1.0 : 0.0, 0.0, 1.0); }\n";

static const char *FS_OZONE =  /* 1/32: an object near (red), a new window (green) */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D nw; uniform sampler2D gk; uniform sampler2D dr; uniform vec2 spx; varying vec2 uv;\n"
    ENC
    "void main() { vec2 m = vec2(0.0); float cut = step(0.5, texture2D(gk, vec2(0.5)).b); if (cut > texture2D(dr, vec2(0.5)).g) { gl_FragColor = vec4(0.0); return; } for (int y = -5; y < 5; y++) for (int x = -5; x < 5; x++) { vec2 o = vec2(float(x), float(y)) + 0.5; vec4 e = texture2D(ob, uv + o * spx); if (abs(e.x + e.z - 1.0) + e.y + e.w > 0.0) { vec2 d = vec2(dec(e.xy), dec(e.zw)) / spx; if (dot(d, d) > 0.005) m.x = 1.0 - cut; } if (max(abs(o.x), abs(o.y)) < 2.0) m.y = max(m.y, texture2D(nw, uv + o * spx).r); }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";

static const char *FS_OAT =  /* 1/16: the vectors where their objects are at t (rot 0), or their turns (rot 1): the one nearest the cell, at the cell's middle */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D tn; uniform sampler2D zn; uniform vec2 px; uniform float t; uniform float rot; varying vec2 uv;\n"
    ENC TURN
    "void main() { vec4 z = vec4(enc(0.0), enc(0.0)); gl_FragColor = z; if (texture2D(zn, uv).r == 0.0) return; float bc = 1.0; vec2 bp, bo, bd;\n"
    "  for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 o = vec2(float(x), float(y)); if (max(abs(o.x), abs(o.y)) > 6.0 * t + 1.0) continue; vec4 e = texture2D(ob, uv + o * px); vec2 d = vec2(dec(e.xy), dec(e.zw)) / px; if (dot(d, d) < 0.005) continue;\n"
    "    vec2 p = o + t * d; float c = dot(p, p); if (c < bc) { bc = c; bp = p; bo = o; bd = d; gl_FragColor = e; } }\n"
    "  if (bc == 1.0) return; vec4 e = texture2D(tn, uv + bo * px); float a = dec(e.xy) * 8.0; if (rot > 0.5) gl_FragColor = e; else if (abs(a) > 0.01) { bd = (bd + tw(-bp, (1.0 - t) * a) - tw(-bp, -t * a)) * px; gl_FragColor = vec4(enc(bd.x), enc(bd.y)); } }\n";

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
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D at; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D cl; uniform sampler2D cv; uniform sampler2D gmv; uniform sampler2D gk; uniform sampler2D sm; uniform sampler2D zf; uniform sampler2D of; uniform sampler2D tn;\n"
    "uniform vec2 opx; uniform vec2 msz; uniform float t; varying vec2 uv; float kg;\n"
    ENC GLOB GAINK TURN
    "vec3 A(vec2 p) { return texture2D(texA, p).rgb; } vec3 B(vec2 p) { return texture2D(texB, p).rgb; }\n"
    "float df(vec2 pa, vec2 pb) { return dot(abs(kg * A(pa) - B(pb)), vec3(1.0 / 3.0)); }\n"
    "vec3 ca, cb;\n"
    "float pat(vec2 pa, vec2 pb) { vec2 o = 1.5 * opx, q = vec2(o.x, -o.y); ca = A(pa); cb = B(pb); return 0.2 * (dot(abs(kg * ca - cb), vec3(1.0 / 3.0)) + df(pa + o, pb + o) + df(pa - o, pb - o) + df(pa + q, pb + q) + df(pa - q, pb - q)); }\n"
    "void main() { vec4 w = texture2D(cl, uv); if (w == vec4(0.0)) discard; if (w.a > 0.5) { gl_FragColor = vec4(B(uv), 1.0); return; }\n"
    "  float s = texture2D(sm, uv).r; if (s > 0.7) discard;\n"  /* a HUD that stays */
    "  if (w.r > 0.0) { kg = gain(); vec2 c = floor(uv * msz), best = vec2(0.0), last = best; float bc = 0.2, e = dot(abs(texture2D(zf, uv).rgb - texture2D(of, uv).rgb), vec3(1.0 / 3.0)); bool in1 = false; vec3 col = vec3(0.0);\n"
    "    for (int i = 0; i < 5; i++) { vec2 o = i == 0 ? vec2(0.0) : i == 1 ? vec2(-1.0, 0.0) : i == 2 ? vec2(1.0, 0.0) : i == 3 ? vec2(0.0, -1.0) : vec2(0.0, 1.0);\n"
    "      vec4 v = texture2D(at, (c + o + 0.5) / msz); vec2 d = vec2(dec(v.xy), dec(v.zw)); if (dot(d / opx, d / opx) < 1.0 || d == last) continue; last = d;\n"
    "      vec2 pa = uv - t * d, pb = uv + (1.0 - t) * d, q = (uv - (c + o + 0.5) / msz) / opx; float a = dec(texture2D(tn, (c + o + 0.5) / msz).xy) * 8.0; if (abs(a) > 0.01) { pa += (tw(q, -t * a) - q) * opx; pb += (tw(q, (1.0 - t) * a) - q) * opx; } vec4 ra = texture2D(rd, pa), rb = texture2D(rd, pb);\n"
    "      if (min(ra.b, rb.a) < 0.06 || (e < 0.06 && min(ra.r, rb.g) < 0.06)) continue;\n"  /* only what the camera does not carry; what our field carries, where ZeroFG says otherwise */
    "      if (min(texture2D(rs, pa).r, texture2D(rs, pb).g) > " TR ") in1 = true; float m = pat(pa, pb); if (m < bc) { bc = m; best = d; col = mix(ca, cb, t); } }\n"
    "    if (best != vec2(0.0)) { gl_FragColor = vec4(col, 1.0); return; }\n"
    "    if (in1) discard; }\n"  /* inside an object, but no match: left alone */
    "  if (s > 0.2 || w.g + w.b == 0.0) discard;\n"
    "  vec2 g = glob(), pa = uv - t * g, pb = uv + (1.0 - t) * g; float ha = min(texture2D(rd, pa).r, texture2D(cv, pa).r), hb = min(texture2D(rd, pb).g, texture2D(cv, pb).g);\n"
    "  if (max(ha, hb) < 0.3 || min(ha, hb) > " TR " || (hb > ha && texture2D(rs, pa).r > " TR ")) discard;\n"
    "  gl_FragColor = vec4(ha > hb ? B(pb) : A(pa), 1.0); }\n";
