/* The GLSL ES 1.00 sources of the small-object pass (apklayer patch): included by sharpen_obj.c alone, which describes the algorithm. */
#pragma once
#include "sharpen_flow_enc.h"  /* ENC, GLOB */
#define TR "0.1"  /* a 1/4-level texel the motion field does not carry over: how far outside the other picture's range (Y + 2 Cb + 2 Cr) */
#define GAINK "float gain() { return 1.0 + 8.0 * dec(texture2D(gk, vec2(0.5)).xy); }\n"

static const char *FS_ORES =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D gk; uniform sampler2D pv; uniform vec2 px; varying vec2 uv;\n"
    ENC GLOB GAINK
    "const vec3 CW = vec3(1.0, 2.0, 2.0);\n"
    "vec3 kk(vec3 c, float k) { return vec3(c.x * k, (c.yz - 0.5) * k + 0.5); }\n"
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, p); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "float rng(sampler2D s, vec3 c, vec2 p) { vec3 a = texture2D(s, p).rgb, lo = a, hi = a; vec2 o = 0.5 * vec2(px.x, 0.0), q = 0.5 * vec2(0.0, px.y); if (dot(abs(a - c), CW) < 0.03) return 0.0;\n"
    "  a = texture2D(s, p + o).rgb; lo = min(lo, a); hi = max(hi, a); a = texture2D(s, p - o).rgb; lo = min(lo, a); hi = max(hi, a);\n"
    "  a = texture2D(s, p + q).rgb; lo = min(lo, a); hi = max(hi, a); a = texture2D(s, p - q).rgb; lo = min(lo, a); hi = max(hi, a);\n"
    "  return dot(max(max(lo - c, c - hi), 0.0), CW); }\n"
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
static const char *FS_OMAX =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 spx; varying vec2 uv;\n"
    "void main() { vec4 m = vec4(0.0); vec2 o = floor(gl_FragCoord.xy) * 8.0 + 1.0; for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) m = max(m, texture2D(tex, (o + 2.0 * vec2(float(x), float(y))) * spx)); gl_FragColor = m; }\n";
/* the match of a's 5 x 5 texels round p (AW, RW: read once) with b's round p + d, weighted by how unexplained the texel is in either: the explained part (the
 * weights' squares) in the result, the misses in str */
#define OCOST \
    "const vec3 CW = vec3(1.0, 2.0, 2.0); vec3 AW[25]; float RW[25]; float str;\n" \
    "void win(int n) { for (int i = 0; i < 25; i++) { if (n == 2 && i - (i / 2) * 2 == 1) continue; vec2 p = uv + vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * lpx; vec3 c = texture2D(la, p).rgb; AW[i] = vec3(c.x * kg, (c.yz - 0.5) * kg + 0.5); RW[i] = texture2D(rs, p).b; } }\n" \
    "float tap(int i, vec2 d) { vec4 b = texture2D(lb, uv + vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * lpx + d); float q = min(max(RW[i], b.a), 0.4);\n" \
    "    str += q * min(dot(abs(AW[i] - b.rgb), CW), 0.4); return q * q; }\n" \
    "float ocost(vec2 d) { float w = 0.0; str = 0.0; for (int i = 0; i < 25; i += 2) w += tap(i, d); return w; }\n"

/* a's frame, one cell of 16 x 16 pixels as 7 x 7 fragments, each for 8 x 8 texels of b (a single fragment for all of them took 1.1 ms: one long chain of reads).
 * From where a's 2 x 2 points in the cell are the most unexplained; the best vector, in texels (red, green), and how much it explains (blue, alpha) */
