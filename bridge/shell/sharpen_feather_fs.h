/* The GLSL ES 1.00 sources of the cheap motion engine (apklayer patch): included by sharpen_feather.c alone, which describes the algorithm and runs the passes. */
#ifndef SHARPEN_FEATHER_FS_H
#define SHARPEN_FEATHER_FS_H

#define HP "precision highp float;\n"
/* a vertex shader that finds something of the whole picture first (`whole`, the same at the three corners): a pass of its own, however small, costs a phone's GPU about a millisecond */
#define VSW(DECL, FIND) "attribute vec2 p; varying vec2 uv; varying vec4 whole;\n" DECL "void main() { uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0);\n" FIND "}\n"
#define LUM "float lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"

static const char *FS_LDOWN =  /* Y, Cb, Cr of a 4 x 4 pixel box (4 bilinear taps) */
    "#extension GL_OES_EGL_image_external : require\n"
    HP
    "uniform samplerExternalOES src; uniform vec2 px; varying vec2 uv;\n"
    "void main() { vec2 q = px * 0.25; vec3 c = 0.25 * (texture2D(src, uv - q).rgb + texture2D(src, uv + q).rgb + texture2D(src, uv + vec2(q.x, -q.y)).rgb + texture2D(src, uv + vec2(-q.x, q.y)).rgb);\n"
    "  float y = dot(c, vec3(0.299, 0.587, 0.114)); gl_FragColor = vec4(y, (c.b - y) * 0.564 + 0.5, (c.r - y) * 0.713 + 0.5, 1.0); }\n";
static const char *FS_LHALF =  /* the [1 3 3 1]/8 tent over 4 x 4 texels of the level above (4 bilinear taps) */
    HP
    "uniform sampler2D src; uniform vec2 px; varying vec2 uv;\n"
    "void main() { vec2 q = px * 0.375; gl_FragColor = 0.25 * (texture2D(src, uv - q) + texture2D(src, uv + q) + texture2D(src, uv + vec2(q.x, -q.y)) + texture2D(src, uv + vec2(-q.x, q.y))); }\n";

/* a 3 x 3 match at d, taps sp texels apart, symmetric (a at -d/2, b at +d/2): colour SAD, chroma x 2; a tap off the frame costs a constant */
#define LCOST(SP) \
    "uniform sampler2D la; uniform sampler2D lb; uniform vec2 px; varying vec2 uv; float kg;\n" \
    "float cost(vec2 d) { float s = 0.0; vec2 h = 0.5 * d;\n" \
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 p = uv + vec2(float(x), float(y)) * (" SP " * px); vec3 e = abs(texture2D(lb, p + h).rgb - texture2D(la, p - h).rgb * vec3(kg, 1.0, 1.0));\n" \
    "    vec2 o = abs(p - 0.5) + abs(h); s += max(o.x, o.y) > 0.5 ? 0.06 : e.r + 2.0 * (e.g + e.b); }\n" \
    "  return s / 9.0; }\n"

/* the whole picture's displacement (a fast turn of the camera, beyond the search below), once a pair: 46 x 24 displacements, each the mean difference at 8 x 4 points of the part
 * that both frames show; then the least of them. A step is one texel of 1/32, or more where that would not reach half the picture */
#define GLOB_D "vec2 st = max(lpx, vec2(1.0 / 40.0, 1.0 / 23.0)); "
static const char *VS_LTURN =  /* whole.x: the brightness gain from a to b (a flash, a fade): a * k is compared with b. 1 within 2 %. It goes along in the fields' alpha */
    VSW("uniform sampler2D la; uniform sampler2D lb;\n",
    "  float sa = 0.0, sb = 0.0;\n"
    "  for (int y = 0; y < 9; y++) for (int x = 0; x < 12; x++) { vec2 q = 0.04 + 0.92 * (vec2(float(x), float(y)) + 0.5) / vec2(12.0, 9.0); sa += texture2D(la, q).r; sb += texture2D(lb, q).r; }\n"
    "  float k = clamp(sb / max(sa, 0.01), 0.5, 1.5); whole = vec4(1.0 + sign(k - 1.0) * max(abs(k - 1.0) - 0.02, 0.0)); ");
