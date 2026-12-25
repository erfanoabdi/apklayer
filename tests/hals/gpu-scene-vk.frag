#version 450
/* gpu-scene-vk.h: kind 1 geometry, 2 occlusion, 3 lighting, 4 a smaller copy (bloom), 5 the last pass with the moving pattern; t: the pass before, d: the depth, m: the shadow maps */
layout(push_constant) uniform P { vec4 obj; vec4 view; int kind, n, frame, shift; };
layout(set = 0, binding = 0) uniform sampler2D t[6];  /* geometry, its depth, occlusion, lighting, bloom, shadows */
layout(location = 0) in vec2 uv;
layout(location = 1) in vec3 normal;
layout(location = 0) out vec4 color;
float hash(vec2 p) { return fract(sin(dot(p, vec2(12.99, 78.23))) * 43758.5); }
void main()
{
    if (kind == 1) { vec2 p = floor(uv * 40); color = vec4(normalize(normal + hash(p) * 0.3) * 0.5 + 0.5, hash(p + 7)); return; }
    if (kind == 2) {
        float d = texture(t[1], uv).x, o = 0, r = hash(gl_FragCoord.xy) * 6.28;
        for (int i = 0; i < n; i++) { float f = i + 0.5, a = r + f * 2.4; o += step(texture(t[1], uv + vec2(cos(a), sin(a)) * sqrt(f / n) * 0.03).x, d - 0.0005); }
        color = vec4(1 - o / n); return;
    }
    if (kind == 3) {
        vec4 g = texture(t[0], uv); vec3 m = normalize(g.xyz - 0.5), p = vec3(uv * 2 - 1, texture(t[1], uv).x) * 4, c = g.www * 0.1; float s = 0;
        for (int y = -2; y <= 2; y++) for (int x = -2; x <= 2; x++) s += step(0.5, texture(t[5], p.xz * 0.1 + 0.5 + vec2(x, y) * 0.0005).x);
        for (int i = 0; i < n; i++) { float f = i * 1.7 + frame * 0.02; vec3 l = vec3(sin(f) * 4, cos(f * 1.3) * 3, sin(f * 0.7) * 3) - p, h = normalize(l + vec3(0, 0, 1)); float d = dot(l, l);
            c += g.w * (max(dot(m, normalize(l)), 0) + pow(max(dot(m, h), 0), 32)) / (1 + d) * (0.5 + 0.5 * vec3(sin(f), cos(f), 0.5)); }
        color = vec4(c * (0.3 + s / 25) * texture(t[2], uv).x, 1); return;
    }
    if (kind == 4) { vec4 s = vec4(0); vec2 p = 1.0 / textureSize(t[3], 0); for (int y = -2; y < 2; y++) for (int x = -2; x < 2; x++) s += texture(t[3], uv + (vec2(x, y) + 0.5) * p); color = s / 16; return; }
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 c = texture(t[3], uv).xyz + texture(t[4], uv).xyz * 0.3;
    uint h = uint((p.x + shift) >> 4) * 0x9E3779B1u ^ uint(p.y >> 4) * 0x85EBCA77u;
    color = vec4(c / (1 + c) * 0.6 + float((h >> 13) & 7u) * 0.04, 1);
}