static const char *FS_OSEARCH =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D rm; uniform sampler2D gk; uniform vec2 rpx; uniform vec2 lpx; vec2 uv; float kg;\n"
    ENC GAINK OCOST
    "void main() { gl_FragColor = vec4(0.0); vec2 f = floor(gl_FragCoord.xy), g = floor(f / 7.0), c = g * 4.0 + 1.0; float rb = 0.0;\n"
    "  vec2 k = (floor(c / 8.0) + f - g * 7.0 - 3.0) * 8.0; if (texture2D(rm, (k / 8.0 + 0.5) * rpx).a < " TR ") return;\n"
    "  for (int i = 0; i < 4; i++) { vec2 p = (c + 2.0 * vec2(mod(float(i), 2.0), floor(float(i) * 0.5))) * lpx; float q = texture2D(rs, p).b; if (q > rb) { rb = q; uv = p; } }\n"
    "  if (rb == 0.0 || texture2D(rd, uv).r < " TR ") return; kg = gain(); win(2); vec2 best = vec2(0.0); float bc = 0.0;\n"
    "  for (int j = 0; j < 16; j++) { vec2 q = k + 2.0 * vec2(mod(float(j), 4.0), floor(float(j) * 0.25)) + 1.0; if (texture2D(rd, q * lpx).a < " TR ") continue;\n"
    "    for (int i = 0; i < 4; i++) { vec2 p = q + vec2(mod(float(i), 2.0), floor(float(i) * 0.5)) - 1.0, d = p * lpx - uv; str = 0.0; float c = tap(12, d); if (str > 0.6 * c) continue;\n"
    "      c += tap(6, d) + tap(18, d); if (str > 0.7 * c) continue; c += tap(8, d) + tap(16, d); if (str > 0.6 * c) continue; c += tap(2, d) + tap(10, d) + tap(14, d) + tap(22, d);\n"
    "      if (str > 0.5 * c) continue; vec2 l = d / lpx; c = (2.0 * str - c) * (1.0 - 0.005 * length(l)); if (c < bc) { bc = c; best = l; } } }\n"
    "  float u = min(-bc / 1.5, 1.0) * 255.0; if (bc < 0.0) gl_FragColor = vec4((best + 64.0) / 255.0, floor(u) / 255.0, fract(u)); }\n";
/* the best of the 49; the field's own vector where that carries the texel */
static const char *FS_OBEST =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D mv; uniform sampler2D gk; uniform vec2 spx; uniform vec2 lpx;\n"
    ENC GAINK
    "vec2 fat(vec2 p) { vec4 e = texture2D(mv, p); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { vec2 g = floor(gl_FragCoord.xy), c = g * 4.0 + 1.0, uv = vec2(0.0), d = vec2(0.0); float rb = 0.0;\n"
    "  for (int i = 0; i < 4; i++) { vec2 p = (c + 2.0 * vec2(mod(float(i), 2.0), floor(float(i) * 0.5))) * lpx; float q = texture2D(rs, p).b; if (q > rb) { rb = q; uv = p; } }\n"
    "  if (rb > 0.0) { vec4 r = texture2D(rd, uv); if (r.b >= " TR " && r.r < " TR ") { d = fat(uv); d = fat(uv + 0.5 * d); }\n"
    "    else if (r.r >= " TR ") { float bc = 0.0; for (int y = 0; y < 7; y++) for (int x = 0; x < 7; x++) { vec4 e = texture2D(tex, (g * 7.0 + vec2(float(x), float(y)) + 0.5) * spx); float u = e.b * 255.0 + e.a; if (u > bc) { bc = u; d = (floor(e.rg * 255.0 + 0.5) - 64.0) * lpx; } } } }\n"
    "  gl_FragColor = vec4(enc(d.x), enc(d.y)); }\n";

/* the neighbours' vectors tried too; only where most of those round it agree */
static const char *FS_OVOTE =
    "precision highp float;\n"
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D ob; uniform sampler2D gk; uniform vec2 lpx; uniform vec2 px; uniform float sp; varying vec2 uv; float kg;\n"
    ENC GAINK OCOST
    "vec2 at(vec2 o) { vec4 e = texture2D(ob, uv + o * px); return vec2(dec(e.xy), dec(e.zw)); }\n"
    "void main() { gl_FragColor = vec4(enc(0.0), enc(0.0)); if (texture2D(rd, uv).b < " TR ") return;\n"
    "  vec2 v[25]; float any = 0.0; for (int i = 0; i < 25; i++) { v[i] = at(vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * sp) / lpx; if (dot(v[i], v[i]) > 0.09) any += 1.0; }\n"
    "  if (any < 1.5) return; kg = gain(); win(2); vec2 best = vec2(0.0); float bc = 0.0;\n"
    "  for (int i = 0; i < 25; i++) { if (dot(v[i], v[i]) < 0.09) continue; bool sn = false; float n = 0.0;\n"
    "    for (int j = 0; j < 25; j++) { vec2 q = v[i] - v[j]; if (dot(q, q) < 2.6) { n += 1.0; if (j < i && dot(q, q) < 0.01) sn = true; } } if (sn || n < 2.0 || n < 0.6 * any) continue;\n"
    "    vec2 d = v[i] * lpx; if (texture2D(rd, uv + d).a < " TR ") continue;\n"
    "    float c = ocost(d); if (str > 0.5 * c) continue; c = (2.0 * str - c) * (1.0 + 0.03 * min(n, 12.0)); if (c < bc) { bc = c; best = d; } }\n"
    "  gl_FragColor = vec4(enc(best.x), enc(best.y)); }\n";

