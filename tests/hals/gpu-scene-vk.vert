#version 450
/* gpu-scene-vk.h: draw 0: a bumpy ball of 16 x 16 x 2 triangles at obj.xyz, 1: the full screen */
layout(push_constant) uniform P { vec4 obj; vec4 view; int kind, n, frame, shift; };
layout(location = 0) out vec2 uv;
layout(location = 1) out vec3 normal;
void main()
{
    if (kind > 1) { uv = vec2(gl_VertexIndex == 1 ? 2 : 0, gl_VertexIndex == 2 ? 2 : 0); normal = vec3(0); gl_Position = vec4(uv * 2 - 1, 0, 1); return; }
    int c = gl_VertexIndex % 6, q = gl_VertexIndex / 6;
    ivec2 g = ivec2(q % 16, q / 16) + ivec2(c == 1 || c == 3 || c == 4, c == 2 || c == 4 || c == 5);
    float a = g.x * 0.392699, b = g.y * 0.19635;
    normal = vec3(cos(a) * sin(b), cos(b), sin(a) * sin(b));
    uv = normal.xy * 2 + obj.xy;
    vec3 w = normal * obj.w * (1 + 0.1 * sin(9 * normal.x + obj.x)) + obj.xyz;
    float z = w.z + 6;
    gl_Position = kind == 0 ? vec4(w.xz * view.x, w.y * 0.1 + 0.5, 1) : vec4(w.x * 1.2, w.y * 2.1, z * 1.02 - 0.2, z);
}
