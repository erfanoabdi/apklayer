/* The temporal stabiliser of the render filter (GLES backend; apklayer patch, not AMD's). The app's frames come without motion vectors, so the previous output is blended into this
 * one by two rules, and the history is clamped to the min/max of this frame's 3x3 around the pixel, so changing content cannot trail:
 *  1. where the app's own pixels changed by less than a small tolerance (TOL0..TOL1 8 bit levels, the largest per-channel change over the four source texels round the pixel; weight W
 *     at the low end, fading to 0 at the high one): calms low-contrast detail (foliage, grass, dithering, +-2 LSB noise);
 *  2. where the pixel OSCILLATES: a per-pixel counter (FLIP_ADD per hit, times DECAY per frame) counts the sign flips of the filtered picture's luma change (changes over FLIP_EPS only),
 *     each caused by a jump of the app's own texels (their change is JUMP0..JUMP1 of the range of the 2x2 texels: aliased point sampling, not a smooth sub-pixel pan). A thin high-contrast
 *     line or hair that crawls with the camera flips back and forth within a few frames; real motion changes the pixel one way and does not come back, and a smooth picture does not
 *     jump. Where the counter (max over the 3x3) is over OSC0..OSC1 the weight is WO, faded out by the last big luma change of the pixel (CH0..CH1).
 * A moving edge, text and scrolling are not touched (tests/vm/shimmer.py, tests/vm/ghost.py, docs/FILTER-EVAL.md "Shimmer"). The Vulkan backend has none.
 * On an OpenGL ES 3 context the same math runs in two output-sized passes instead of four (GLSL ES 3.00, two colour outputs): the counter pass writes the filtered picture too,
 * the blend writes the output and the next history (the history alternates, so no pass reads what it writes), and the counter is an R8 target: about half the memory traffic,
 * the same pixels. APKLAYER_SHARPEN_TEMPORAL=es2 keeps the four passes (a test knob). */
#include "sharpen_temporal.h"

#include <GLES2/gl2ext.h>
#include <GLES3/gl3.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

#define EXT "#extension GL_OES_EGL_image_external : require\n"
#define LUMA "float L(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n"
/* the jump of the app's texels round the pixel: ds = largest change since the last frame, rg = largest range of the four now (shared by the shaders; T: the texture function) */
#define TEXELS_(T) \
    "  vec2 f = floor(uv * sz - 0.5); float ds = 0.0; vec3 tn = vec3(1.0), tx = vec3(0.0);\n" \
    "  for (int j = 0; j < 2; j++) for (int i = 0; i < 2; i++) { vec2 q = (f + vec2(float(i), float(j)) + 0.5) / sz; vec3 s = " T "(src, q).rgb; vec3 a = abs(s - " T "(prv, q).rgb);\n" \
    "    ds = max(ds, max(a.r, max(a.g, a.b))); tn = min(tn, s); tx = max(tx, s); }\n" \
    "  vec3 r = tx - tn; float rg = max(r.r, max(r.g, r.b));\n"
#define TEXELS TEXELS_("texture2D")
/* the constants of the counter and of the blend (both shader versions) */
#define K_OSC "const float FLIP_EPS = 0.07, FLIP_ADD = 0.3, DECAY = 0.9, JUMP0 = 0.5, JUMP1 = 0.9;\n"
#define K_TMP "const float TOL0 = 10.0, TOL1 = 30.0, W = 0.5, WO = 0.7, OSC0 = 0.25, OSC1 = 0.5, CH0 = 0.1, CH1 = 0.4;\n"

static const char *FS_COPYX =
    EXT "precision highp float;\n"
    "uniform samplerExternalOES tex; varying vec2 uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(tex, uv).rgb, 1.0); }\n";
static const char *FS_BLIT =
    "precision highp float;\n"
    "uniform sampler2D tex; varying vec2 uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(tex, uv).rgb, 1.0); }\n";
/* the filtered picture of this frame: (colour, the last luma change over FLIP_EPS, held; 0.5 + x / 2) */
static const char *FS_RAW =
    "precision highp float;\n"
    "uniform sampler2D cur, rawp; varying vec2 uv;\n" LUMA
    "const float FLIP_EPS = 0.07;\n"
    "void main() { vec3 c = texture2D(cur, uv).rgb; vec4 rp = texture2D(rawp, uv); float d = L(c) - L(rp.rgb), dp = (rp.a - 0.5) * 2.0;\n"
    "  if (abs(d) > FLIP_EPS) dp = d; gl_FragColor = vec4(c, clamp(0.5 + 0.5 * dp, 0.0, 1.0)); }\n";