/* the vector fitted to a pixel on the full-resolution pictures, and dropped unless it carries what the camera does not */
static const char *FS_OFIT =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D ob; uniform sampler2D gk; uniform sampler2D gmv; uniform vec2 opx; varying vec2 uv; float kg; vec3 AW[13]; float RW[13]; vec2 gg;\n"
    ENC GLOB GAINK
    "vec2 of(int i) { i *= 2; return vec2(float(i - (i / 5) * 5 - 2), float(i / 5 - 2)) * 3.0 * opx; }\n"
    "float df(vec3 a, vec3 b) { return min(dot(abs(a - b), vec3(1.0)), 0.8); }\n"
    "float fc(vec2 d) { float s = 0.0, w = 0.0; for (int i = 0; i < 13; i++) { vec2 p = uv + of(i) + d; vec3 B = texture2D(texB, p).rgb; float q = max(RW[i], df(kg * texture2D(texA, p - gg).rgb, B)); s += q * df(AW[i], B); w += q * q; }\n"
    "  return w < 0.025 ? 9.0 : s / w; }\n"
    "void main() { vec4 e = texture2D(ob, uv); vec2 d = vec2(dec(e.xy), dec(e.zw)) / opx; if (dot(d, d) < 1.0) { gl_FragColor = vec4(enc(0.0), enc(0.0)); return; }\n"
    "  kg = gain(); gg = glob(); for (int i = 0; i < 13; i++) { AW[i] = kg * texture2D(texA, uv + of(i)).rgb; RW[i] = df(AW[i], texture2D(texB, uv + of(i) + gg).rgb); }\n"
    "  d = floor(d + 0.5); float bc = fc(d * opx);\n"
    "  for (int s = 0; s < 2; s++) { vec2 c0 = d; float st = s == 0 ? 2.0 : 1.0;\n"
    "    for (int i = 0; i < 9; i++) { if (i == 4) continue; vec2 v = c0 + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * st; float c = fc(v * opx); if (c < bc) { bc = c; d = v; } } }\n"
    "  if (bc > 0.25) d = vec2(0.0); d *= opx; gl_FragColor = vec4(enc(d.x), enc(d.y)); }\n";

/* the window b brings: a's frame has none of it, and that place was explained the pair before. Per 1/8 cell: such a cell (red), how much it differs (green) */
static const char *FS_ONEW =
    "precision highp float;\n"
    "uniform sampler2D rs; uniform sampler2D ob; uniform sampler2D pv; varying vec2 uv;\n"
    ENC
    "void main() { float r = texture2D(rs, uv).g; vec4 e = texture2D(ob, uv); vec2 d = vec2(dec(e.xy), dec(e.zw));\n"
    "  gl_FragColor = vec4(r > 0.03 && texture2D(pv, uv).g < 0.1 && dot(d, d) < 1e-7 ? 1.0 : 0.0, min(r, 1.0), 0.0, 1.0); }\n";
static const char *FS_OBOX =  /* the mean over 13 cells along ax; then (last) where nearly all are new and strong */
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 ax; uniform float last; varying vec2 uv;\n"
    "void main() { vec2 m = vec2(0.0); for (int i = -6; i <= 6; i++) m += texture2D(tex, uv + float(i) * ax).rg; m /= 13.0; gl_FragColor = last > 0.5 ? vec4(m.x > 0.9 && m.y > 0.2 ? 1.0 : 0.0) : vec4(m, 0.0, 1.0); }\n";
