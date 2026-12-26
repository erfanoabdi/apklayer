/* A game's frame as GPU work, for the frame generation tests (framegen-client.c, gpu-load.c): the render passes of a deferred renderer, each into its own
 * target and with a draw call an object, where gpu-burn.h is one kind of pass. A frame at 1920x1080:
 *   3 shadow maps (2048x2048, every object), geometry (2 colour targets and depth, every object), occlusion (half size) and its blur, lighting (every light, the
 *   shadow maps filtered), smoke (blended quads), bloom (4 down, 4 up), and the last pass, the caller's: scene_picture is its input.
 * k is the amount of work (objects, occlusion samples, lights); scene_fit() finds the k of a frame time. Nothing is flushed here: where a frame is cut into
 * submissions is the driver's choice, as with a game. GLES 3, current context. */
#ifndef APKLAYER_GPU_SCENE_H
#define APKLAYER_GPU_SCENE_H
#include <GLES3/gl3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define SC_W 1920
#define SC_H 1080
#define SC_MAP 2048
#define SC_PASSES 6
static const char *const scene_pass_name[SC_PASSES] = { "shadows", "geometry", "occlusion", "lighting", "smoke", "bloom" };
struct scene {
    GLuint shadow, geom, ao, blur, light, smoke, half;                    /* programs */
    GLuint map[3], map_f[3], albedo, normal, depth, geom_f, occ[2], occ_f[2], hdr, hdr_f, smoke_f, bloom[5], bloom_f[5], texture;
    GLuint mesh, empty;
    int indices, vertices;
};

static const char *SC_QUAD = "#version 300 es\nout vec2 uv; void main() { uv = vec2(gl_VertexID == 1 ? 2.0 : 0.0, gl_VertexID == 2 ? 2.0 : 0.0); gl_Position = vec4(uv * 2.0 - 1.0, 0.0, 1.0); }\n";
/* an object: a bumpy ball at obj.xyz of size obj.w, seen from above for a shadow map, else by the camera */
static const char *SC_MESH = "#version 300 es\nlayout(location = 0) in vec3 p; uniform vec4 obj; uniform vec4 view; out vec3 n; out vec2 uv;\n"
    "void main() { n = normalize(p); uv = p.xy * 2.0 + obj.xy; vec3 w = p * obj.w * (1.0 + 0.1 * sin(9.0 * p.x + obj.x)) + obj.xyz;\n"
    "    if (view.w > 0.0) gl_Position = vec4(w.xz * view.w + view.xy, w.y * 0.1, 1.0);\n"
    "    else { float z = w.z + 6.0; gl_Position = vec4(w.x * 1.2, w.y * 2.1, (z * 1.02 - 0.2), z); } }\n";
static const char *SC_HEAD = "#version 300 es\nprecision highp float; precision highp sampler2D; precision highp sampler2DShadow; in vec2 uv; out vec4 color;\n";
static const char *SC_NONE = "#version 300 es\nvoid main() {}\n";
static const char *SC_GEOM = "#version 300 es\nprecision highp float; in vec3 n; in vec2 uv; uniform sampler2D tex; layout(location = 0) out vec4 a; layout(location = 1) out vec4 b;\n"
    "void main() { vec4 c = texture(tex, uv) * 0.5 + texture(tex, uv * 3.7) * 0.3 + texture(tex, uv * 11.0) * 0.2; vec3 d = texture(tex, uv * 5.0).xyz - 0.5;\n"
    "    a = c; b = vec4(normalize(n + d * 0.4) * 0.5 + 0.5, c.x); }\n";
static const char *SC_AO = "uniform sampler2D t0; uniform sampler2D t1; uniform int n;\n"
    "void main() { float d = texture(t0, uv).x, o = 0.0; vec3 m = texture(t1, uv).xyz - 0.5; float r = fract(sin(dot(gl_FragCoord.xy, vec2(12.99, 78.23))) * 43758.5) * 6.28;\n"
    "    for (int i = 0; i < n; i++) { float f = float(i) + 0.5, a = r + f * 2.4; vec2 q = vec2(cos(a), sin(a)) * sqrt(f / float(n)) * 0.03; o += step(texture(t0, uv + q + m.xy * 0.002).x, d - 0.0005); }\n"
    "    color = vec4(1.0 - o / float(n)); }\n";