static const char *FS_LTURN =
    HP
    "uniform sampler2D la; uniform sampler2D lb; uniform vec2 lpx; varying vec4 whole;\n"
    "void main() { " GLOB_D "vec2 d = (floor(gl_FragCoord.xy) - vec2(23.0, 12.0)) * st, h = 0.5 * d, r = 1.0 - abs(d); vec3 k = vec3(whole.x, 1.0, 1.0); float s = 0.0;\n"
    "  for (int y = 0; y < 4; y++) for (int x = 0; x < 8; x++) { vec2 p = 0.5 + ((vec2(float(x), float(y)) + 0.5) / vec2(8.0, 4.0) - 0.5) * r; vec3 e = abs(texture2D(lb, p + h).rgb - k * texture2D(la, p - h).rgb); s += min(e.r + 2.0 * (e.g + e.b), 0.3); }\n"
    "  gl_FragColor = vec4(d, s / 32.0 + 0.01 * length(d), whole.x); }\n";
static const char *VS_LGLOB =  /* whole: the least of them (its displacement, its miss) and the gain */
    VSW("uniform highp sampler2D tn;\n",
    "  whole = vec4(0.0, 0.0, 1e3, 1.0); for (int y = 0; y < 24; y++) for (int x = 0; x < 46; x++) { vec4 e = texture2D(tn, (vec2(float(x), float(y)) + 0.5) / vec2(46.0, 24.0)); if (e.z < whole.z) whole = e; } ");

/* 1/32: every whole-texel displacement within +-R, a's window read once; a small cost for length keeps flat areas still */
static const char *FS_LSEARCH =
    HP
    "uniform sampler2D la; uniform sampler2D lb; uniform vec2 px; varying vec2 uv; varying vec4 whole;\n"
    "vec3 a0, a1, a2, a3, a4, a5, a6, a7, a8, kk;\n"
    "float sym(vec2 d) { float s = 0.0; vec2 h = 0.5 * d;\n"
    "  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 p = uv + vec2(float(x), float(y)) * px, o = abs(p - 0.5) + abs(h); vec3 e = abs(texture2D(lb, p + h).rgb - kk * texture2D(la, p - h).rgb); s += max(o.x, o.y) > 0.5 ? 0.06 : e.r + 2.0 * (e.g + e.b); }\n"
    "  return s / 9.0; }\n"
    "#define R(x, y) texture2D(lb, uv + d + vec2(x, y) * px).rgb\n"
    "#define D(a, x, y) dot(abs(R(x, y) - a), vec3(1.0, 2.0, 2.0))\n"  /* written out: with an array in a loop NVIDIA's Vulkan compiler makes this pass five times slower */
    "float costf(vec2 d) { return (D(a0, -1.0, -1.0) + D(a1, 0.0, -1.0) + D(a2, 1.0, -1.0) + D(a3, -1.0, 0.0) + D(a4, 0.0, 0.0) + D(a5, 1.0, 0.0) + D(a6, -1.0, 1.0) + D(a7, 0.0, 1.0) + D(a8, 1.0, 1.0)) / 9.0; }\n"
    "void main() { vec3 k = vec3(whole.w, 1.0, 1.0); kk = k;\n"
    "#define A(x, y) k * texture2D(la, uv + vec2(x, y) * px).rgb\n"
    "  a0 = A(-1.0, -1.0); a1 = A(0.0, -1.0); a2 = A(1.0, -1.0); a3 = A(-1.0, 0.0); a4 = A(0.0, 0.0); a5 = A(1.0, 0.0); a6 = A(-1.0, 1.0); a7 = A(0.0, 1.0); a8 = A(1.0, 1.0);\n"
    "  vec2 best = vec2(0.0); float bc = costf(best);\n"
    "  for (int y = -6; y <= 6; y++) for (int x = -6; x <= 6; x++) { vec2 o = vec2(float(x), float(y)); float l = 0.002 * length(o); if (l >= bc) continue; float c = costf(o * px) + l; if (c < bc) { bc = c; best = o * px; } }\n"
    "  vec2 g = whole.xy, n = abs(g / px); if (max(n.x, n.y) > 4.5) { bc = min(bc, sym(best)); for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 o = g + vec2(float(x), float(y)) * px; float c = sym(o) + 0.002; if (c < bc) { bc = c; best = o; } } }\n"
    "  gl_FragColor = vec4(best, 0.0, whole.w); }\n";