/* the oscillation counter */
static const char *FS_OSC =
    EXT "precision highp float;\n"
    "uniform sampler2D cur, rawp, oscp, prv; uniform samplerExternalOES src; uniform vec2 sz; varying vec2 uv;\n" LUMA
    K_OSC
    "void main() {\n"
    "  vec4 rp = texture2D(rawp, uv);\n"
    "  float d = L(texture2D(cur, uv).rgb) - L(rp.rgb), dp = (rp.a - 0.5) * 2.0;\n"
    "  float flip = (abs(d) > FLIP_EPS && abs(dp) > FLIP_EPS && d * dp < 0.0) ? 1.0 : 0.0;\n"
    "  if (flip > 0.0) {\n"
    TEXELS
    "    flip *= smoothstep(JUMP0, JUMP1, ds / max(rg, 0.04));\n"
    "  }\n"
    "  gl_FragColor = vec4(min(texture2D(oscp, uv).r * DECAY + flip * FLIP_ADD, 1.0), 0.0, 0.0, 1.0);\n"
    "}\n";
static const char *FS_TMP =
    EXT "precision highp float;\n"
    "uniform sampler2D cur, hist, prv, osc; uniform samplerExternalOES src; uniform vec2 px, sz; varying vec2 uv;\n"
    K_TMP
    "void main() {\n"
    "  vec4 cc = texture2D(cur, uv); vec3 c = cc.rgb, mn = c, mx = c; float o = 0.0;\n"
    "  for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) { vec2 u = uv + vec2(float(i), float(j)) * px; vec3 q = texture2D(cur, u).rgb; mn = min(mn, q); mx = max(mx, q); o = max(o, texture2D(osc, u).r); }\n"
    TEXELS
    "  float w = W * (1.0 - smoothstep(TOL0, TOL1, ds * 255.0));\n"
    "  float ch = abs(cc.a - 0.5) * 2.0;\n"  /* alpha of the filtered picture = the last luma change over FLIP_EPS, held */
    "  w = max(w, WO * smoothstep(OSC0, OSC1, o) * (1.0 - smoothstep(CH0, CH1, ch)));\n"
    "  gl_FragColor = vec4(mix(c, clamp(texture2D(hist, uv).rgb, mn, mx), w), 1.0);\n"
    "}\n";

/* GLSL ES 3.00: FS_RAW and FS_OSC in one pass (location 0 the counter, 1 the filtered picture), FS_TMP writing the history beside the output; the same math as above */
#define EXT3 "#version 300 es\n#extension GL_OES_EGL_image_external_essl3 : require\n"
static const char *VS3 = "#version 300 es\nin vec2 p; out vec2 uv; void main() { uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }";
/* the counter pass without its source of c, this frame's filtered colour: FS_OSC3 reads it, the fused pass (tmpl_fuse) computes it with RCAS */
#define OSC3_DECL \
    "uniform sampler2D rawp, oscp, prv; uniform samplerExternalOES src; uniform vec2 sz;\n" \
    "layout(location = 0) out vec4 o_cnt; layout(location = 1) out vec4 o_raw;\n" \
    "float Y(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }\n" K_OSC
#define OSC3_MAIN \
    "  vec4 rp = texture(rawp, uv);\n" \
    "  float d = Y(c) - Y(rp.rgb), dp = (rp.a - 0.5) * 2.0;\n" \
    "  float flip = (abs(d) > FLIP_EPS && abs(dp) > FLIP_EPS && d * dp < 0.0) ? 1.0 : 0.0;\n" \
    "  if (flip > 0.0) {\n" \
    TEXELS_("texture") \
    "    flip *= smoothstep(JUMP0, JUMP1, ds / max(rg, 0.04));\n" \
    "  }\n" \
    "  o_cnt = vec4(min(texture(oscp, uv).r * DECAY + flip * FLIP_ADD, 1.0), 0.0, 0.0, 1.0);\n" \
    "  if (abs(d) > FLIP_EPS) dp = d;\n" \
    "  o_raw = vec4(cw, clamp(0.5 + 0.5 * dp, 0.0, 1.0));\n" \
    "}\n"
static const char *FS_OSC3 =
    EXT3 "precision highp float;\n"
    "uniform sampler2D cur; in vec2 uv;\n" OSC3_DECL
    "void main() {\n"
    "  vec3 c = texture(cur, uv).rgb, cw = c;\n"
    OSC3_MAIN;