static const char *SC_BLUR = "uniform sampler2D t0;\nvoid main() { vec4 s = vec4(0.0); vec2 p = 1.0 / vec2(textureSize(t0, 0)); for (int y = -2; y < 2; y++) for (int x = -2; x < 2; x++) s += texture(t0, uv + (vec2(x, y) + 0.5) * p); color = s / 16.0; }\n";
static const char *SC_LIGHT = "uniform sampler2D t0; uniform sampler2D t1; uniform sampler2D t2; uniform sampler2D t3; uniform sampler2DShadow m0; uniform sampler2DShadow m1; uniform sampler2DShadow m2; uniform int n; uniform float at;\n"
    "void main() { vec3 a = texture(t0, uv).xyz, m = normalize(texture(t1, uv).xyz - 0.5); float z = texture(t2, uv).x, s = 0.0; vec3 p = vec3(uv * 2.0 - 1.0, z) * 4.0, c = a * 0.1;\n"
    "    for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec3 q = vec3(p.xz * 0.1 + 0.5 + vec2(x, y) * 0.0005, 0.5); s += texture(m0, q) + texture(m1, q * vec3(0.7, 0.7, 1.0)) + texture(m2, q * vec3(0.4, 0.4, 1.0)); }\n"
    "    for (int i = 0; i < n; i++) { float f = float(i) * 1.7 + at; vec3 l = vec3(sin(f) * 4.0, cos(f * 1.3) * 3.0, sin(f * 0.7) * 3.0) - p, h = normalize(l + vec3(0.0, 0.0, 1.0)); float d = dot(l, l);\n"
    "        c += a * (max(dot(m, normalize(l)), 0.0) + pow(max(dot(m, h), 0.0), 32.0)) / (1.0 + d) * (0.5 + 0.5 * vec3(sin(f), cos(f), 0.5)); }\n"
    "    color = vec4(c * (0.3 + s / 27.0) * texture(t3, uv).x, 1.0); }\n";
static const char *SC_PUFF = "#version 300 es\nuniform vec4 obj; out vec2 uv; void main() { uv = vec2(gl_VertexID & 1, gl_VertexID >> 1); gl_Position = vec4((uv - 0.5) * obj.w + obj.xy, 0.5, 1.0); }\n";
static const char *SC_SMOKE = "uniform sampler2D t0;\nvoid main() { float d = length(uv - 0.5) * 2.0; color = vec4(texture(t0, uv).xyz * 0.4 + 0.2, 0.15 * max(1.0 - d, 0.0) * texture(t0, uv * 2.0).x); }\n";

static double scene_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

/* head: the common start of a full-screen pass's shader goes before fs. Its samplers get units by their names' order in the list below */
static GLuint scene_program(const char *vs, const char *fs, int head)
{
    static const char *const unit[8] = { "t0", "t1", "t2", "t3", "m0", "m1", "m2", "tex" };
    const char *src[2] = { head ? SC_HEAD : fs, fs };
    GLuint p = glCreateProgram();
    GLint ok = 0;
    for (int i = 0; i < 2; i++) {
        GLuint s = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(s, i && head ? 2 : 1, i ? src : &vs, NULL);
        glCompileShader(s);
        glAttachShader(p, s);
    }
    glLinkProgram(p);
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) { char log[1024]; glGetProgramInfoLog(p, sizeof log, NULL, log); printf("error scene shader %s\n", log); return 0; }
    glUseProgram(p);
    for (int i = 0; i < 8; i++) glUniform1i(glGetUniformLocation(p, unit[i]), i == 7 ? 0 : i);
    return p;
}

static GLuint scene_tex(GLenum format, int w, int h, int levels)
{
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexStorage2D(GL_TEXTURE_2D, levels, format, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, levels > 1 ? GL_LINEAR_MIPMAP_LINEAR : format == GL_DEPTH_COMPONENT24 ? GL_NEAREST : GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, format == GL_DEPTH_COMPONENT24 ? GL_NEAREST : GL_LINEAR);
    return t;
}

static GLuint scene_fbo(GLuint c0, GLuint c1, GLuint depth)
{
    GLuint f;
    glGenFramebuffers(1, &f);
    glBindFramebuffer(GL_FRAMEBUFFER, f);
    if (c0) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, c0, 0);
    if (c1) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, c1, 0);
    if (depth) glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, depth, 0);
    glDrawBuffers(c1 ? 2 : 1, (GLenum[]){ c0 ? GL_COLOR_ATTACHMENT0 : GL_NONE, GL_COLOR_ATTACHMENT1 });
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? f : 0;
}