/* 1/16 and 1/8: the vectors of the level above round the texel and none at all, then the steps of one texel round the best one */
static const char *FS_LREF =
    HP LCOST("2.0")
    "uniform sampler2D cmv; uniform vec2 cpx;\n"
    "void main() { vec4 m = texture2D(cmv, uv); kg = m.w; vec2 v[6]; v[0] = m.xy;\n"
    "  v[1] = texture2D(cmv, uv + vec2(cpx.x, 0.0)).xy; v[2] = texture2D(cmv, uv - vec2(cpx.x, 0.0)).xy; v[3] = texture2D(cmv, uv + vec2(0.0, cpx.y)).xy; v[4] = texture2D(cmv, uv - vec2(0.0, cpx.y)).xy; v[5] = vec2(0.0);\n"
    "  vec2 best = v[0]; float bc = cost(best);\n"
    "  for (int i = 1; i < 6; i++) { bool sn = false; for (int j = 0; j < i; j++) { vec2 q = abs(v[i] - v[j]) / px; sn = sn || max(q.x, q.y) < 0.25; } if (sn) continue; float c = cost(v[i]) + 0.002; if (c < bc) { bc = c; best = v[i]; } }\n"
    "  vec2 b0 = best; for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { if (x == 0 && y == 0) continue; vec2 o = vec2(float(x), float(y)) * px; float c = cost(b0 + o) + 0.002; if (c < bc) { bc = c; best = b0 + o; } }\n"
    "  gl_FragColor = vec4(best, bc, kg); }\n";

/* a weighted vector median over 3 x 3 texels sp apart: weights by match and by likeness of the picture there (edges stay) */
static const char *FS_LSMOOTH =
    HP
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform vec2 px; uniform float sp; varying vec2 uv;\n"
    "void main() { vec4 v[9]; float g[9], w[9]; float kg = texture2D(mv, uv).w;\n"
    "  for (int i = 0; i < 9; i++) { vec2 q = uv + vec2(float(i - (i / 3) * 3 - 1), float(i / 3 - 1)) * sp * px;\n"
    "    v[i] = texture2D(mv, q); float a = kg * texture2D(la, q - 0.5 * v[i].xy).r, b = texture2D(lb, q + 0.5 * v[i].xy).r; g[i] = 0.5 * (a + b); w[i] = 1.0 / (abs(a - b) + 0.02); }\n"
    "  vec4 best = v[4]; float bs = 1e9;\n"
    "  for (int i = 0; i < 9; i++) { float dg = (g[i] - g[4]) * 5.0; w[i] *= exp(-dg * dg); }\n"
    "  for (int i = 0; i < 9; i++) { float s = 0.0; for (int j = 0; j < 9; j++) s += w[j] * length((v[i].xy - v[j].xy) / px); if (s < bs) { bs = s; best = v[i]; } }\n"
    "  if (dot(best.xy - v[4].xy, best.xy - v[4].xy) > 0.25 * dot(px, px)) { float c0 = 0.0, c1 = 0.0; for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 q = uv + vec2(float(x), float(y)) * px;\n"
    "    vec3 e = abs(texture2D(lb, q + 0.5 * v[4].xy).rgb - texture2D(la, q - 0.5 * v[4].xy).rgb * vec3(kg, 1.0, 1.0)); c0 += e.r + 2.0 * (e.g + e.b); e = abs(texture2D(lb, q + 0.5 * best.xy).rgb - texture2D(la, q - 0.5 * best.xy).rgb * vec3(kg, 1.0, 1.0)); c1 += e.r + 2.0 * (e.g + e.b); }\n"
    "    if (c0 / 9.0 + 0.01 < c1 / 9.0) best = v[4]; }\n"
    "  gl_FragColor = best; }\n";

