/* The cheap render filter (`render-filter fast`, apklayer patch): ONE pass from the app's buffer into the output dmabuf, no intermediate picture, no
 * anti-aliasing and no temporal pass (sharpen.c, render_impl). For weak GPUs, where FSR 1's chain (EASU,
 * RCAS, CMAA2, the temporal pass) costs the game frames (AMD Vega 8 at Endfield's 1088x680 -> 1663x1039: FSR 1 ~4.5 ms vs one pass ~0.8 ms, CHANGELOG
 * 2026-12-12). Frame generation upscales its in-between picture with the same shader read as a GL_TEXTURE_2D (fast2d_prog, program_2d; sharpen_fg.c),
 * so it is a peer of FSR 1's EASU+RCAS upscale (sharpen_fg.c kind 2) on the frame-generation path too.
 *
 * FS_FAST is Snapdragon Game Super Resolution 1 (Qualcomm, BSD-3-Clause, sgsr1_shader_mobile.frag, RGBA mode) ported to GLES2: the reference's
 * textureGather is point fetches of the same texels (external images have no gather), the fastLanczos2 edge-directed kernel (lz/wy) is the reference's,
 * edgeSharpness follows render-sharpness (1 + sharp: 2.0 = the reference's at high, 1.0 none). The base is the reference's bilinear, the result
 * is clamped into the range of the four nearest texels so it cannot ring, and the edge vote is a soft gate (smoothstep, not the reference's hard
 * threshold) so a pixel does not flip between the two paths from frame to frame. Sharper than the shimmer-faded variant before it, with the crawl SGSR's
 * kernel shows on an aliased game's foliage one-to-one.
 *
 * Each texel is read once (2026-12-22): t0..t3 are the four nearest (the bilinear base, the clamp and the kernel's inner four), an edge adds the kernel's
 * outer eight: 4 fetches in flat areas and 12 on edges (14 and 26 before, with a Catmull-Rom base). Colours and weights are mediump, texel positions stay
 * highp. Adreno 732, 1280x720 -> 2560x1440: 4.03 -> 2.28 ms. The Catmull-Rom base on the same fetches (17 on edges) took 2.71 ms and is 6-10 % sharper:
 * the owner chose the faster one. */
#ifndef APKLAYER_SHARPEN_FAST_H
#define APKLAYER_SHARPEN_FAST_H
static const char *FS_FAST =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex; uniform vec2 src; uniform float sharp; varying vec2 uv;\n"
    "mediump float lz(mediump float x) { mediump float a = x - 4.0; mediump float b = x * a - a; a *= a; return b * a; }\n"
    "mediump vec2 wy(mediump float dx, mediump float dy, mediump float c, mediump float std) { mediump float x = (dx * dx + dy * dy) * 0.55 + clamp(abs(c) * std, 0.0, 1.0); mediump float w = lz(x); return vec2(w, w * c); }\n"
    "void main() {\n"
    "  vec2 inv = 1.0 / src, p = uv * src - 0.5, i0 = floor(p), q = (i0 + 0.5) * inv, r = q + inv;\n"
    "  mediump vec2 f = p - i0;\n"
    "  mediump vec3 t0 = texture2D(tex, q).rgb, t1 = texture2D(tex, vec2(r.x, q.y)).rgb, t2 = texture2D(tex, vec2(q.x, r.y)).rgb, t3 = texture2D(tex, r).rgb;\n"
    "  mediump vec3 lo = min(min(t0, t1), min(t2, t3)), hi = max(max(t0, t1), max(t2, t3));\n"
    "  mediump vec3 color = mix(mix(t0, t1, f.x), mix(t2, t3, f.x), f.y);\n"
    "  mediump float dl = 0.0, edge = abs(t0.g - t2.g) + abs(color.g - t2.g) + abs(color.g - t0.g);\n"
    "  mediump float gate = smoothstep(4.0 / 255.0, 12.0 / 255.0, edge);  /* soft gate: no flip between the two paths from frame to frame */\n"
    "  if (gate > 0.0) {\n"
    "    vec2 m = q - inv, n = r + inv;\n"
    "    mediump vec4 left = vec4(texture2D(tex, vec2(m.x, r.y)).g, t2.g, t0.g, texture2D(tex, vec2(m.x, q.y)).g);\n"
    "    mediump vec4 right = vec4(t3.g, texture2D(tex, vec2(n.x, r.y)).g, texture2D(tex, vec2(n.x, q.y)).g, t1.g);\n"
    "    mediump vec4 ud = vec4(texture2D(tex, vec2(q.x, m.y)).g, texture2D(tex, vec2(r.x, m.y)).g, texture2D(tex, vec2(r.x, n.y)).g, texture2D(tex, vec2(q.x, n.y)).g);\n"
    "    mediump float mean = (left.y + left.z + right.x + right.w) * 0.25;\n"
    "    left -= vec4(mean); right -= vec4(mean); ud -= vec4(mean);\n"
    "    mediump float cw = color.g - mean, sum = dot(abs(left) + abs(right) + abs(ud), vec4(1.0)), std = 2.181818 / sum;\n"
    "    mediump vec2 a = wy(f.x, f.y + 1.0, ud.x, std);\n"
    "    a += wy(f.x - 1.0, f.y + 1.0, ud.y, std);\n"
    "    a += wy(f.x - 1.0, f.y - 2.0, ud.z, std);\n"
    "    a += wy(f.x, f.y - 2.0, ud.w, std);\n"
    "    a += wy(f.x + 1.0, f.y - 1.0, left.x, std);\n"
    "    a += wy(f.x, f.y - 1.0, left.y, std);\n"
    "    a += wy(f.x, f.y, left.z, std);\n"
    "    a += wy(f.x + 1.0, f.y, left.w, std);\n"
    "    a += wy(f.x - 1.0, f.y - 1.0, right.x, std);\n"
    "    a += wy(f.x - 2.0, f.y - 1.0, right.y, std);\n"
    "    a += wy(f.x - 2.0, f.y, right.z, std);\n"
    "    a += wy(f.x - 1.0, f.y, right.w, std);\n"
    "    mediump float mx = max(max(left.y, left.z), max(right.x, right.w)), mn = min(min(left.y, left.z), min(right.x, right.w));\n"
    "    mediump float fy = clamp((1.0 + sharp) * a.y / a.x, mn, mx);\n"
    "    dl = clamp(fy - cw, -sharp * 23.0 / 255.0, sharp * 23.0 / 255.0) * gate;  /* sharp 1.0 = the reference at high */\n"
    "  }\n"
    "  color = clamp(color + dl, lo, hi);\n"
    "  gl_FragColor = vec4(color, 1.0);\n"
    "}\n";

#endif