static const char *FS_TMP3 =
    EXT3 "precision highp float;\n"
    "uniform sampler2D cur, hist, prv, osc; uniform samplerExternalOES src; uniform vec2 px, sz; in vec2 uv;\n"
    "layout(location = 0) out vec4 o_out; layout(location = 1) out vec4 o_hist;\n" K_TMP
    "void main() {\n"
    "  vec4 cc = texture(cur, uv); vec3 c = cc.rgb, mn = c, mx = c; float o = 0.0;\n"
    "  for (int j = -1; j <= 1; j++) for (int i = -1; i <= 1; i++) { vec2 u = uv + vec2(float(i), float(j)) * px; vec3 q = texture(cur, u).rgb; mn = min(mn, q); mx = max(mx, q); o = max(o, texture(osc, u).r); }\n"
    TEXELS_("texture")
    "  float w = W * (1.0 - smoothstep(TOL0, TOL1, ds * 255.0));\n"
    "  float ch = abs(cc.a - 0.5) * 2.0;\n"
    "  w = max(w, WO * smoothstep(OSC0, OSC1, o) * (1.0 - smoothstep(CH0, CH1, ch)));\n"
    "  o_out = vec4(mix(c, clamp(texture(hist, uv).rgb, mn, mx), w), 1.0); o_hist = o_out;\n"
    "}\n";

struct tmpl {
    GLenum tgt;  /* the source's target: GL_TEXTURE_EXTERNAL_OES (the app's buffer) or GL_TEXTURE_2D (the neural pass's snapshot) */
    GLuint tmp, copyx, blit, raw, osc;
    GLuint osc3, tmp3, mrt[2];  /* the ES 3 passes (0: the four-pass path) and their two-target framebuffers (made on first use) */
    GLuint osc3r;               /* the counter pass with RCAS in it (tmpl_fuse; 0: none) */
    struct rt cur[2], cnt[2], hist[2], prev;  /* the filtered pictures (this frame's, the last), the oscillation counters and the last outputs (ES 3; else hist[0]), alternating; the last source */
    int ok, flip, sw, sh;
    float sharp;
};

/* the shader with a plain sampler2D for the source (no external-image extension) */
static GLuint mk(GLuint (*prog)(const char *fs), const char *fs, int s2d)
{
    if (!s2d) return prog(fs);
    static const char ext[] = "#extension GL_OES_EGL_image_external : require\n", ext3[] = "#extension GL_OES_EGL_image_external_essl3 : require\n", from[] = "samplerExternalOES";
    char *o = malloc(strlen(fs) + 64), *w = o;
    if (!o) return 0;
    for (const char *r = fs; *r;) {
        if (!strncmp(r, ext, sizeof ext - 1)) r += sizeof ext - 1;
        else if (!strncmp(r, ext3, sizeof ext3 - 1)) r += sizeof ext3 - 1;
        else if (!strncmp(r, from, sizeof from - 1)) { w += sprintf(w, "sampler2D"); r += sizeof from - 1; }
        else *w++ = *r++;
    }
    *w = 0;
    GLuint g = prog(o);
    free(o);
    return g;
}

/* a GLSL ES 3.00 shader and program (sharpen.c's builder links its ES 1.00 vertex shader); 0 when it does not build */
static GLuint sh3(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (ok) return s;
    char log[512];
    glGetShaderInfoLog(s, sizeof log, NULL, log);
    fprintf(stderr, "[sharpen] temporal pass, ES 3 shader: %s\n", log);
    glDeleteShader(s);
    return 0;
}

static GLuint prog3(const char *fs)
{
    GLuint v = sh3(GL_VERTEX_SHADER, VS3), f = v ? sh3(GL_FRAGMENT_SHADER, fs) : 0, p = 0;
    if (f) {
        GLint ok = 0;
        p = glCreateProgram();
        glAttachShader(p, v);
        glAttachShader(p, f);
        glBindAttribLocation(p, 0, "p");
        glLinkProgram(p);
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(p); p = 0; }
    }
    if (v) glDeleteShader(v);
    if (f) glDeleteShader(f);
    return p;
}