/* two least-squares (Lucas-Kanade) steps on 5 x 5 texels (of size q) of the 1/4 level, the gradients of the first kept (sharpen_flow_fs.h's FS_LK); zero stays zero */
#define SETTLE \
    "vec2 settle(vec2 v, float kg, vec2 q) { vec2 g[25]; float S[49], E[49];\n" \
    "  if (v == vec2(0.0)) return v;\n" \
    "  for (int y = 0; y < 7; y++) for (int x = 0; x < 7; x++) { vec2 p = uv + (vec2(float(x), float(y)) - 3.0) * q; float a = kg * texture2D(la, p - 0.5 * v).r, b = texture2D(lb, p + 0.5 * v).r; S[y * 7 + x] = a + b; E[y * 7 + x] = b - a; }\n" \
    "  for (int n = 0; n < 2; n++) { float xx = 0.002, yy = 0.002, xy = 0.0; vec2 r = vec2(0.0);\n" \
    "    for (int y = 0; y < 5; y++) for (int x = 0; x < 5; x++) { int i = y * 5 + x, c = y * 7 + x + 8; float e;\n" \
    "      if (n == 0) { g[i] = 0.25 * vec2(S[c + 1] - S[c - 1], S[c + 7] - S[c - 7]); e = E[c]; }\n" \
    "      else { vec2 p = uv + (vec2(float(x), float(y)) - 2.0) * q; e = texture2D(lb, p + 0.5 * v).r - kg * texture2D(la, p - 0.5 * v).r; }\n" \
    "      float w = 0.05 / (abs(e) + 0.05); vec2 h = g[i]; xx += w * h.x * h.x; yy += w * h.y * h.y; xy += w * h.x * h.y; r -= w * e * h; }\n" \
    "    v += clamp(vec2(yy * r.x - xy * r.y, xx * r.y - xy * r.x) / max(xx * yy - xy * xy, 1e-9), -1.0, 1.0) * q; }\n" \
    "  return v; }\n"

/* the cut test (sharpen_flow_fs.h's FS_CUTN and FS_CUT: thresholds and reasons there), each with the last steps of its own vector (without them a fast turn passes for a cut); the verdict (whole.x: 1 for a cut) is found in FS_LPACK's vertex shader */
static const char *FS_LCUTN =
    HP
    "uniform sampler2D la; uniform sampler2D lb; uniform sampler2D mv; uniform vec2 lpx; varying vec2 uv; varying vec4 whole;\n"
    SETTLE
    "vec3 fit(vec2 h) { float a = 0.0, b = 0.0, aa = 0.0, bb = 0.0, ab = 0.0;\n"
    "  for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) { vec2 o = uv + vec2(float(x), float(y)) * 2.0 * lpx;\n"
    "    float p = texture2D(la, o - h).r, q = texture2D(lb, o + h).r; a += p; b += q; aa += p * p; bb += q * q; ab += p * q; }\n"
    "  a /= 25.0; b /= 25.0; float va = max(aa / 25.0 - a * a, 0.0), vb = max(bb / 25.0 - b * b, 0.0), c = ab / 25.0 - a * b;\n"
    "  return vec3(clamp(c / sqrt(max(va, 1.5e-5) * max(vb, 1.5e-5)), 0.0, 1.0), max(va, vb) > 0.00025 ? 1.0 : 0.0, abs(a - b)); }\n"
    "void main() { vec4 v = texture2D(mv, uv); vec2 d = settle(v.xy, v.w, lpx), h = 0.5 * d, o = abs(uv - 0.5) + abs(h), g = whole.xy, n = abs(d - g); vec3 m = fit(h); if (max(abs(g.x), abs(g.y)) < 0.1 || max(n.x, n.y) > 0.04) o = vec2(0.0);\n"
    "   gl_FragColor = vec4(max(m.x, fit(vec2(0.0)).x), m.yz, max(o.x, o.y) > 0.5 ? 0.0 : 1.0); }\n";
static const char *VS_LCUT =
    VSW("uniform sampler2D cn;\n",
    "  float n = 0.0, g = 0.0, c = 0.0, x0 = 0.0;\n"
    "  for (int y = 0; y < 18; y++) for (int x = 0; x < 32; x++) { vec4 e = texture2D(cn, (vec2(float(x), float(y)) + 0.5) / vec2(32.0, 18.0)); float k = step(0.5, e.r); if (e.a < 0.5 && k < 0.5) { x0 += e.g; continue; } n += e.g; g += e.g * k; c += e.g * (1.0 - k) * step(0.15, e.b); }\n"
    "  whole = vec4(n + x0 >= 29.0 && (g < 0.4 * n || c > 46.0 || n < 0.25 * x0) ? 1.0 : 0.0); ");

/* what the picture reads, in one texel of the field: the vector, the static mark (a HUD over a moving world: any 2 x 2 pixels about the same in a and b that the motion does not
 * explain, 16 of them looked at), the gain (0: a cut) */
