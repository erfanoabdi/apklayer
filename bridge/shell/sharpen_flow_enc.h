/* GLSL shared by the motion pass (sharpen_flow_fs.h) and the hybrid's mix (FS_ZCAS, sharpen.c): the field's vectors in RGBA8, and the camera model */
#pragma once
#define ENC \
    "vec2 enc(float v) { float u = clamp(v * " "4.0" " + 0.5, 0.0, 1.0) * 255.0; float hi = floor(u); return vec2(hi, fract(u) * 255.0) / 255.0; }\n" \
    "float dec(vec2 e) { return ((e.x * 255.0 + e.y) / 255.0 - 0.5) / " "4.0" "; }\n"

/* needs `gmv` (sflow_motion) and `uv`: the camera's displacement at p, at the pixel */
#define GLOB "vec2 gt(float x) { vec4 e = texture2D(gmv, vec2(x, 0.5)); return vec2(dec(e.xy), dec(e.zw)); }\n" \
    "vec2 globat(vec2 p) { vec2 g = gt(1.0 / 6.0), a = gt(0.5) * 2.0, q = p - 0.5; float ry = dec(texture2D(gmv, vec2(5.0 / 6.0, 0.5)).xy) * 2.0;\n" \
    "  return g + vec2(a.x * q.x - a.y * q.y, ry * q.x + a.x * q.y); }\n" \
    "vec2 glob() { return globat(uv); }\n"