static int scene_init(struct scene *s)
{
    int ok = (s->shadow = scene_program(SC_MESH, SC_NONE, 0)) && (s->geom = scene_program(SC_MESH, SC_GEOM, 0)) && (s->ao = scene_program(SC_QUAD, SC_AO, 1))
        && (s->blur = scene_program(SC_QUAD, SC_BLUR, 1)) && (s->light = scene_program(SC_QUAD, SC_LIGHT, 1)) && (s->smoke = scene_program(SC_PUFF, SC_SMOKE, 1));
    if (!ok) return -1;
    for (int i = 0; i < 3; i++) {
        s->map[i] = scene_tex(GL_DEPTH_COMPONENT24, SC_MAP, SC_MAP, 1);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
        ok = ok && (s->map_f[i] = scene_fbo(0, 0, s->map[i]));
    }
    s->albedo = scene_tex(GL_RGBA8, SC_W, SC_H, 1); s->normal = scene_tex(GL_RGB10_A2, SC_W, SC_H, 1); s->depth = scene_tex(GL_DEPTH_COMPONENT24, SC_W, SC_H, 1);
    s->hdr = scene_tex(GL_RGBA16F, SC_W, SC_H, 1);
    ok = ok && (s->geom_f = scene_fbo(s->albedo, s->normal, s->depth)) && (s->hdr_f = scene_fbo(s->hdr, 0, 0)) && (s->smoke_f = scene_fbo(s->hdr, 0, s->depth));
    for (int i = 0; i < 2; i++) { s->occ[i] = scene_tex(GL_RGBA8, SC_W / 2, SC_H / 2, 1); ok = ok && (s->occ_f[i] = scene_fbo(s->occ[i], 0, 0)); }
    for (int i = 0; i < 5; i++) { s->bloom[i] = scene_tex(GL_RGBA16F, SC_W >> (i + 1), SC_H >> (i + 1), 1); ok = ok && (s->bloom_f[i] = scene_fbo(s->bloom[i], 0, 0)); }
    static unsigned char noise[512 * 512 * 4];
    for (unsigned i = 0, r = 1; i < sizeof noise; i++) { r = r * 1103515245u + 12345u; noise[i] = (unsigned char)(r >> 16); }
    s->texture = scene_tex(GL_RGBA8, 512, 512, 10);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 512, 512, GL_RGBA, GL_UNSIGNED_BYTE, noise);
    glGenerateMipmap(GL_TEXTURE_2D);
    enum { U = 48, V = 24 };  /* a ball: 2208 triangles */
    static float at[(U + 1) * (V + 1)][3];
    static unsigned short ix[U * V * 6];
    for (int v = 0; v <= V; v++) for (int u = 0; u <= U; u++) {
        double a = u * 2 * M_PI / U, b = v * M_PI / V;
        float *p = at[v * (U + 1) + u];
        p[0] = (float)(cos(a) * sin(b)); p[1] = (float)cos(b); p[2] = (float)(sin(a) * sin(b));
        if (u < U && v < V) {
            unsigned short *q = &ix[(v * U + u) * 6], c = (unsigned short)(v * (U + 1) + u), d = (unsigned short)(c + U + 1);
            q[0] = c; q[1] = d; q[2] = q[3] = (unsigned short)(c + 1); q[4] = d; q[5] = (unsigned short)(d + 1);
        }
    }
    s->indices = U * V * 6;
    GLuint b[2];
    glGenVertexArrays(1, &s->empty); glGenVertexArrays(1, &s->mesh); glGenBuffers(2, b);
    glBindVertexArray(s->mesh);
    glBindBuffer(GL_ARRAY_BUFFER, b[0]); glBufferData(GL_ARRAY_BUFFER, sizeof at, at, GL_STATIC_DRAW);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, b[1]); glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof ix, ix, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 0, NULL);
    glBindVertexArray(0);
    return ok && glGetError() == GL_NO_ERROR ? 0 : -1;
}

static void scene_bind(int unit, GLuint tex) { glActiveTexture(GL_TEXTURE0 + (GLenum)unit); glBindTexture(GL_TEXTURE_2D, tex); glActiveTexture(GL_TEXTURE0); }
static void scene_quad(GLuint fbo, int w, int h, GLuint program, GLuint in)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo); glViewport(0, 0, w, h); glUseProgram(program);
    if (in) scene_bind(0, in);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* every object, a draw call each with its own uniform */
static void scene_objects(const struct scene *s, GLuint program, int n, int frame, const float view[4])
{
    glUseProgram(program);
    const GLint obj = glGetUniformLocation(program, "obj");
    glUniform4fv(glGetUniformLocation(program, "view"), 1, view);
    for (int i = 0; i < n; i++) {
        double a = i * 2.4 + frame * 0.01;
        glUniform4f(obj, (float)(sin(a) * (1 + i % 7)), (float)(cos(a * 1.3) * 2.5), (float)(sin(a * 0.7) * 3 + 1), 0.4f + 0.1f * (float)(i % 5));
        glDrawElements(GL_TRIANGLES, s->indices, GL_UNSIGNED_SHORT, NULL);
    }
}