static const char *FS_OGRO =  /* the square back, a cell wider, along ax */
    "precision highp float;\n"
    "uniform sampler2D tex; uniform vec2 ax; varying vec2 uv;\n"
    "void main() { float m = 0.0; for (int i = -7; i <= 7; i++) m = max(m, texture2D(tex, uv + float(i) * ax).r); gl_FragColor = vec4(m); }\n";

static const char *FS_OZONE =  /* 1/32: an object near (red), a new window (green) */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D nw; uniform sampler2D gk; uniform vec2 spx; varying vec2 uv;\n"
    ENC
    "void main() { vec2 m = vec2(0.0); if (texture2D(gk, vec2(0.5)).b > 0.5) { gl_FragColor = vec4(0.0); return; } for (int y = -10; y < 10; y++) for (int x = -10; x < 10; x++) { vec2 o = vec2(float(x), float(y)) + 0.5; vec4 e = texture2D(ob, uv + o * spx); if (abs(e.x + e.z - 1.0) + e.y + e.w > 0.0) { vec2 d = vec2(dec(e.xy), dec(e.zw)) / spx; if (dot(d, d) > 0.02) m.x = 1.0; } if (max(abs(o.x), abs(o.y)) < 3.0) m.y = max(m.y, texture2D(nw, uv + o * spx).r); }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";

static const char *FS_OAT =  /* 1/8: the vectors where their objects are at t (red green blue alpha), the one nearest the cell */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D zn; uniform vec2 px; uniform float t; varying vec2 uv;\n"
    ENC
    "void main() { gl_FragColor = vec4(enc(0.0), enc(0.0)); if (texture2D(zn, uv).r == 0.0) return; float bc = 1.0;\n"
    "  for (int y = -12; y <= 12; y++) for (int x = -12; x <= 12; x++) { vec2 o = vec2(float(x), float(y)); if (max(abs(o.x), abs(o.y)) > 12.0 * t + 1.0) continue; vec4 e = texture2D(ob, uv + o * px); vec2 d = vec2(dec(e.xy), dec(e.zw)) / px; if (dot(d, d) < 0.02) continue;\n"
    "    vec2 p = o + t * d; float c = dot(p, p); if (c < bc) { bc = c; gl_FragColor = e; } } }\n";

static const char *FS_OCOV =  /* 1/8: the objects' places in a (red) and in b (green: the vectors at t = 1) */
    "precision highp float;\n"
    "uniform sampler2D ob; uniform sampler2D at; uniform sampler2D rd; uniform vec2 px; varying vec2 uv;\n"
    ENC
    "float on(vec4 e, vec2 p, float s) { vec2 d = vec2(dec(e.xy), dec(e.zw)); return dot(d / px, d / px) > 5.0 && min(texture2D(rd, p - s * d).r, texture2D(rd, p + (1.0 - s) * d).g) > " TR " ? 1.0 : 0.0; }\n"
    "void main() { vec2 m = vec2(0.0); for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 p = uv + vec2(float(x), float(y)) * px; m = max(m, vec2(on(texture2D(ob, p), p, 0.0), on(texture2D(at, p), p, 1.0))); }\n"
    "  gl_FragColor = vec4(m, 0.0, 1.0); }\n";

static const char *FS_OCLS =  /* 1/8, per picture: what FS_ODRAW has to look at here: an object (red), a sample on an object's place in a (green), in b (blue), a new window (alpha) */
    "precision highp float;\n"
    "uniform sampler2D at; uniform sampler2D cv; uniform sampler2D nw; uniform sampler2D zn; uniform sampler2D gmv; uniform vec2 px; uniform float t; varying vec2 uv;\n"
    ENC GLOB
    "void main() { if (dot(texture2D(zn, uv).rg, vec2(1.0)) == 0.0) { gl_FragColor = vec4(0.0); return; } float m = 0.0; vec2 g = glob();\n"
    "  for (int i = 0; i < 9; i++) { vec4 e = texture2D(at, uv + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * px); vec2 d = vec2(dec(e.xy), dec(e.zw)) / px; if (dot(d, d) > 0.02) m = 1.0; }\n"
    "  gl_FragColor = vec4(m, texture2D(cv, uv - t * g).r, texture2D(cv, uv + (1.0 - t) * g).g, texture2D(nw, uv).r); }\n";

