/* Feather's upscaler (apklayer patch, a prototype: APKLAYER_SHARPEN_UP=feather puts it in SGSR 1's place; included by sharpen.c alone). Written here, no other project's
 * code. One pass, one colour sample: the four texels round the pixel say across which direction the picture changes, and the sample moves along that direction away
 * from the edge's middle. An edge gets narrower, its line stays smooth (nothing moves along it), and no value can leave the source's range (no ringing). Where
 * the four have no common direction (a flat area, a checkerboard) the sample stays: bilinear. Two forms as SGSR 1's (sharpen_fast.h), the same uniforms:
 * textureGather (2 reads a pixel), and point fetches for external images and GLES 2 (5 reads). */
#ifndef APKLAYER_SHARPEN_FEATHER_UP_H
#define APKLAYER_SHARPEN_FEATHER_UP_H
/* v: the green of the texels (0,1) (1,1) (1,0) (0,0), as textureGather orders them; f: the pixel between them; the shift in texels. e: contrast under about 4 levels does not count */
#define FEATHER_SHIFT \
    "vec2 shift(mediump vec4 v, vec2 f, float k) { vec2 g = vec2(v.y + v.z - v.x - v.w, v.x + v.y - v.z - v.w), p = f - 0.5;\n" \
    "  return g * (k * dot(g, p) / (dot(g, g) + 0.001)); }\n"
#define FEATHER_K "(0.5 * (sharp - 1.0))"

static const char *FS_FEATHER_UP =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES tex; uniform vec2 src; uniform float sharp; varying vec2 uv;\n"
    FEATHER_SHIFT
    "void main() { vec2 inv = 1.0 / src, p = uv * src - 0.5, i = floor(p + 0.00390625), a = (i + 0.5) * inv, b = a + inv;\n"
    "  mediump vec4 v = vec4(texture2D(tex, vec2(a.x, b.y)).g, texture2D(tex, b).g, texture2D(tex, vec2(b.x, a.y)).g, texture2D(tex, a).g);\n"
    "  gl_FragColor = vec4(texture2D(tex, uv + shift(v, p - i, " FEATHER_K ") * inv).rgb, 1.0); }\n";

static const char *FS_FEATHER_UP31 =
    "#version 310 es\n"
    "precision highp float;\n"
    "uniform mediump sampler2D tex; uniform vec2 src; uniform float sharp; in vec2 uv; out mediump vec4 o;\n"
    FEATHER_SHIFT
    "void main() { vec2 inv = 1.0 / src, p = uv * src - 0.5, i = floor(p + 0.00390625);\n"
    "  o = vec4(texture(tex, uv + shift(textureGather(tex, (i + 1.0) * inv, 1), p - i, " FEATHER_K ") * inv).rgb, 1.0); }\n";
#endif
