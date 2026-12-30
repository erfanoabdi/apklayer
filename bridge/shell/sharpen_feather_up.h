/* Feather's upscaler (apklayer patch: render-filter feather, in SGSR 1's place; included by sharpen.c alone). Written here, no other project's
 * code. One pass: the bilinear colour, and from the four texels round the pixel the direction in which the picture changes. Where it does, two more samples a texel to
 * either side along that direction say whether the pixel is on a line's or an edge's bright or dark side, and it moves that way: letters keep their contrast.
 * The green stays inside its four nearest texels and red and blue move with it, so edges do not ring. In flat areas nothing is added: bilinear. Two forms as
 * SGSR 1's (sharpen_fast.h), the same uniforms: textureGather (2 reads a pixel, 4 on edges), and point fetches for external images and GLES 2 (5 and 7).
 * (Until 2026-12-30 the one sample moved across the edge instead: 0.03 ms less at 3840x2160 on an RTX 5060 Ti, but text about as soft as bilinear.) */
#ifndef APKLAYER_SHARPEN_FEATHER_UP_H
#define APKLAYER_SHARPEN_FEATHER_UP_H
/* v: the green of the texels (0,1) (1,1) (1,0) (0,0), as textureGather orders them; c: the bilinear colour at uv. An edge under about 8 levels does not count.
 * sharp: 1 (off) to 2 */
#define FEATHER_EDGE(TEX) \
    "  vec2 g = vec2(v.y + v.z - v.x - v.w, v.x + v.y - v.z - v.w); float l = dot(g, g);\n" \
    "  if (l > 0.004) { g *= inversesqrt(l) * inv; float y = c.g, d = 2.0 * y - " TEX "(tex, uv + g).g - " TEX "(tex, uv - g).g;\n" \
    "    c = clamp(c + clamp(y + 0.6 * (sharp - 1.0) * d, min(min(v.x, v.y), min(v.z, v.w)), max(max(v.x, v.y), max(v.z, v.w))) - y, 0.0, 1.0); }\n"

static const char *FS_FEATHER_UP =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex; uniform vec2 src; uniform float sharp; varying vec2 uv;\n"
    "void main() { vec2 inv = 1.0 / src, a = (floor(uv * src - 0.49609375) + 0.5) * inv, b = a + inv; vec3 c = texture2D(tex, uv).rgb;\n"
    "  mediump vec4 v = vec4(texture2D(tex, vec2(a.x, b.y)).g, texture2D(tex, b).g, texture2D(tex, vec2(b.x, a.y)).g, texture2D(tex, a).g);\n"
    FEATHER_EDGE("texture2D")
    "  gl_FragColor = vec4(c, 1.0); }\n";

static const char *FS_FEATHER_UP31 =
    "#version 310 es\n"
    "precision highp float;\n"
    "uniform mediump sampler2D tex; uniform vec2 src; uniform float sharp; in vec2 uv; out mediump vec4 o;\n"
    "void main() { vec2 inv = 1.0 / src; vec3 c = texture(tex, uv).rgb;\n"
    "  mediump vec4 v = textureGather(tex, (floor(uv * src - 0.49609375) + 1.0) * inv, 1);\n"
    FEATHER_EDGE("texture")
    "  o = vec4(c, 1.0); }\n";
#endif