struct tmpl *tmpl_create(GLuint (*prog)(const char *fs), int src2d)
{
    struct tmpl *t = calloc(1, sizeof *t);
    if (!t) return NULL;
    t->tgt = src2d ? GL_TEXTURE_2D : GL_TEXTURE_EXTERNAL_OES;
    t->tmp = mk(prog, FS_TMP, src2d); t->copyx = mk(prog, FS_COPYX, src2d); t->blit = prog(FS_BLIT); t->raw = prog(FS_RAW); t->osc = mk(prog, FS_OSC, src2d);
    if (!t->tmp || !t->copyx || !t->blit || !t->raw || !t->osc) { free(t); return NULL; }
    const char *v = (const char *)glGetString(GL_VERSION), *x = (const char *)glGetString(GL_EXTENSIONS), *e = getenv("APKLAYER_SHARPEN_TEMPORAL");
    if (v && !strncmp(v, "OpenGL ES 3.", 12) && (src2d || (x && strstr(x, "GL_OES_EGL_image_external_essl3"))) && !(e && !strcmp(e, "es2"))) {
        t->osc3 = mk(prog3, FS_OSC3, src2d); t->tmp3 = mk(prog3, FS_TMP3, src2d);
        if (!t->osc3 || !t->tmp3) t->osc3 = t->tmp3 = 0;  /* the four passes then */
    }
    return t;
}

/* s with every `from` replaced by `to` (malloc'd; s freed) */
static char *subst(char *s, const char *from, const char *to)
{
    if (!s) return NULL;
    size_t n = 0, lf = strlen(from), lt = strlen(to);
    for (const char *p = s; (p = strstr(p, from)); p += lf) n++;
    char *o = malloc(strlen(s) + n * (lt > lf ? lt - lf : 0) + 1), *w = o;
    if (o) {
        for (const char *p = s, *q; ; p = q + lf) {
            if (!(q = strstr(p, from))) { strcpy(w, p); break; }
            memcpy(w, p, (size_t)(q - p)); w += q - p;
            memcpy(w, to, lt); w += lt;
        }
    }
    free(s);
    return o;
}

void tmpl_fuse(struct tmpl *t, const char *fs_cas)
{
    const char *e = getenv("APKLAYER_SHARPEN_FUSE");
    if (!t || !t->osc3 || (e && !strcmp(e, "0"))) return;
    char *c = subst(strdup(fs_cas), "varying highp vec2 uv;", "in highp vec2 uv;");
    c = subst(subst(subst(c, "texture2D(", "texture("), "gl_FragColor", "rcas_c"), "void main()", "void rcas_main()");
    static const char head[] = EXT3 "highp vec4 rcas_c;\n",
        tail[] = "precision highp float;\n" OSC3_DECL "void main() {\n  rcas_main();\n  vec3 c = floor(rcas_c.rgb * 255.0 + 0.5) / 255.0, cw = rcas_c.rgb;\n" OSC3_MAIN;  /* c: as the 8 bit output slot held it (exact rounding; NVIDIA rounds a little differently), cw: the RGBA8 target rounds it as the slot did */
    char *f = c ? malloc(sizeof head + strlen(c) + sizeof tail) : NULL;
    if (f) { strcpy(f, head); strcat(f, c); strcat(f, tail); t->osc3r = mk(prog3, f, t->tgt == GL_TEXTURE_2D); }
    free(c); free(f);
    if (!t->osc3r) fprintf(stderr, "[sharpen] temporal pass: RCAS in the counter pass did not build: separate passes\n");
}

void tmpl_drop(struct tmpl *t)
{
    if (!t) return;
    struct rt *r[] = { &t->cur[0], &t->cur[1], &t->cnt[0], &t->cnt[1], &t->hist[0], &t->hist[1], &t->prev };
    for (int i = 0; i < 7; i++) {
        if (r[i]->fbo) glDeleteFramebuffers(1, &r[i]->fbo);
        if (r[i]->tex) glDeleteTextures(1, &r[i]->tex);
        memset(r[i], 0, sizeof *r[i]);
    }
    if (t->mrt[0]) glDeleteFramebuffers(2, t->mrt);  /* they keep the textures above alive as attachments */
    t->mrt[0] = t->mrt[1] = 0;
    t->ok = 0;
}

void tmpl_free(struct tmpl *t) { free(t); }

static void draw(GLuint prog, GLuint vbo, GLuint fbo, int w, int h)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glUseProgram(prog);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void bind(int unit, GLenum target, GLuint tex)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(target, tex);
}

static void uni1i(GLuint prog, const char *name, int v) { glUniform1i(glGetUniformLocation(prog, name), v); }

