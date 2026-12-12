/* The cheap render filter (`render-filter fast`, apklayer patch): ONE pass from the app's buffer into the output dmabuf, 16 bit math, no intermediate
 * picture, no anti-aliasing and no temporal pass (sharpen.c, render_impl). For weak GPUs where FSR 1's chain (EASU, RCAS, CMAA2, the temporal pass) costs
 * the game frames (AMD Vega 8 at Endfield's 1088x680 -> 1663x1039: ~3.8 ms a frame, CHANGELOG 2026-12-12).
 *
 * FS_FAST is Snapdragon Game Super Resolution 1 (Qualcomm, BSD-3-Clause, sgsr1_shader_mobile.frag; the GLES2 port that was in sharpen.c until bd3546e8):
 * the four textureGather of the reference are point fetches of the same twelve texels (EASU's 4x4 minus the corners: external images have no gather),
 * and since a point fetch returns all channels at no extra cost the edge-directed kernel weights (from green, as the reference) are applied to r, g and b
 * instead of adding green's delta to all three. apklayer changes (docs/PATCHES.md): the bilinear base is computed from the four nearest texels (no
 * extra tap), the edge vote is their green range behind a soft gate (no flip between the two paths from frame to frame), the sharpening factor follows
 * render-sharpness (1 + sharp: 1.87 at medium, 2.0 = the reference's at high, 1.0 none), and busy texture (the 12 taps' total variation against their
 * range, as RCAS's busy fade) keeps the bilinear base: SGSR's kernel shows an aliased game's foliage crawl one to one (tests/vm/shimmer.py, flicker
 * +40 % over FSR 1's pipeline without the fade, +4..8 % with it). Flat areas cost 4 fetches, edges 12. */
#ifndef APKLAYER_SHARPEN_FAST_H
#define APKLAYER_SHARPEN_FAST_H
static const char *FS_FAST =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision mediump float;\n"
    "uniform samplerExternalOES tex; uniform highp vec2 src; uniform float sharp; varying highp vec2 uv;\n"
    "highp vec2 fp, inv;\n"
    "const float BUSY_LO = 3.0, BUSY_HI = 5.0;\n"
    "vec3 T(float x, float y) { return texture2D(tex, (fp + vec2(x + 0.5, y + 0.5)) * inv).rgb; }  /* texel fp + (x, y), at its centre */\n"
    "float lz(float x) { float a = x - 4.0; float b = x * a - a; a *= a; return b * a; }  /* fastLanczos2 of the reference */\n"
    "void W(inout vec3 acc, inout float sw, vec2 d, vec3 t, vec3 m, float sd) {  /* weightY of the reference, applied to all three channels */\n"
    "  vec3 c = t - m; float w = lz(dot(d, d) * 0.55 + clamp(abs(c.g) * sd, 0.0, 1.0)); acc += w * c; sw += w; }\n"
    "void main() {\n"
    "  inv = 1.0 / src;\n"
    "  highp vec2 q = uv * src - 0.5; fp = floor(q);\n"
    "  vec2 pl = q - fp;\n"
    "  vec3 f = T(0.0, 0.0), g = T(1.0, 0.0), j = T(0.0, 1.0), k = T(1.0, 1.0);  /* the four nearest texels: the bilinear base */\n"
    "  vec3 bil = mix(mix(f, g, pl.x), mix(j, k, pl.x), pl.y);\n"
    "  vec3 mn = min(min(f, g), min(j, k)), mx = max(max(f, g), max(j, k));\n"
    "  float gate = smoothstep(2.0 / 255.0, 6.0 / 255.0, mx.g - mn.g);  /* the edge vote (reference: hard, 8/255 on twice the step) */\n"
    "  if (gate > 0.0) {\n"
    "    vec3 b = T(0.0, -1.0), c = T(1.0, -1.0), e = T(-1.0, 0.0), h = T(2.0, 0.0), i = T(-1.0, 1.0), l = T(2.0, 1.0), n = T(0.0, 2.0), o = T(1.0, 2.0);\n"
    "    vec3 m = (f + g + j + k) * 0.25;\n"
    "    float sum = abs(b.g - m.g) + abs(c.g - m.g) + abs(e.g - m.g) + abs(f.g - m.g) + abs(g.g - m.g) + abs(h.g - m.g)\n"
    "              + abs(i.g - m.g) + abs(j.g - m.g) + abs(k.g - m.g) + abs(l.g - m.g) + abs(n.g - m.g) + abs(o.g - m.g);\n"
    "    float sd = 2.181818 / max(sum, 1.0 / 1024.0);\n"
    "    vec3 acc = vec3(0.0); float sw = 0.0;\n"
    "    W(acc, sw, pl - vec2(0.0, -1.0), b, m, sd); W(acc, sw, pl - vec2(1.0, -1.0), c, m, sd);\n"
    "    W(acc, sw, pl - vec2(-1.0, 0.0), e, m, sd); W(acc, sw, pl, f, m, sd); W(acc, sw, pl - vec2(1.0, 0.0), g, m, sd); W(acc, sw, pl - vec2(2.0, 0.0), h, m, sd);\n"
    "    W(acc, sw, pl - vec2(-1.0, 1.0), i, m, sd); W(acc, sw, pl - vec2(0.0, 1.0), j, m, sd); W(acc, sw, pl - vec2(1.0, 1.0), k, m, sd); W(acc, sw, pl - vec2(2.0, 1.0), l, m, sd);\n"
    "    W(acc, sw, pl - vec2(0.0, 2.0), n, m, sd); W(acc, sw, pl - vec2(1.0, 2.0), o, m, sd);\n"
    "    vec3 fy = acc / (abs(sw) < 1.0 / 1024.0 ? 1.0 / 1024.0 : sw);\n"
    "    float tv = abs(b.g - f.g) + abs(c.g - g.g) + abs(e.g - f.g) + abs(f.g - g.g) + abs(g.g - h.g) + abs(i.g - j.g) + abs(j.g - k.g) + abs(k.g - l.g)\n"
    "             + abs(f.g - j.g) + abs(g.g - k.g) + abs(n.g - j.g) + abs(o.g - k.g);\n"
    "    float rg = max(max(max(max(b.g, c.g), max(e.g, h.g)), max(max(i.g, l.g), max(n.g, o.g))), mx.g) - min(min(min(min(b.g, c.g), min(e.g, h.g)), min(min(i.g, l.g), min(n.g, o.g))), mn.g);\n"
    "    float busy = smoothstep(BUSY_LO, BUSY_HI, tv / max(rg, 1.0 / 1024.0));  /* apklayer: ~3 on a straight edge, 4 and more in texture (as RCAS's busy fade) */\n"
    "    fy = clamp((1.0 + sharp * (1.0 - busy)) * fy, mn - m, mx - m);  /* the reference's edgeSharpness (2.0), faded out in busy texture, and clamp to the four nearest */\n"
    "    bil += gate * (1.0 - busy) * clamp(fy + m - bil, -23.0 / 255.0, 23.0 / 255.0);  /* busy texture keeps the bilinear base: no shimmer from aliased foliage */\n"
    "  }\n"
    "  gl_FragColor = vec4(clamp(bil, 0.0, 1.0), 1.0);\n"
    "}\n";

#endif