/* the passes of one frame; ms: each one's time from its start to the GPU's end of it (it waits for the GPU then), or NULL */
static void scene_draw(const struct scene *s, double k, int frame, double ms[SC_PASSES])
{
    const int objects = (int)(60 * k) + 20, samples = (int)(12 * k) + 4, lights = (int)(24 * k) + 4;
    double t = ms ? scene_now() : 0;
#define SC_END(i) do { if (ms) { glFinish(); double e = scene_now(); ms[i] = (e - t) * 1000; t = e; } } while (0)
    glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE); glDepthFunc(GL_LEQUAL);
    glBindVertexArray(s->mesh);
    for (int i = 0; i < 3; i++) {
        glBindFramebuffer(GL_FRAMEBUFFER, s->map_f[i]); glViewport(0, 0, SC_MAP, SC_MAP); glClear(GL_DEPTH_BUFFER_BIT);
        scene_objects(s, s->shadow, objects, frame, (float[4]){ 0, 0, 0, 0.12f * (float)(1 + i) });
    }
    SC_END(0);
    glBindFramebuffer(GL_FRAMEBUFFER, s->geom_f); glViewport(0, 0, SC_W, SC_H); glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    scene_bind(0, s->texture);
    scene_objects(s, s->geom, objects, frame, (float[4]){ 0, 0, 0, 0 });
    SC_END(1);
    glDisable(GL_DEPTH_TEST);
    glBindVertexArray(s->empty);
    glUseProgram(s->ao); glUniform1i(glGetUniformLocation(s->ao, "n"), samples);
    scene_bind(1, s->normal);
    scene_quad(s->occ_f[0], SC_W / 2, SC_H / 2, s->ao, s->depth);
    scene_quad(s->occ_f[1], SC_W / 2, SC_H / 2, s->blur, s->occ[0]);
    SC_END(2);
    glUseProgram(s->light); glUniform1i(glGetUniformLocation(s->light, "n"), lights); glUniform1f(glGetUniformLocation(s->light, "at"), (float)frame * 0.02f);
    scene_bind(2, s->depth); scene_bind(3, s->occ[1]);
    for (int i = 0; i < 3; i++) scene_bind(4 + i, s->map[i]);
    scene_quad(s->hdr_f, SC_W, SC_H, s->light, s->albedo);
    SC_END(3);
    for (int i = 1; i < 7; i++) scene_bind(i, 0);
    glEnable(GL_BLEND); glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA); glEnable(GL_DEPTH_TEST); glDepthMask(GL_FALSE);
    glBindFramebuffer(GL_FRAMEBUFFER, s->smoke_f); glUseProgram(s->smoke); scene_bind(0, s->texture);
    const GLint obj = glGetUniformLocation(s->smoke, "obj");
    for (int i = 0; i < 40; i++) { glUniform4f(obj, (float)sin(i * 1.9 + frame * 0.01), (float)cos(i * 2.7), 0, 0.8f); glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); }
    glDisable(GL_BLEND); glDisable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
    SC_END(4);
    for (int i = 0; i < 5; i++) scene_quad(s->bloom_f[i], SC_W >> (i + 1), SC_H >> (i + 1), s->blur, i ? s->bloom[i - 1] : s->hdr);
    for (int i = 3; i >= 0; i--) scene_quad(s->bloom_f[i], SC_W >> (i + 1), SC_H >> (i + 1), s->blur, s->bloom[i + 1]);
    SC_END(5);
#undef SC_END
}

/* a frame's time at k: the median of 5, on an idle GPU */
static __attribute__((unused)) double scene_time(void *scene, double k)
{
    const struct scene *s = scene;
    double v[5];
    for (int i = 0; i < 5; i++) {
        double a = scene_now(); scene_draw(s, k, i, NULL); glFinish(); a = (scene_now() - a) * 1000;
        int j = i;
        for (; j && v[j - 1] > a; j--) v[j] = v[j - 1];
        v[j] = a;
    }
    return v[2];
}

/* the k whose frame takes ms by time(s, k), scene_time or vks_time (0: even the least takes longer) */
static __attribute__((unused)) double scene_fit(double (*time)(void *, double), void *s, double ms)
{
    double t0 = scene_now(), lo = 0, hi = 4;
    while (scene_now() - t0 < 0.5) time(s, 4);  /* the clock is up then */
    if (time(s, 0) > ms) return 0;
    while (hi < 4000 && time(s, hi) < ms) { lo = hi; hi *= 2; }
    for (int i = 0; i < 7; i++) { double m = (lo + hi) / 2; if (time(s, m) < ms) lo = m; else hi = m; }
    return (lo + hi) / 2;
}
#endif