/* the counter as an R8 target (ES 3): the same 8 bit value as the red channel of an RGBA8 one, a quarter of the traffic */
static GLuint r8_ensure(struct rt *r, int w, int h)
{
    if (r->w == w && r->h == h) return r->fbo;
    if (r->fbo) glDeleteFramebuffers(1, &r->fbo);
    if (r->tex) glDeleteTextures(1, &r->tex);
    r->fbo = r->tex = 0; r->w = r->h = 0;
    glGenTextures(1, &r->tex);
    glBindTexture(GL_TEXTURE_2D, r->tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R8, w, h);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &r->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return 0;
    r->w = w; r->h = h;
    return r->fbo;
}

/* framebuffer k with two colour targets, attached on every call (the output slot's texture changes between calls); 0 when it is incomplete */
static GLuint mrt(struct tmpl *t, int k, GLuint a0, GLuint a1)
{
    static const GLenum bufs[] = { GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1 };
    if (!t->mrt[0]) glGenFramebuffers(2, t->mrt);
    glBindFramebuffer(GL_FRAMEBUFFER, t->mrt[k]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, a0, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, a1, 0);
    glDrawBuffers(2, bufs);
    return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? t->mrt[k] : 0;
}

/* the ES 3 frame ([a] the last, [b] this one): the counter and the filtered picture in one pass, then the blend into the output and the next history. 0: a framebuffer is
 * incomplete, nothing drawn. cas: RCAS's input (the EASU picture), RCAS then runs in the counter pass (osc3r) and the output slot holds nothing before */
static int run3(struct tmpl *t, GLuint vbo, GLuint out_tex, int ow, int oh, GLuint src, int sw, int sh, int a, int b, GLuint cas, float cas_sharp)
{
    GLuint f1 = mrt(t, 0, t->cnt[b].tex, t->cur[b].tex), f2 = f1 ? mrt(t, 1, out_tex, t->hist[b].tex) : 0;
    if (!f2) return 0;
    bind(1, GL_TEXTURE_2D, t->cur[a].tex); bind(2, GL_TEXTURE_2D, t->cnt[a].tex); bind(3, GL_TEXTURE_2D, t->prev.tex); bind(4, t->tgt, src);
    GLuint p = cas ? t->osc3r : t->osc3;
    if (cas) bind(5, GL_TEXTURE_2D, cas);
    glUseProgram(p);
    uni1i(p, "cur", 0); uni1i(p, "rawp", 1); uni1i(p, "oscp", 2); uni1i(p, "prv", 3); uni1i(p, "src", 4); uni1i(p, "tex", 5);
    glUniform2f(glGetUniformLocation(p, "sz"), (float)sw, (float)sh);
    glUniform2f(glGetUniformLocation(p, "px"), 1.0f / (float)ow, 1.0f / (float)oh);
    glUniform1f(glGetUniformLocation(p, "sharp"), cas_sharp);
    draw(p, vbo, f1, ow, oh);
    bind(0, GL_TEXTURE_2D, t->cur[b].tex); bind(1, GL_TEXTURE_2D, t->hist[a].tex); bind(2, GL_TEXTURE_2D, t->prev.tex); bind(3, GL_TEXTURE_2D, t->cnt[b].tex);
    glUseProgram(t->tmp3);
    uni1i(t->tmp3, "cur", 0); uni1i(t->tmp3, "hist", 1); uni1i(t->tmp3, "prv", 2); uni1i(t->tmp3, "osc", 3); uni1i(t->tmp3, "src", 4);
    glUniform2f(glGetUniformLocation(t->tmp3, "px"), 1.0f / (float)ow, 1.0f / (float)oh);
    glUniform2f(glGetUniformLocation(t->tmp3, "sz"), (float)sw, (float)sh);
    draw(t->tmp3, vbo, f2, ow, oh);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, 0, 0);  /* the output slot is not held here when sharpen.c frees it */
    return 1;
}

