/* The cheap render filter (`render-filter fast`, apklayer patch): ONE pass from the app's buffer into the output dmabuf, no intermediate picture, no
 * anti-aliasing and no temporal pass (sharpen.c, render_impl). For weak GPUs (integrated: the default there, cli/gpus.cpp) where FSR 1's chain (EASU,
 * RCAS, CMAA2, the temporal pass) costs the game frames (AMD Vega 8 at Endfield's 1088x680 -> 1663x1039: FSR 1 ~4.5 ms vs one pass ~0.8 ms, CHANGELOG
 * 2026-12-12). Frame generation upscales its in-between picture with the same shader read as a GL_TEXTURE_2D (fast2d_prog, program_2d; sharpen_fg.c),
 * so it is a peer of FSR 1's EASU+RCAS upscale (sharpen_fg.c kind 2) on the frame-generation path too.
 *
 * FS_FAST is vanilla Snapdragon Game Super Resolution 1 (Qualcomm, BSD-3-Clause, sgsr1_shader_mobile.frag, RGBA mode) ported to GLES2: the reference's
 * four textureGather are four texel-centre point fetches of the green channel (external images have no gather), the fastLanczos2 edge-directed kernel
 * (lz/wy) is the reference's, edgeSharpness follows render-sharpness (1 + sharp: 2.0 = the reference's at high, 1.0 none). The flat/base path is a
 * Catmull-Rom (cr), and the edge delta is clamped into the range of the four nearest texels so it cannot ring. The edge vote is a soft gate (smoothstep,
 * not the reference's hard threshold) so a pixel does not flip between the two paths from frame to frame. This is the faithful SGSR 1 (sharper, with the
 * crawl SGSR's kernel shows on an aliased game's foliage one-to-one), not the shimmer-faded variant that kept the bilinear base in busy texture. */