static const char *FS_LPACK =
    "#extension GL_OES_EGL_image_external : require\n"
    HP LUM
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mv; uniform sampler2D la; uniform sampler2D lb; uniform vec2 px; uniform vec2 opx; varying vec2 uv; varying vec4 whole;\n"
    SETTLE
    "void main() { vec4 m = texture2D(mv, uv); vec2 d = settle(m.xy, m.w, 0.5 * px), dp = d / opx; float n = 0.0, k = m.w;\n"
    "  if (dot(dp, dp) > 2.25 && whole.x < 0.5) for (int y = 0; y < 4; y++) for (int x = 0; x < 4; x++) { vec2 p = uv + (vec2(float(x), float(y)) * 2.0 - 3.0) * opx;\n"
    "    vec3 a = k * texture2D(texA, p).rgb, b = texture2D(texB, p).rgb; if (lum(abs(a - b)) > 0.06) continue;\n"
    "    if (lum(abs(a - texture2D(texB, p + d).rgb)) > 0.14 && lum(abs(b - k * texture2D(texA, p - d).rgb)) > 0.14) n += 1.0; }\n"
    "  gl_FragColor = vec4(d, min(n, 1.0), whole.x > 0.5 ? 0.0 : k); }\n";

/* the picture at t. Most pixels: one read of the field, one of each frame. Where those two differ or a HUD is near: the pictures of the four field texels round the
 * pixel (its own centre, u: an Adreno interpolates uv a hair off it, and a read there mixes in the neighbours) and of standing still, each by its distance and its miss (overlapped blocks), a sample off the picture or on static content left out */
static const char *FS_LPIC =
    "#extension GL_OES_EGL_image_external : require\n"
    HP LUM
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB; uniform sampler2D mf; uniform vec2 msz; uniform vec2 px; uniform float t; varying vec2 uv;\n"
    "bool off(vec2 p) { vec2 q = abs(p - 0.5); return max(q.x, q.y) > 0.5; }\n"
    "void main() { vec2 u = (floor(uv / px) + 0.5) * px; vec4 m = texture2D(mf, u); if (m.a < 0.25) { gl_FragColor = vec4(texture2D(texB, u).rgb, 1.0); return; }\n"
    "  float s = 1.0 - t, kg = m.a; vec2 d = m.xy, pa = u - t * d, pb = u + s * d;\n"
    "  vec3 a = texture2D(texA, pa).rgb, b = texture2D(texB, pb).rgb, w = mix(a, b, t), e = abs(b - kg * a); float q = max(e.r, max(e.g, e.b));\n"
    "  bool oa = off(pa), ob = off(pb);\n"
    "  if (q < 0.04 && m.z < 0.02 && !oa && !ob) { gl_FragColor = vec4(w, 1.0); return; }\n"
    "  vec2 tc = u * msz - 0.5, c = floor(tc), f = tc - c; float sw = exp(-40.0 * q) * 0.3 + 1e-5, bm = q; vec3 sa = a * sw, sb = b * sw;\n"
    "  if (oa != ob) { w = oa ? b * mix(1.0 / kg, 1.0, t) : a * mix(1.0, kg, t); sa = w * sw; sb = sa; }\n"
    "  for (int i = 0; i < 4; i++) { vec2 o = vec2(i == 1 || i == 3 ? 1.0 : 0.0, i < 2 ? 0.0 : 1.0); vec2 v = texture2D(mf, (c + o * 3.0 - 1.0 + 0.5) / msz).xy, qa = u - t * v, qb = u + s * v; if (off(qa) || off(qb)) continue;\n"
    "    vec3 A = texture2D(texA, qa).rgb, B = texture2D(texB, qb).rgb; e = abs(B - kg * A); float k = max(e.r, max(e.g, e.b)), r = ((o.x > 0.5 ? f.x : 1.0 - f.x) * (o.y > 0.5 ? f.y : 1.0 - f.y) + 0.1) * exp(-25.0 * k);\n"
    "    sa += r * A; sb += r * B; sw += r; bm = min(bm, k); }\n"
    "  a = sa / sw; b = sb / sw; w = mix(a, b, t);\n"
    "  w = mix(w, t < 0.5 ? a : b, smoothstep(0.15, 0.4, bm));\n"  /* nothing matches: toward the nearer frame, moved (one picture, not two) */
    "  if (m.z >= 0.02) { vec3 A = texture2D(texA, u).rgb, B = texture2D(texB, u).rgb; w = mix(w, mix(A, B, t), smoothstep(0.0, 0.1, m.z) * (1.0 - smoothstep(0.01, 0.04, lum(abs(B - kg * A))))); }\n"
    "  gl_FragColor = vec4(w, 1.0); }\n";
#endif