/* the output size, over the hybrid's picture: an object where its vector carries it from a to b; beside it the frame that shows what it hides in the other */
static const char *FS_ODRAW =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D at; uniform sampler2D rs; uniform sampler2D rd; uniform sampler2D cl; uniform sampler2D cv; uniform sampler2D gmv; uniform sampler2D gk; uniform sampler2D sm; uniform sampler2D zf; uniform sampler2D of;\n"
    "uniform vec2 opx; uniform vec2 msz; uniform float t; varying vec2 uv; float kg;\n"
    ENC GLOB GAINK
    "vec3 A(vec2 p) { return texture2D(texA, p).rgb; } vec3 B(vec2 p) { return texture2D(texB, p).rgb; }\n"
    "float df(vec2 pa, vec2 pb) { return dot(abs(kg * A(pa) - B(pb)), vec3(1.0 / 3.0)); }\n"
    "float pat(vec2 pa, vec2 pb) { vec2 o = 1.5 * opx, q = vec2(o.x, -o.y); return 0.2 * (df(pa, pb) + df(pa + o, pb + o) + df(pa - o, pb - o) + df(pa + q, pb + q) + df(pa - q, pb - q)); }\n"
    "void main() { vec4 w = texture2D(cl, uv); if (w == vec4(0.0)) discard; if (w.a > 0.5) { gl_FragColor = vec4(B(uv), 1.0); return; }\n"
    "  float s = texture2D(sm, uv).r; if (s > 0.7) discard;\n"  /* a HUD that stays */
    "  if (w.r > 0.0) { kg = gain(); vec2 c = floor(uv * msz), best = vec2(0.0); float bc = 0.2, e = dot(abs(texture2D(zf, uv).rgb - texture2D(of, uv).rgb), vec3(1.0 / 3.0)); bool in1 = false;\n"
    "    for (int i = 0; i < 5; i++) { vec2 o = i == 0 ? vec2(0.0) : i == 1 ? vec2(-1.0, 0.0) : i == 2 ? vec2(1.0, 0.0) : i == 3 ? vec2(0.0, -1.0) : vec2(0.0, 1.0);\n"
    "      vec4 v = texture2D(at, (c + o + 0.5) / msz); vec2 d = vec2(dec(v.xy), dec(v.zw)); if (dot(d / opx, d / opx) < 1.0 || d == best) continue;\n"
    "      vec2 pa = uv - t * d, pb = uv + (1.0 - t) * d; vec4 ra = texture2D(rd, pa), rb = texture2D(rd, pb);\n"
    "      if (min(ra.b, rb.a) < 0.06 || (e < 0.06 && min(ra.r, rb.g) < 0.06)) continue;\n"  /* only what the camera does not carry; what our field carries, where ZeroFG says otherwise */
    "      if (min(texture2D(rs, pa).r, texture2D(rs, pb).g) > " TR ") in1 = true; float m = pat(pa, pb); if (m < bc) { bc = m; best = d; } }\n"
    "    if (best != vec2(0.0)) { gl_FragColor = vec4(mix(A(uv - t * best), B(uv + (1.0 - t) * best), t), 1.0); return; }\n"
    "    if (in1) discard; }\n"  /* inside an object, but no match: left alone */
    "  if (s > 0.2 || w.g + w.b == 0.0) discard;\n"
    "  vec2 g = glob(), pa = uv - t * g, pb = uv + (1.0 - t) * g; float ha = min(texture2D(rd, pa).r, texture2D(cv, pa).r), hb = min(texture2D(rd, pb).g, texture2D(cv, pb).g);\n"
    "  if (max(ha, hb) < 0.3 || min(ha, hb) > " TR " || (hb > ha && texture2D(rs, pa).r > " TR ")) discard;\n"
    "  gl_FragColor = vec4(ha > hb ? B(pb) : A(pa), 1.0); }\n";