#ifndef APKLAYER_SHARPEN_FAST_H
#define APKLAYER_SHARPEN_FAST_H
static const char *FS_FAST =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex; uniform vec2 src; uniform float sharp; varying vec2 uv;\n"
    "vec4 G(vec2 c) { vec2 q = c * src; /* a texel corner: the four texels round it, x y z w as textureGather orders them */\n"
    "  return vec4(texture2D(tex, (q + vec2(-0.5, 0.5)) / src).g, texture2D(tex, (q + vec2(0.5, 0.5)) / src).g, texture2D(tex, (q + vec2(0.5, -0.5)) / src).g, texture2D(tex, (q + vec2(-0.5, -0.5)) / src).g); }\n"
    "vec3 cr(vec2 p) { /* Catmull-Rom through five bilinear taps (the flat areas the edge gate skips) */\n"
    "  vec2 t = p * src, tc = floor(t - 0.5) + 0.5, f = t - tc, f2 = f * f;\n"
    "  vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f2 * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f2 * (-0.5 + 0.5 * f);\n"
    "  vec2 w12 = w1 + w2, o = w2 / w12, a = (tc - 1.0) / src, b = (tc + 2.0) / src, m = (tc + o) / src;\n"
    "  vec3 c = texture2D(tex, vec2(m.x, a.y)).rgb * (w12.x * w0.y) + texture2D(tex, vec2(a.x, m.y)).rgb * (w0.x * w12.y) + texture2D(tex, m).rgb * (w12.x * w12.y)\n"
    "         + texture2D(tex, vec2(b.x, m.y)).rgb * (w3.x * w12.y) + texture2D(tex, vec2(m.x, b.y)).rgb * (w12.x * w3.y);\n"
    "  return clamp(c / (w12.x * w0.y + w0.x * w12.y + w12.x * w12.y + w3.x * w12.y + w12.x * w3.y), 0.0, 1.0); }\n"
    "float lz(float x) { float a = x - 4.0; float b = x * a - a; a *= a; return b * a; }\n"
    "vec2 wy(float dx, float dy, float c, float std) { float x = (dx * dx + dy * dy) * 0.55 + clamp(abs(c) * std, 0.0, 1.0); float w = lz(x); return vec2(w, w * c); }\n"
    "void main() {\n"
    "  vec3 color = texture2D(tex, uv).rgb;\n"
    "  vec2 inv = 1.0 / src;\n"
    "  float dl = 0.0;\n"
    "  vec2 ic = uv * src + vec2(-0.5, 0.5), ip = floor(ic), coord = ip * inv, pl = ic - ip;\n"
    "  vec4 left = G(coord);\n"
    "  float edge = abs(left.z - left.y) + abs(color.g - left.y) + abs(color.g - left.z);\n"
    "  float gate = smoothstep(4.0 / 255.0, 12.0 / 255.0, edge);  /* soft gate: no flip between the two paths from frame to frame */\n"
    "  if (gate > 0.0) {\n"
    "    coord.x += inv.x;\n"
    "    vec4 right = G(coord + vec2(inv.x, 0.0));\n"
    "    vec4 ud; ud.xy = G(coord + vec2(0.0, -inv.y)).wz; ud.zw = G(coord + vec2(0.0, inv.y)).yx;\n"
    "    float mean = (left.y + left.z + right.x + right.w) * 0.25;\n"
    "    left -= vec4(mean); right -= vec4(mean); ud -= vec4(mean);\n"
    "    float cw = color.g - mean;\n"
    "    float sum = dot(abs(left), vec4(1.0)) + dot(abs(right), vec4(1.0)) + dot(abs(ud), vec4(1.0));\n"
    "    float std = 2.181818 / sum;\n"
    "    vec2 a = wy(pl.x, pl.y + 1.0, ud.x, std);\n"
    "    a += wy(pl.x - 1.0, pl.y + 1.0, ud.y, std);\n"
    "    a += wy(pl.x - 1.0, pl.y - 2.0, ud.z, std);\n"
    "    a += wy(pl.x, pl.y - 2.0, ud.w, std);\n"
    "    a += wy(pl.x + 1.0, pl.y - 1.0, left.x, std);\n"
    "    a += wy(pl.x, pl.y - 1.0, left.y, std);\n"
    "    a += wy(pl.x, pl.y, left.z, std);\n"
    "    a += wy(pl.x + 1.0, pl.y, left.w, std);\n"
    "    a += wy(pl.x - 1.0, pl.y - 1.0, right.x, std);\n"
    "    a += wy(pl.x - 2.0, pl.y - 1.0, right.y, std);\n"
    "    a += wy(pl.x - 2.0, pl.y, right.z, std);\n"
    "    a += wy(pl.x - 1.0, pl.y, right.w, std);\n"
    "    float fy = a.y / a.x;\n"
    "    float mx = max(max(left.y, left.z), max(right.x, right.w)), mn = min(min(left.y, left.z), min(right.x, right.w));\n"
    "    fy = clamp((1.0 + sharp) * fy, mn, mx);\n"
    "    float d = clamp(fy - cw, -sharp * 23.0 / 255.0, sharp * 23.0 / 255.0);  /* sharp 1.0 = 40/255 */\n"
    "    dl = d * gate;\n"
    "  }\n"
    "  /* flat or edge: Catmull-Rom (+ the SGSR delta), kept inside the range of the four nearest texels so it cannot ring */\n"
    "  vec2 q = (floor(uv * src - 0.5) + 0.5) * inv;\n"
    "  vec3 t0 = texture2D(tex, q).rgb, t1 = texture2D(tex, q + vec2(inv.x, 0.0)).rgb, t2 = texture2D(tex, q + vec2(0.0, inv.y)).rgb, t3 = texture2D(tex, q + inv).rgb;\n"
    "  color = clamp(cr(uv) + dl, min(min(t0, t1), min(t2, t3)), max(max(t0, t1), max(t2, t3)));\n"
    "  gl_FragColor = vec4(color, 1.0);\n"
    "}\n";

#endif