int tmpl_run(struct tmpl *t, GLuint (*rt_ensure)(struct rt *, int, int), GLuint vbo, GLuint out_tex, GLuint out_fbo, int ow, int oh, GLuint src, int sw, int sh, float sharp,
             GLuint cas, float cas_sharp)
{
    if (!t) return cas ? -1 : 0;
    int es3 = t->osc3 != 0;
    if (t->hist[0].w != ow || t->hist[0].h != oh || t->sw != sw || t->sh != sh || t->sharp != sharp) t->ok = 0;
    if (cas && !(t->ok && es3 && t->osc3r)) return -1;  /* a restart reads the finished output: RCAS first */
    GLuint (*cnt_ensure)(struct rt *, int, int) = es3 ? r8_ensure : rt_ensure;
    if (!rt_ensure(&t->cur[0], ow, oh) || !rt_ensure(&t->cur[1], ow, oh) || !cnt_ensure(&t->cnt[0], ow, oh) || !cnt_ensure(&t->cnt[1], ow, oh) || !rt_ensure(&t->hist[0], ow, oh)
        || (es3 && !rt_ensure(&t->hist[1], ow, oh)) || !rt_ensure(&t->prev, sw, sh)) { t->ok = 0; return cas ? -1 : 0; }
    int a = t->flip, b = !a;  /* [a]: last frame's filtered picture, counter (and ES 3: output), [b]: this frame's */
    glDisable(GL_BLEND);
    bind(0, GL_TEXTURE_2D, out_tex);  /* the output as a texture: it is read below, so its filter must not use mipmaps */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    int hist_done = 0;  /* ES 3: the blend wrote the history */
    if (t->ok && es3) {
        if (run3(t, vbo, out_tex, ow, oh, src, sw, sh, a, b, cas, cas_sharp)) { t->flip = b; hist_done = 1; }
        else {  /* a framebuffer with two targets is incomplete: the four passes from now on (they take the R8 counters too), this frame a restart */
            fprintf(stderr, "[sharpen] temporal pass: two-target framebuffer incomplete, four passes\n");
            t->osc3 = 0; es3 = 0; t->ok = 0;
            if (cas) return -1;  /* the caller draws RCAS and calls again */
        }
    }
    if (!hist_done && t->ok) {
        bind(1, GL_TEXTURE_2D, t->cur[a].tex); bind(2, GL_TEXTURE_2D, t->cnt[a].tex); bind(3, GL_TEXTURE_2D, t->prev.tex); bind(4, t->tgt, src);
        glUseProgram(t->raw); uni1i(t->raw, "cur", 0); uni1i(t->raw, "rawp", 1);
        draw(t->raw, vbo, t->cur[b].fbo, ow, oh);
        glUseProgram(t->osc);
        uni1i(t->osc, "cur", 0); uni1i(t->osc, "rawp", 1); uni1i(t->osc, "oscp", 2); uni1i(t->osc, "prv", 3); uni1i(t->osc, "src", 4);
        glUniform2f(glGetUniformLocation(t->osc, "sz"), (float)sw, (float)sh);
        draw(t->osc, vbo, t->cnt[b].fbo, ow, oh);
        bind(0, GL_TEXTURE_2D, t->cur[b].tex); bind(1, GL_TEXTURE_2D, t->hist[0].tex); bind(2, GL_TEXTURE_2D, t->prev.tex); bind(3, GL_TEXTURE_2D, t->cnt[b].tex);
        glUseProgram(t->tmp);
        uni1i(t->tmp, "cur", 0); uni1i(t->tmp, "hist", 1); uni1i(t->tmp, "prv", 2); uni1i(t->tmp, "osc", 3); uni1i(t->tmp, "src", 4);
        glUniform2f(glGetUniformLocation(t->tmp, "px"), 1.0f / (float)ow, 1.0f / (float)oh);
        glUniform2f(glGetUniformLocation(t->tmp, "sz"), (float)sw, (float)sh);
        draw(t->tmp, vbo, out_fbo, ow, oh);
        t->flip = b;
    } else if (!hist_done) {  /* a restart (or an incomplete ES 3 framebuffer): this picture is the "last" one, no oscillation seen yet */
        bind(0, GL_TEXTURE_2D, out_tex);
        glUseProgram(t->blit); uni1i(t->blit, "tex", 0);
        draw(t->blit, vbo, t->cur[a].fbo, ow, oh);
        glBindFramebuffer(GL_FRAMEBUFFER, t->cnt[a].fbo); glClearColor(0, 0, 0, 1); glClear(GL_COLOR_BUFFER_BIT);
    }
    if (!hist_done) {  /* the history is this output (ES 3: [flip], read as [a] next time) */
        bind(0, GL_TEXTURE_2D, out_tex);
        glUseProgram(t->blit); uni1i(t->blit, "tex", 0);
        draw(t->blit, vbo, t->hist[es3 ? t->flip : 0].fbo, ow, oh);
    }
    bind(0, t->tgt, src);  /* the previous source this source */
    glUseProgram(t->copyx); uni1i(t->copyx, "tex", 0);
    draw(t->copyx, vbo, t->prev.fbo, sw, sh);
    glActiveTexture(GL_TEXTURE0);
    t->ok = 1; t->sw = sw; t->sh = sh; t->sharp = sharp;
    return 0;
}
