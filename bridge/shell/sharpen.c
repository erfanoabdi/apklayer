/* The upscale pass: see sharpen.h. EGL on the first render node that imports the app's dmabuf, then one GLES pass from the app's buffer into one of the
 * exportable dmabufs: SGSR 1 (sharpen_fast.h), or the neural upscaler; a source larger than the output is shrunk with an area filter and anti-aliased instead. */
#define _GNU_SOURCE
#include "sharpen.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <gbm.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "sharpen_down.h"
#include "sharpen_smaa.h"  /* struct rt, SMAA 1x */
#include "sharpen_cmaa.h"  /* CMAA2 (GLES 3.1 compute) */
#include "sharpen_temporal.h"  /* the temporal stabiliser (apklayer patch) */
#include "sharpen_nn.h"  /* the neural upscaler, waifu2x on compute (apklayer patch) */
#include "sharpen_flow.h"  /* motion-compensated frame generation (apklayer patch) */
#include "sharpen_gputime.h"  /* what framegen's pictures cost the GPU (apklayer patch) */
#ifdef HAVE_SHARPEN_ZFG
#include "sharpen_zfg.h"  /* frame generation by ZeroFG (apklayer patch) */
#endif

#include "sharpen_flow_enc.h"  /* ENC, GLOB: the motion pass's field, read by FS_ZCAS */
#include "sharpen_int.h"  /* struct sharpen, shared with sharpen_fg.c (frame generation) */

#ifdef HAVE_SHARPEN_ZFG
/* ZeroFG's picture sharpened (apklayer patch): AMD FidelityFX CAS at its lightest (peak -1/8, no scaling: px is the picture's own texel, the bilinear tap at the
 * output's uv scales), mixed back by amt. ZeroFG's pictures keep 0.76-0.78 of the real frames' detail (mean |Laplacian| on 1080p60 game recordings), ours 0.92;
 * amt 0.6 brings it to 0.94-0.95 (CHANGELOG 2026-12-09). The hybrid (w2 > 0): each tap is mix(ZeroFG's, our motion pass's picture in tex2, w2) first, the
 * two engines' errors are independent enough that their average beats either (Xiph game footage, CHANGELOG 2026-12-09).
 * w2 is the weight where the two pictures agree. Where they differ, the average would show both at once: there it goes to ZeroFG's, except on static content
 * (sm, the motion pass's mask: a HUD), which stays at w2 or goes to ours. ZeroFG has no such mask: it drags a fixed HUD along with the world under it, a
 * copy half a frame's motion to each side, and breaks thin lines. So on HUD pixels, and where a sample moved along the motion (t's share of it back in a,
 * the rest on in b; the pixel's own vector, the camera's) lands on one, the picture is ours, which leaves the HUD out. A HUD pixel here is one marked in this pair and in
 * the one before (sp; hist 0: there is none, the rule is off): lone marks in a moving world do not stay in place.
 * Where our motion does not hold (ct, sflow_cut: our picture is b whole there), all of it is ZeroFG's but the HUD's pixels: b has the HUD where it belongs */
static const char *FS_ZCAS =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform sampler2D tex2; uniform sampler2D sm; uniform sampler2D sp; uniform sampler2D mv; uniform sampler2D gmv; uniform sampler2D ct; uniform float hist; uniform float t; uniform sampler2D hc; uniform vec2 hs;\n"
    "uniform vec2 px; uniform vec2 px2; uniform float amt; uniform float w2; varying vec2 uv; float w0;\n"
    ENC GLOB
    "vec3 T(float x, float y) { vec3 z = texture2D(tex, uv + vec2(x, y) * px).rgb; return w0 > 0.0 ? mix(z, texture2D(tex2, uv + vec2(x, y) * px2).rgb, w0) : z; }\n"
    "float both(vec2 p) { return min(texture2D(sm, p).r, texture2D(sp, p).r); }\n"
    "float hud(vec2 p) { if (texture2D(hc, p * hs).r == 0.0) return 0.0; vec2 o = 1.5 * px2; return max(max(both(p), max(both(p + o), both(p - o))), max(both(p + vec2(o.x, -o.y)), both(p + vec2(-o.x, o.y)))); }\n"  /* and 1.5 pixels round p: its soft edge */
    "float from(vec2 d) { return max(hud(uv - t * d), hud(uv + (1.0 - t) * d)); }\n"
    "void main() {\n"
    "  w0 = w2;\n"
    "  if (w2 > 0.0 && texture2D(ct, vec2(0.5)).b > 0.5) w0 = hist > 0.0 ? smoothstep(0.3, 0.7, both(uv)) : 0.0;\n"  /* our field carries little of one frame into the other: a cut, or a turn past its reach that ZeroFG's still follows: its picture alone (b whole on a cut), ours on a HUD */
    "  else if (w2 > 0.0) { float e = dot(abs(texture2D(tex, uv).rgb - texture2D(tex2, uv).rgb), vec3(1.0 / 3.0)), k = smoothstep(0.1, 0.275, e);\n"  /* the two disagree: one of them, not a double image: ZeroFG's, on static content (a HUD) ours */
    "    if (k > 0.0) { float m0 = texture2D(sm, uv).r, m = m0;\n"
    "      for (int i = 0; i < 12; i++) { float a = float(i) * 2.4; m += texture2D(sm, uv + sqrt((float(i) + 0.5) / 12.0) * 10.0 * vec2(cos(a), sin(a)) * px2).r; }\n"  /* a lone marked pixel in the moving world is no HUD */
    "      m /= 13.0; w0 = mix(w2, w2 * smoothstep(0.1, 0.35, m) + (1.0 - w2) * smoothstep(0.25, 0.5, m) * m0, k); }\n"
    "    if (hist > 0.0 && e > 0.04) { vec4 v = texture2D(mv, uv); float r = max(hud(uv), max(from(vec2(dec(v.xy), dec(v.zw))), from(glob())));\n"
    "      w0 = mix(w0, 1.0, smoothstep(0.3, 0.7, r) * smoothstep(0.04, 0.1, e)); } }\n"
    "  vec3 e = T(0.0, 0.0);\n"
    "  if (amt <= 0.0) { gl_FragColor = vec4(e, 1.0); return; }\n"
    "  vec3 a = T(-1.0, -1.0), b = T(0.0, -1.0), c = T(1.0, -1.0), d = T(-1.0, 0.0), f = T(1.0, 0.0), g = T(-1.0, 1.0), h = T(0.0, 1.0), i = T(1.0, 1.0);\n"
    "  vec3 mn = min(min(min(d, e), min(f, b)), h), mx = max(max(max(d, e), max(f, b)), h);\n"
    "  mn += min(mn, min(min(a, c), min(g, i))); mx += max(mx, max(max(a, c), max(g, i)));\n"
    "  vec3 w = sqrt(clamp(min(mn, 2.0 - mx) / max(mx, vec3(1e-5)), 0.0, 1.0)) * -0.125;\n"
    "  vec3 r = clamp((b * w + d * w + f * w + h * w + e) / (1.0 + 4.0 * w), 0.0, 1.0);\n"
    "  gl_FragColor = vec4(mix(e, r, amt), 1.0);\n"
    "}\n";
#endif
static const char *FS_BLIT =
    "precision highp float;\n"
    "uniform sampler2D tex; varying vec2 uv;\n"
    "void main() { gl_FragColor = vec4(texture2D(tex, uv).rgb, 1.0); }\n";
/* frame generation (apklayer patch): a per-pixel luma-motion adaptive blend of two app buffers. Two external-image samplers (the app buffers are
 * GL_TEXTURE_EXTERNAL_OES), so the external-image extension line is kept (unlike FS_BLIT's one 2D sampler). GL_LINEAR on the externals resamples to the output size.
 * Anti-ghost (apklayer patch): flat/low-motion pixels keep the smooth crossfade mix(a,b,t) (the ghost is invisible there); where the two frames differ a lot (|b-a|
 * luma magnitude d), the pixel snaps to the nearest REAL frame (near = prev when t<0.5 else cur) so moving edges judder instead of showing a double image. te blends
 * t toward near by snap = smoothstep(LO,HI,d); at t=0 and t=1 te==t regardless of snap, so the two real frames stay untouched. ES2-safe: only core GLSL ES 1.00
 * builtins (smoothstep/step/mix/dot), no GL_OES_standard_derivatives, no extra pass/uniform/slot (LO,HI baked as const), so framegen_impl is unchanged. */
#define MIX_BODY \
    "uniform float t; uniform float ag; varying vec2 uv;\n" \
    "const float LO = 0.06; const float HI = 0.25;\n" \
    "void main() {\n" \
    "  vec3 a = texture2D(texA, uv).rgb;\n" \
    "  vec3 b = texture2D(texB, uv).rgb;\n" \
    "  float d = dot(abs(b - a), vec3(0.299, 0.587, 0.114));\n" \
    "  float snap = ag * smoothstep(LO, HI, d);\n" \
    "  float near = step(0.5, t);\n" \
    "  float te = mix(t, near, snap);\n" \
    "  gl_FragColor = vec4(mix(a, b, te), 1.0);\n" \
    "}\n"
/* ag (apklayer patch): the anti-ghost strength, 1 = as above, 0 = a plain crossfade (no snap: moving edges show a double image but move at the generated rate).
 * APKLAYER_FRAMEGEN_ANTIGHOST=0..1 in the shell's environment. */
static const char *FS_MIX =
    "#extension GL_OES_EGL_image_external : require\n"
    "precision highp float;\n"
    "uniform samplerExternalOES texA; uniform samplerExternalOES texB;\n"
    MIX_BODY;
/* the same blend of two filtered pictures (output slots, GL_TEXTURE_2D, already at the output size) */
static const char *FS_MIX2D =
    "precision highp float;\n"
    "uniform sampler2D texA; uniform sampler2D texB;\n"
    MIX_BODY;
static const char *VS = "attribute vec2 p; varying vec2 uv; void main() { uv = p * 0.5 + 0.5; gl_Position = vec4(p, 0.0, 1.0); }";

#include "sharpen_cas.h"
#include "sharpen_fast.h"
#include "sharpen_feather_up.h"

static GLuint compile(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, sizeof log, NULL, log);
        fprintf(stderr, "[sharpen] shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint program_vs(const char *vs, const char *fs)
{
    GLuint v = compile(GL_VERTEX_SHADER, vs), f = compile(GL_FRAGMENT_SHADER, fs), p = 0;
    if (v && f) {
        p = glCreateProgram();
        glAttachShader(p, v);
        glAttachShader(p, f);
        glBindAttribLocation(p, 0, "p");
        glLinkProgram(p);
        GLint ok = 0;
        glGetProgramiv(p, GL_LINK_STATUS, &ok);
        if (!ok) { glDeleteProgram(p); p = 0; }
    }
    if (v) glDeleteShader(v);
    if (f) glDeleteShader(f);
    return p;
}

static GLuint program(const char *fs) { return program_vs(VS, fs); }

/* A program whose build is only started, and the wait for it: a driver with compiler threads builds what was started side by side as long as nobody asks for a
 * result (NVIDIA, the motion pass's 34 programs with an empty shader cache: 2.6 -> 1.4 s) */
static GLuint program_start_vs(const char *vs, const char *fs)
{
    const char *src[2] = { vs, fs };
    GLuint p = glCreateProgram();
    for (int i = 0; i < 2; i++) {
        GLuint o = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(o, 1, &src[i], NULL);
        glCompileShader(o);
        glAttachShader(p, o);
        glDeleteShader(o);  /* gone with the program */
    }
    glBindAttribLocation(p, 0, "p");
    glLinkProgram(p);
    return p;
}

static GLuint program_start(const char *fs) { return program_start_vs(VS, fs); }

GLuint sh_program_built(GLuint p)
{
    GLint ok = 0;
    if (!p) return 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (ok) return p;
    char log[512] = "";
    glGetProgramInfoLog(p, sizeof log, NULL, log);
    fprintf(stderr, "[sharpen] program: %s\n", log);
    glDeleteProgram(p);
    return 0;
}

/* a fragment shader changed before it is built: hp, its 16 bit math (mediump) in highp (RCAS, APKLAYER_SHARPEN_FP16=0); 2d: reading a plain 2D texture (the
 * external-image extension line dropped and the sampler type changed) */
static char *source_as(const char *fs, int hp, int is2d)
{
    static const char ext[] = "#extension GL_OES_EGL_image_external : require\n", mp[] = "precision mediump float;", hpl[] = "precision highp float;  ";
    char *t = strdup(fs), *q;
    if (!t) return NULL;
    if (hp && (q = strstr(t, mp))) memcpy(q, hpl, sizeof mp - 1);  /* the same length (two spaces more) */
    if (is2d) {
        if ((q = strstr(t, ext))) memmove(q, q + sizeof ext - 1, strlen(q + sizeof ext - 1) + 1);
        while ((q = strstr(t, "samplerExternalOES"))) { memcpy(q, "sampler2D", 9); memmove(q + 9, q + 18, strlen(q + 18) + 1); }
    }
    return t;
}

static GLuint program_by(GLuint (*build)(const char *), const char *fs, int hp, int is2d)
{
    char *t = source_as(fs, hp, is2d);
    GLuint g = t ? build(t) : 0;
    free(t);
    return g;
}

static GLuint program_as(const char *fs, int hp, int is2d) { return program_by(program, fs, hp, is2d); }

static GLuint program_2d(const char *fs) { return program_as(fs, 0, 1); }

void sharpen_plain(struct sharpen *s) { s->plain = 1; }

struct sharpen *sharpen_open(void)
{
    struct sharpen *s = calloc(1, sizeof *s);
    if (s) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); pthread_mutex_init(&s->lock, &a); pthread_mutexattr_destroy(&a); }
    if (s) { const char *t = getenv("APKLAYER_SHARPEN_TEMPORAL"); s->tmp_off = t && !strcmp(t, "off"); s->fg_sharp = 1; s->fence = -1; }
    if (s) { const char *t = getenv("APKLAYER_SHARPEN_FP16"); s->fp32 = t && !strcmp(t, "0"); }
    if (s) { const char *a = getenv("APKLAYER_SHARPEN_AA"); s->aa_off = a && !strcmp(a, "off"); s->aa_smaa = a && !strcmp(a, "smaa"); s->drm_fd = -1; for (int i = 0; i < SLOTS; i++) s->out[i].fd = -1; for (int i = 0; i < MIDS; i++) s->gmid[i].fd = -1; }
#ifdef HAVE_SHARPEN_ZFG
    if (s) { for (int i = 0; i < MIDS; i++) s->zmid[i].fd = s->zrd[i] = -1; s->omid.fd = -1; s->zfg_hybw = -1; }
    if (s) for (int i = 0; i < BUFS; i++) { s->zin[i].fd = -1; s->zst[i].fd = -1; s->zst_id[i] = -2; }
#endif
    sharpen_set_feather(s, 0);  /* what the environment asks for */
    return s;
}

/* the device's context, made current; 0 on failure. ES 3.1 is tried first: CMAA2 needs compute; the GLES2 shaders run in it unchanged (APKLAYER_SHARPEN_ES2 skips it) */
static int device_open(struct sharpen *s, const char *node)
{
    int fd = open(node, O_RDWR | O_CLOEXEC);
    if (fd < 0) return 0;
    struct gbm_device *gbm = gbm_create_device(fd);
    PFNEGLGETPLATFORMDISPLAYEXTPROC get_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = gbm && get_display ? get_display(EGL_PLATFORM_GBM_KHR, gbm, NULL) : EGL_NO_DISPLAY;
    EGLint major, minor;
    if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &major, &minor)) goto fail;
    const char *ext = eglQueryString(dpy, EGL_EXTENSIONS);
    if (!ext || !strstr(ext, "EGL_EXT_image_dma_buf_import") || !strstr(ext, "EGL_KHR_surfaceless_context")) goto fail_term;
    if (!eglBindAPI(EGL_OPENGL_ES_API)) goto fail_term;
    EGLContext ctx = getenv("APKLAYER_SHARPEN_ES2") ? EGL_NO_CONTEXT : sh_context(dpy, 3, 1);
    if (ctx != EGL_NO_CONTEXT && !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { eglDestroyContext(dpy, ctx); ctx = EGL_NO_CONTEXT; }
    if (ctx == EGL_NO_CONTEXT) ctx = sh_context(dpy, 2, 0);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) goto fail_term;
    const char *gl = (const char *)glGetString(GL_EXTENSIONS);
    if (!gl || !strstr(gl, "GL_OES_EGL_image_external") || !strstr(gl, "GL_OES_EGL_image")) { eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroyContext(dpy, ctx); goto fail_term; }
    s->drm_fd = fd; s->gbm = gbm; s->dpy = dpy; s->ctx = ctx;
    sh_reset_open(s, gl);
    void (*threads)(GLuint) = strstr(gl, "GL_KHR_parallel_shader_compile") ? (void *)eglGetProcAddress("glMaxShaderCompilerThreadsKHR") : NULL;
    if (threads) threads(4);  /* for programs started together (sh_program_start) */
    s->create_image = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    s->destroy_image = (PFNEGLDESTROYIMAGEKHRPROC)eglGetProcAddress("eglDestroyImageKHR");
    s->image_target = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (!s->create_image || !s->destroy_image || !s->image_target) { s->ctx = EGL_NO_CONTEXT; goto fail_term; }
    if (strstr(ext, "EGL_KHR_fence_sync") && strstr(ext, "EGL_ANDROID_native_fence_sync")) {
        s->create_sync = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
        s->destroy_sync = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
        s->dup_fence = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
        s->wait_sync = (PFNEGLWAITSYNCKHRPROC)eglGetProcAddress("eglWaitSyncKHR");
    }
    sh_context_new(s);
    return 1;
fail_term:
    eglTerminate(dpy);
fail:
    if (gbm) gbm_device_destroy(gbm);
    close(fd);
    return 0;
}

static EGLImage make_image(struct sharpen *s, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod)
{
    static const EGLint FD[] = { EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT };
    static const EGLint OFF[] = { EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT };
    static const EGLint PIT[] = { EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT };
    static const EGLint ML[] = { EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT };
    static const EGLint MH[] = { EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT };
    EGLint a[64];
    int i = 0;
    a[i++] = EGL_WIDTH; a[i++] = w; a[i++] = EGL_HEIGHT; a[i++] = h; a[i++] = EGL_LINUX_DRM_FOURCC_EXT; a[i++] = (EGLint)fourcc;
    int with_mod = mod != 0x00ffffffffffffffull;  /* DRM_FORMAT_MOD_INVALID: the implicit one, no attributes */
    for (int p = 0; p < n && p < 4; p++) {
        a[i++] = FD[p]; a[i++] = fds[p]; a[i++] = OFF[p]; a[i++] = (EGLint)offsets[p]; a[i++] = PIT[p]; a[i++] = (EGLint)strides[p];
        if (with_mod) { a[i++] = ML[p]; a[i++] = (EGLint)(mod & 0xffffffff); a[i++] = MH[p]; a[i++] = (EGLint)(mod >> 32); }
    }
    a[i++] = EGL_NONE;
    return s->create_image(s->dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
}

static void bind_external(struct sharpen *s, GLuint tex, EGLImage image)
{
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, tex);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    s->image_target(GL_TEXTURE_EXTERNAL_OES, (GLeglImageOES)image);
}

/* the bound framebuffer's old picture is not needed: a tiling GPU (Adreno, Mali) need not load it before a pass that draws every pixel */
void sh_discard(struct sharpen *s)
{
    static const GLenum c0 = GL_COLOR_ATTACHMENT0;
    if (s->discard) s->discard(GL_FRAMEBUFFER, 1, &c0);
}

/* render-sharpness (RCAS's 0..1: off 0, low 0.5, medium 0.87, high 1) as SGSR 1's EdgeSharpness 1..2: medium is the reference's default 2.0, its most */
float sh_sgsr_sharpness(float v) { v /= 0.87f; return 1.0f + (v < 0 ? 0 : v > 1 ? 1 : v); }

static void up_drop(struct sharpen *s)
{
    if (s->fast_prog) glDeleteProgram(s->fast_prog);
    if (s->fast31_prog) glDeleteProgram(s->fast31_prog);
    if (s->fast2d_prog) glDeleteProgram(s->fast2d_prog);
    s->fast_prog = s->fast31_prog = s->fast2d_prog = 0;
}

/* the filter's programs, SGSR 1's or Feather's (render-filter feather): an app buffer as an external image, by textureGather (GLES 3.1), and frame generation's picture at
 * the game's size (sharpen_fg.c). fast_prog 0 if it does not build: an upscale fails, the window is shown unfiltered; Feather's that does not build: SGSR 1's */
static void up_programs(struct sharpen *s)
{
    s->up_feather = s->feather_want & FEATHER_UP;
    for (int f = s->up_feather; ; f = 0) {
        s->fast_prog = program(f ? FS_FEATHER_UP : FS_FAST);
        s->fast31_prog = s->gather ? program_vs(VS_FAST31, f ? FS_FEATHER_UP31 : FS_FAST31) : 0;
        s->fast2d_prog = s->plain ? 0 : program_2d(f ? FS_FEATHER_UP : FS_FAST);
        if (!f) break;
        if (s->fast_prog && (s->plain || s->fast2d_prog)) { fprintf(stderr, "[sharpen] upscaling: Feather\n"); break; }
        fprintf(stderr, "[sharpen] Feather's upscaler does not build here: SGSR 1\n");
        up_drop(s);
    }
}

/* the programs follow sharpen_set_feather; the context is current */
void sh_up_sync(struct sharpen *s)
{
    if (s->up_feather == (s->feather_want & FEATHER_UP)) return;
    up_drop(s);
    up_programs(s);
}

/* binds app buffer buf for SGSR 1 and returns the program that reads it: textureGather where the image can be a plain 2D texture (not a modifier the
 * driver takes as external only), else the external one */
GLuint sh_fast_bind(struct sharpen *s, int buf)
{
    if (s->fast31_prog && !s->in[buf].tex2d && !s->in[buf].no2d) {
        sh_errors_clear();
        glGenTextures(1, &s->in[buf].tex2d);
        glBindTexture(GL_TEXTURE_2D, s->in[buf].tex2d);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        s->image_target(GL_TEXTURE_2D, (GLeglImageOES)s->in[buf].image);
        if (glGetError() != GL_NO_ERROR) { glDeleteTextures(1, &s->in[buf].tex2d); s->in[buf].tex2d = 0; s->in[buf].no2d = 1; }
        static int said;
        if (!said++) fprintf(stderr, "[sharpen] %s reads the app's buffer %s\n", s->up_feather ? "Feather" : "SGSR 1", s->in[buf].tex2d ? "with textureGather" : "as an external image (point fetches)");
    }
    if (s->fast31_prog && s->in[buf].tex2d) { glBindTexture(GL_TEXTURE_2D, s->in[buf].tex2d); return s->fast31_prog; }
    glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->in[buf].tex);
    return s->fast_prog;
}

/* The slow part (device probe with a sample buffer, context, shaders), callable from a helper thread; the context is left unbound, the next call
 * on any thread binds it. */
int sharpen_prepare(struct sharpen *s, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod)
{
    if (!s) return -1;
    if (s->ready) return s->lost ? -1 : 0;
    DIR *d = opendir("/dev/dri");
    struct dirent *e;
    while (d && (e = readdir(d)) && !s->ready) {
        if (strncmp(e->d_name, "renderD", 7)) continue;
        char path[300];
        snprintf(path, sizeof path, "/dev/dri/%s", e->d_name);
        if (!device_open(s, path)) continue;
        EGLImage probe = make_image(s, fourcc, w, h, n, fds, strides, offsets, mod);
        if (probe == EGL_NO_IMAGE_KHR) {  /* another GPU's buffer: next node */
            eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            eglDestroyContext(s->dpy, s->ctx); eglTerminate(s->dpy); gbm_device_destroy(s->gbm); close(s->drm_fd);
            s->drm_fd = -1; s->gbm = NULL; s->dpy = EGL_NO_DISPLAY;
            continue;
        }
        s->destroy_image(s->dpy, probe);
        { const char *v = (const char *)glGetString(GL_VERSION), *g = getenv("APKLAYER_SHARPEN_GATHER"); int ma = 0, mi = 0;  /* APKLAYER_SHARPEN_GATHER=0: FS_FAST only (a test knob) */
          s->gather = v && sscanf(v, "OpenGL ES %d.%d", &ma, &mi) == 2 && ma * 10 + mi >= 31 && !(g && !strcmp(g, "0"));
          up_programs(s);
          s->discard = ma >= 3 ? (void *)eglGetProcAddress("glInvalidateFramebuffer") : strstr((const char *)glGetString(GL_EXTENSIONS), "GL_EXT_discard_framebuffer") ? (void *)eglGetProcAddress("glDiscardFramebufferEXT") : NULL; }
        s->down_prog = program(FS_DOWN);  /* 0 if it does not build: a larger source is shown unfiltered */
        if (s->plain) goto made;
        s->cas_prog = program_as(FS_CAS, s->fp32, 0);  /* 0 if it does not build: the neural picture goes unsharpened */
        s->smaa = smaa_create(program);
        s->cmaa = s->smaa ? cmaa_create(program) : NULL;
        fprintf(stderr, "[sharpen] %s; SMAA %s, CMAA2 %s\n", glGetString(GL_VERSION), s->smaa ? "ready" : "unavailable", s->cmaa ? "ready" : "unavailable (needs OpenGL ES 3.1 compute)");
        s->blit_prog = program(FS_BLIT);
#ifdef HAVE_SHARPEN_ZFG
        s->zcas_prog = program(FS_ZCAS);  /* 0 if it does not build: ZeroFG's picture goes into the slot unsharpened */
#endif
        s->mix_prog = program(FS_MIX);  /* framegen's blends; 0 if one does not build, framegen_impl just declines then */
        s->mix2d_prog = program(FS_MIX2D);
        s->tmpl_nn = s->tmp_off ? NULL : tmpl_create(program);
        { const char *e = getenv("APKLAYER_SHARPEN_NN"); s->nn_want = s->nn_want_env = e && !strcmp(e, "1"); }  /* a test knob; the setting arrives through sharpen_set_neural */
    made:;
        static const GLfloat tri[] = { -1, -1, 3, -1, -1, 3 };
        glGenBuffers(1, &s->vbo);
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
        glFinish();
        sh_reset_look(s);
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);  /* unbound: the thread that renders binds it */
        s->ready = 1;
        fprintf(stderr, "[sharpen] using %s\n", path);
    }
    if (d) closedir(d);
    return s->ready && !s->lost ? 0 : -1;
}

static void forget_impl(struct sharpen *s, int buf);
static int import_impl(struct sharpen *s, int buf, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod)
{
    if (!s || buf < 0 || buf >= BUFS || n < 1) return -1;
    if (!s->ready && sharpen_prepare(s, fourcc, w, h, n, fds, strides, offsets, mod) < 0) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    forget_impl(s, buf);
    EGLImage image = make_image(s, fourcc, w, h, n, fds, strides, offsets, mod);
    if (image == EGL_NO_IMAGE_KHR) return -1;
    s->in[buf].image = image; s->in[buf].w = w; s->in[buf].h = h; s->in[buf].fourcc = fourcc;
#ifdef HAVE_SHARPEN_ZFG
    if (n == 1) { struct zfg_buf z = { dup(fds[0]), fourcc, w, h, strides[0], offsets[0], mod }; s->zin[buf] = z; }
#endif
    glGenTextures(1, &s->in[buf].tex);
    bind_external(s, s->in[buf].tex, image);
    return 0;
}

static void forget_impl(struct sharpen *s, int buf)
{
    if (!s || !s->ready || buf < 0 || buf >= BUFS || !s->in[buf].image) return;
#ifdef HAVE_SHARPEN_ZFG
    if (s->zin[buf].fd >= 0) { zfg_forget(s->zfg, s->zin[buf].fd); close(s->zin[buf].fd); s->zin[buf].fd = -1; }
    s->zst_id[buf] = -2;
#endif
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
#ifdef HAVE_SHARPEN_ZFG
    if (s->zst[buf].bo) sh_slot_free(s, &s->zst[buf]);  /* its staging copy: a window's fewer or smaller buffers kept the old ones */
#endif
    glDeleteTextures(1, &s->in[buf].tex);
    if (s->in[buf].tex2d) glDeleteTextures(1, &s->in[buf].tex2d);
    s->destroy_image(s->dpy, s->in[buf].image);
    memset(&s->in[buf], 0, sizeof s->in[buf]);
}

static void slot_free(struct sharpen *s, struct slot *o)
{
    if (o->fbo) glDeleteFramebuffers(1, &o->fbo);
    if (o->tex) glDeleteTextures(1, &o->tex);
    if (o->image) s->destroy_image(s->dpy, o->image);
#ifdef HAVE_SHARPEN_ZFG
    zfg_forget(s->zfg, o->fd);
#endif
    if (o->fd >= 0) close(o->fd);
    if (o->bo) gbm_bo_destroy(o->bo);
    memset(o, 0, sizeof *o);
    o->fd = -1;
}

void sharpen_accept(struct sharpen *s, const uint64_t *mods, int n)
{
    if (!s) return;
    s->accept_n = n > 64 ? 64 : n < 0 ? 0 : n;
    for (int i = 0; i < s->accept_n; i++) s->accept[i] = mods[i];
    s->nobuf_w = s->nobuf_h = 0;  /* a new list: the failed size may work now */
}

static int slot_finish(struct sharpen *s, struct slot *o, int w, int h)
{
    uint32_t off = gbm_bo_get_offset(o->bo, 0);
    o->fd = gbm_bo_get_fd(o->bo);
    o->stride = gbm_bo_get_stride(o->bo);
    o->modifier = gbm_bo_get_modifier(o->bo);
    if (o->fd < 0) return -1;
    o->image = make_image(s, DRM_FORMAT_XRGB8888, w, h, 1, &o->fd, &o->stride, &off, o->modifier);
    if (o->image == EGL_NO_IMAGE_KHR) { o->image = NULL; return -1; }
    glGenTextures(1, &o->tex);
    glBindTexture(GL_TEXTURE_2D, o->tex);
    s->image_target(GL_TEXTURE_2D, (GLeglImageOES)o->image);
    /* frame generation samples filtered pictures (sharpen_flow.c sets nothing itself): the default filter wants mipmaps, and the texture reads black */
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &o->fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, o->tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) return -1;
    o->w = w; o->h = h;
    return 0;
}

static int slot_make(struct sharpen *s, struct slot *o, int w, int h)
{
    /* a modifier the compositor listed (the driver picks one of them), else LINEAR: the shell knows it takes those. Only single-plane modifiers: the output
     * is imported and handed on as one plane (slot_finish, sharpen_out), and AMD's DCC modifiers carry 2-3 (the metadata), which made every import fail
     * with KWin on AMD (EGL_BAD_MATCH: "no output buffer" each frame, the filter never ran) (apklayer patch) */
    slot_free(s, o);
    uint64_t one[64];
    unsigned n1 = 0;
    for (int i = 0; i < s->accept_n; i++)
        if (s->accept[i] != 0x00ffffffffffffffull && gbm_device_get_format_modifier_plane_count(s->gbm, GBM_FORMAT_XRGB8888, s->accept[i]) == 1) one[n1++] = s->accept[i];
    if (n1 == 0)  /* the driver cannot tell the plane counts: the whole list as before, a buffer with more planes is refused below */
        for (int i = 0; i < s->accept_n; i++) one[n1++] = s->accept[i];
    if (n1 > 0) {
        o->bo = gbm_bo_create_with_modifiers2(s->gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, one, n1, GBM_BO_USE_RENDERING);
        if (o->bo && gbm_bo_get_plane_count(o->bo) == 1 && slot_finish(s, o, w, h) == 0) {
            static int said;
            if (!said++) fprintf(stderr, "[sharpen] output buffers %dx%d, modifier 0x%llx\n", w, h, (unsigned long long)o->modifier);
            return 0;
        }
        slot_free(s, o);
    }
    static const uint64_t linear = 0;  /* LINEAR asked for by its modifier: a plain USE_LINEAR buffer reports DRM_FORMAT_MOD_INVALID on radeonsi and was refused below */
    o->bo = gbm_bo_create_with_modifiers2(s->gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, &linear, 1, GBM_BO_USE_RENDERING);
    if (o->bo && gbm_bo_get_modifier(o->bo) == 0 && slot_finish(s, o, w, h) == 0) { static int said; if (!said++) fprintf(stderr, "[sharpen] output buffers %dx%d, LINEAR\n", w, h); return 0; }
    static const uint32_t usage[] = { GBM_BO_USE_RENDERING | GBM_BO_USE_LINEAR, GBM_BO_USE_WRITE | GBM_BO_USE_LINEAR };
    for (unsigned u = 0; u < sizeof usage / sizeof usage[0]; u++) {
        slot_free(s, o);
        o->bo = gbm_bo_create(s->gbm, (uint32_t)w, (uint32_t)h, GBM_FORMAT_XRGB8888, usage[u]);
        if (o->bo && gbm_bo_get_modifier(o->bo) == 0 && slot_finish(s, o, w, h) == 0) return 0;
    }
    return -1;
}

/* waits for the GPU work so far, asleep (a native fence fd in poll): 1 done, 0 not within ms, -1 the driver has no such fences */
int sh_gpu_done(struct sharpen *s, int ms)
{
    if (s->create_sync && s->destroy_sync && s->dup_fence) {
        EGLSyncKHR sy = s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
        if (sy != EGL_NO_SYNC_KHR) {
            glFlush();
            int fd = s->dup_fence(s->dpy, sy);
            s->destroy_sync(s->dpy, sy);
            if (fd >= 0) {
                struct pollfd pf = { fd, POLLIN, 0 };
                int r;
                do r = poll(&pf, 1, ms); while (r < 0 && errno == EINTR);
                close(fd);
                return r > 0;
            }
        }
    }
    return -1;
}

/* The GPU work is done when this returns */
static void gpu_wait(struct sharpen *s) { if (sh_gpu_done(s, 1000) != 1) glFinish(); }

/* The end of a pass: waited for (gpu_wait) or, for sharpen_render_async, a native fence fd of it in s->fence (-1: the GPU is done, glFinish where the
 * driver has no native fences). The shell's main thread never waits for the GPU then: the window commits when the fence signals (sharpen_win.c). */
static void gpu_end(struct sharpen *s)
{
    s->fence = -1;
    sh_reset_mark(s);
    if (!s->async) { gpu_wait(s); return; }
    ge_mark(&s->ends);
    if (s->create_sync && s->destroy_sync && s->dup_fence) {
        EGLSyncKHR sy = s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
        if (sy != EGL_NO_SYNC_KHR) {
            glFlush();  /* the fence is in the command stream: it signals when the passes before it are done */
            s->fence = s->dup_fence(s->dpy, sy);
            s->destroy_sync(s->dpy, sy);
            if (s->fence >= 0) return;
        }
    }
    gpu_wait(s);
}

static void draw(void)
{
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* The post pass (GLES backend): SMAA / CMAA2 on the filter's output (the downscale path), t0 into the output. */
static GLuint rt_ensure(struct rt *r, int w, int h)
{
    if (r->w != w || r->h != h) {
        if (r->fbo) glDeleteFramebuffers(1, &r->fbo);
        if (r->tex) glDeleteTextures(1, &r->tex);
        r->fbo = r->tex = 0;
        glGenTextures(1, &r->tex);
        glBindTexture(GL_TEXTURE_2D, r->tex);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenFramebuffers(1, &r->fbo);
        glBindFramebuffer(GL_FRAMEBUFFER, r->fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, r->tex, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { r->w = r->h = 0; return 0; }
        r->w = w; r->h = h;
    }
    return r->fbo;
}

static void post_draw(struct sharpen *s, GLuint prog, GLuint fbo, int w, int h)
{
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glUseProgram(prog);
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    draw();
}

static void post_tex(GLuint prog, int unit, const char *name, GLuint tex)
{
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUseProgram(prog);
    glUniform1i(glGetUniformLocation(prog, name), unit);
    glActiveTexture(GL_TEXTURE0);
}

/* CMAA2 (aa 2) or SMAA (aa 1, the fallback), both ultra, on src into dst, w x h; 0: done */
static int aa_run(struct sharpen *s, GLuint src, int w, int h, int aa, float ratio, GLuint dst)
{
    static int said;
    if (aa == 2 && s->cmaa) {
        if (cmaa_run(s->cmaa, src, w, h, ratio, dst, s->vbo) == 0) return 0;
        if (!said++) fprintf(stderr, "[sharpen] CMAA2 failed (gl error 0x%x): SMAA ultra runs\n", glGetError());
    }
    return smaa_run(s->smaa, rt_ensure, src, w, h, ratio, dst, s->vbo);
}

static void post_run(struct sharpen *s, GLuint out_fbo, int w, int h, float ratio, int aa)
{
    if (aa_run(s, s->t0.tex, w, h, aa, ratio, out_fbo) < 0) { post_tex(s->blit_prog, 0, "tex", s->t0.tex); post_draw(s, s->blit_prog, out_fbo, w, h); }
}

void sharpen_set_neural(struct sharpen *s, int on)
{
    if (s) s->nn_want = on || s->nn_want_env;
}

static int feather_env(void)
{
    const char *up = getenv("APKLAYER_SHARPEN_UP"), *fg = getenv("APKLAYER_FRAMEGEN_ENGINE");
    return (up && !strcmp(up, "feather") ? FEATHER_UP : 0) | (fg && !strcmp(fg, "feather") ? FEATHER_FG : 0);
}

void sharpen_set_feather(struct sharpen *s, int what)
{
    if (s) s->feather_want = what | feather_env();
}

/* the weights: $APKLAYER_NN_WEIGHTS, the installed copy, or beside the shell in a build tree */
static const char *nn_weights(char *buf, size_t n)
{
    static const char inst[] = "/usr/share/apklayer/bridge/native/nn/student.bin";
    char exe[512];
    ssize_t r = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (r > 0) {
        exe[r] = 0;
        char *sl = strrchr(exe, '/');
        if (sl) { *sl = 0; snprintf(buf, n, "%s/../../../share/apklayer/bridge/native/nn/student.bin", exe); if (access(buf, R_OK) == 0) return buf; snprintf(buf, n, "%s/../../bridge/native/nn/student.bin", exe); if (access(buf, R_OK) == 0) return buf; }
    }
    return inst;
}

/* CMAA2 on snapshot `snap` (the source, before the network): the game's aliased 3D edges would otherwise be enlarged as stairs. APKLAYER_NN_AA=off is a test knob */
static void nn_aa(struct sharpen *s, int snap, int ow)
{
    int w, h, aa = s->aa_off ? 0 : s->cmaa && !s->aa_smaa ? 2 : s->smaa ? 1 : 0;
    const char *e = getenv("APKLAYER_NN_AA");
    nn_snap_aa(s->nn, snap, 0);
    if (!aa || (e && !strcmp(e, "off")) || nn_snap_size(s->nn, snap, &w, &h) < 0) return;
    GLuint f = nn_snap_aa_fbo(s->nn, snap);
    if (f && aa_run(s, nn_snap_tex(s->nn, snap), w, h, aa, (float)ow / (float)w, f) == 0) nn_snap_aa(s->nn, snap, 1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* the intermediate (upscaled, unsharpened) picture at ow x oh, which RCAS reads: the neural pass's (apklayer patch) */
static GLuint mid_ensure(struct sharpen *s, int ow, int oh)
{
    if (s->mid_w == ow && s->mid_h == oh) return s->mid_fbo;
    if (s->mid_fbo) glDeleteFramebuffers(1, &s->mid_fbo);
    if (s->mid_tex) glDeleteTextures(1, &s->mid_tex);
    glGenTextures(1, &s->mid_tex);
    glBindTexture(GL_TEXTURE_2D, s->mid_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ow, oh, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &s->mid_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, s->mid_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->mid_tex, 0);
    s->mid_w = ow; s->mid_h = oh;
    return s->mid_fbo;
}

/* RCAS from texture `tex` (ow x oh) into framebuffer dst; sharp 0..1 */
static void cas_draw(struct sharpen *s, GLuint tex, GLuint dst, int ow, int oh, float sharp)
{
    glBindFramebuffer(GL_FRAMEBUFFER, dst);
    glViewport(0, 0, ow, oh);
    glUseProgram(s->cas_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glUniform1i(glGetUniformLocation(s->cas_prog, "tex"), 0);
    glUniform2f(glGetUniformLocation(s->cas_prog, "px"), 1.0f / (float)ow, 1.0f / (float)oh);
    glUniform1f(glGetUniformLocation(s->cas_prog, "sharp"), sharp < 0 ? 0 : sharp > 1 ? 1 : sharp);
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
}

/* the neural pass is over for this window: its feature maps (1.5 GB for a 4K source), snapshots and temporal pictures go */
static void nn_off(struct sharpen *s)
{
    s->nn_slow = 12;
    nn_free(s->nn);
    s->nn = NULL;
    tmpl_drop(s->tmpl_nn);
    glFinish();  /* once: without it the driver (NVIDIA) frees them after the next pictures were made, and keeps 500 MB more */
}

/* a neural frame failed: the third in a row switches the pass off for this window (it stays failed: no memory for its feature maps) */
static void nn_failed(struct sharpen *s)
{
    fprintf(stderr, "[sharpen] the neural pass failed (gl error 0x%x)%s\n", glGetError(), ++s->nn_fail >= 3 ? ": SGSR 1 runs for this window" : "");
    sh_errors_clear();
    if (s->nn_fail >= 3) nn_off(s);
}

/* the neural pass from snapshot `snap` into output slot k: timed, and ended for this window when it is too slow (the guard) */
static int neural_frame(struct sharpen *s, int snap, struct slot *o, int k, int ow, int oh, float sharp, int *slot)
{
    static int said_nn_on;
    int iw = 0, ih = 0;
    nn_snap_size(s->nn, snap, &iw, &ih);
    if (!said_nn_on++) fprintf(stderr, "[sharpen] neural pass: %dx%d -> %dx%d\n", iw, ih, ow, oh);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    GLuint mid = sharp > 0 && s->cas_prog ? mid_ensure(s, ow, oh) : 0;  /* RCAS after the network (the app's render-sharpness; off: none) */
    if (nn_run(s->nn, snap, mid ? mid : o->fbo, ow, oh, s->vbo) != 0) return -1;
    if (mid) cas_draw(s, s->mid_tex, o->fbo, ow, oh, sharp);
    tmpl_run(s->tmpl_nn, rt_ensure, s->vbo, o->tex, o->fbo, ow, oh, nn_snap_tex(s->nn, snap), iw, ih);  /* the shimmer calming, from the raw snapshot */
    gpu_wait(s);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    static int n_nn; static double sum_nn;
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    sum_nn += ms;
    /* a pass over 25 ms a frame (a big window, a GPU busy with a game) is no use: SGSR 1 runs for this window */
    s->nn_ms = s->nn_ms ? s->nn_ms * 0.8 + ms * 0.2 : ms;
    s->nn_slow = s->nn_ms > 25.0 ? s->nn_slow + 1 : 0;
    s->nn_fail = 0;
    if (s->nn_slow == 12) fprintf(stderr, "[sharpen] the neural pass takes %.0f ms per frame at %dx%d -> %dx%d: SGSR 1 runs for this window\n", s->nn_ms, iw, ih, ow, oh);
    if (getenv("APKLAYER_RUNTIME_DEBUG") && n_nn < 10) fprintf(stderr, "[sharpen] neural frame %d: %.1f ms\n", n_nn, ms);
    if (getenv("APKLAYER_RUNTIME_DEBUG") && ++n_nn % 30 == 0) { fprintf(stderr, "[sharpen] neural pass: %.1f ms per frame (last 30)\n", sum_nn / 30); sum_nn = 0; }
    o->busy = 1;
    o->used = ++s->tick;
    s->last = k;
    *slot = k;
    if (s->nn_slow == 12) nn_off(s);
    return 0;
}

static int pick_slot(struct sharpen *s, int ow, int oh, int *fresh);

double sh_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }

/* no output buffer of this size could be made, and it is not time to try again (the GPU's memory may only be full while a game loads) */
static int nobuf(const struct sharpen *s, int ow, int oh) { return s->nobuf_w == ow && s->nobuf_h == oh && sh_now() < s->nobuf_until; }

/* enough output buffers of this size exist to go on with them alone (with fewer, every second picture found none free and was shown unfiltered) */
static int ring_has(const struct sharpen *s, int ow, int oh)
{
    int n = 0;
    for (int i = 0; i < SLOTS; i++) n += s->out[i].bo && s->out[i].w == ow && s->out[i].h == oh;
    return n >= 4;
}

/* the network, made at the first frame that wants it */
static int nn_available(struct sharpen *s)
{
    if (!s->nn_want || s->nn_slow >= 12) return 0;
    if (!s->nn && !s->nn_tried) {
        char pb[600];
        s->nn_tried = 1;
        struct timespec c0, c1;
        clock_gettime(CLOCK_MONOTONIC, &c0);
        s->nn = nn_create(program, nn_weights(pb, sizeof pb));
        clock_gettime(CLOCK_MONOTONIC, &c1);
        if (getenv("APKLAYER_RUNTIME_DEBUG")) fprintf(stderr, "[sharpen] neural network made in %.0f ms\n", (double)(c1.tv_sec - c0.tv_sec) * 1000 + (double)(c1.tv_nsec - c0.tv_nsec) / 1e6);
        if (!s->nn) fprintf(stderr, "[sharpen] neural upscaler unavailable: SGSR 1 runs\n");
    }
    return s->nn != NULL;
}

/* snapshot `snap` of app buffer `buf` for the neural pass (render thread, sharpen_win.c): 0 when taken and the GPU has copied it (the app's buffer is free to go back at
 * once); -1 when the neural pass cannot take this frame (not wanted, unavailable, too slow, no upscale): the caller shows it the usual way */
static int capture_impl(struct sharpen *s, int buf, int ow, int oh, int snap)
{
    if (!s || !s->ready || buf < 0 || buf >= BUFS || !s->in[buf].image || ow <= 0 || oh <= 0) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    if (!nn_available(s) || !(ow > s->in[buf].w && oh > s->in[buf].h) || (nobuf(s, ow, oh) && !ring_has(s, ow, oh))) return -1;
    if (nn_capture(s->nn, s->in[buf].tex, s->in[buf].w, s->in[buf].h, snap, s->vbo) != 0) return -1;
    nn_aa(s, snap, ow);
    if (getenv("APKLAYER_SHARPEN_DUMP") && getenv("APKLAYER_SHARPEN_DUMP_SEQ")) {  /* a test aid: once the file <dir>/go exists, the next N captures one after the other (seq-NNNN.ppm), to measure shimmer on real content */
        static int n_seq;
        char path[300];
        int w, h;
        snprintf(path, sizeof path, "%s/go", getenv("APKLAYER_SHARPEN_DUMP"));
        if (n_seq < atoi(getenv("APKLAYER_SHARPEN_DUMP_SEQ")) && access(path, F_OK) == 0 && nn_snap_size(s->nn, snap, &w, &h) == 0) {
            unsigned char *px = malloc((size_t)w * h * 4);
            snprintf(path, sizeof path, "%s/seq-%04d.ppm", getenv("APKLAYER_SHARPEN_DUMP"), n_seq++);
            FILE *f = px && nn_snap_read(s->nn, snap, px) == 0 ? fopen(path, "wb") : NULL;
            if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) fwrite(px + ((size_t)y * w + x) * 4, 1, 3, f); fclose(f); }
            free(px);
        }
    } else if (getenv("APKLAYER_SHARPEN_DUMP")) {  /* a test aid: the app's own frames (PPM) every 25th capture, for tuning on real content */
        static int n_cap;
        int w, h;
        if ((++n_cap <= 3 || n_cap % 25 == 0) && nn_snap_size(s->nn, snap, &w, &h) == 0) {
            unsigned char *px = malloc((size_t)w * h * 4);
            char path[300];
            snprintf(path, sizeof path, "%s/source-%04d.ppm", getenv("APKLAYER_SHARPEN_DUMP"), n_cap);
            FILE *f = px && nn_snap_read(s->nn, snap, px) == 0 ? fopen(path, "wb") : NULL;
            if (f) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) fwrite(px + ((size_t)y * w + x) * 4, 1, 3, f); fclose(f); }
            free(px);
        }
    }
    gpu_wait(s);
    return 0;
}

/* a frame from snapshot `snap` into an output slot */
static int render_snap_impl(struct sharpen *s, int snap, int ow, int oh, float sharp, int *slot, int *fresh)
{
    if (!s || !s->ready || !s->nn || ow <= 0 || oh <= 0) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    int k = pick_slot(s, ow, oh, fresh);
    if (k < 0) return k;
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDisable(GL_BLEND);
    struct slot *o = &s->out[k];
    if (neural_frame(s, snap, o, k, ow, oh, sharp, slot) == 0) return 0;
    /* the app has its buffer back by now, so this frame is only in the snapshot: SGSR 1 draws it from there (dropped, a pass that kept failing froze the window) */
    int w, h, rc = -1;
    if (s->fast2d_prog && nn_snap_size(s->nn, snap, &w, &h) == 0) {
        sh_up_pass(s, GL_TEXTURE_2D, nn_snap_tex(s->nn, snap), w, h, o, ow, oh, sharp);
        gpu_wait(s);
        o->busy = 1;
        o->used = ++s->tick;
        s->last = k;
        *slot = k;
        rc = 0;
    }
    nn_failed(s);
    return rc;
}

static void slot_trim(struct sharpen *s, int i)
{
    slot_free(s, &s->out[i]);
    __atomic_or_fetch(&s->trimmed, 1u << i, __ATOMIC_RELAXED);
}

/* apklayer patch: the ring gives back what the window no longer needs: every 512 picks the free slots of another size, and those beyond one more than were
 * held at once in the last two stretches (a depth of 9 at 20 fps, then 2 at 60: up to 27 MB a slot at 2136x3200). Called with slot k just picked */
static void slots_trim(struct sharpen *s, int k, int ow, int oh)
{
    int held = 1, made = 0;
    for (int i = 0; i < SLOTS; i++) { held += s->out[i].busy && i != k; made += s->out[i].bo && s->out[i].w == ow && s->out[i].h == oh; }
    if (held > s->peak) s->peak = held;
    if (++s->picks < 512) return;
    int keep = (s->peak > s->peak0 ? s->peak : s->peak0) + 1;
    s->peak0 = s->peak; s->peak = held; s->picks = 0;
    for (;;) {
        int f = -1;
        for (int i = 0; i < SLOTS; i++) {
            struct slot *o = &s->out[i];
            if (o->busy || !o->bo || i == k) continue;
            if (o->w == ow && o->h == oh ? made <= keep : s->tick - o->used < 512) continue;
            if (f < 0 || o->used < s->out[f].used) f = i;
        }
        if (f < 0) return;
        if (s->out[f].w == ow && s->out[f].h == oh) made--;
        slot_trim(s, f);
    }
}

/* the least recently used free output slot, its dmabuf made for ow x oh; -2: all are with the compositor (or those there are, and no more can be made), -1: no buffer could be made */
static int pick_slot(struct sharpen *s, int ow, int oh, int *fresh)
{
    static int said_busy;
    int k = -1;
    for (int i = 0; i < SLOTS; i++) if (!s->out[i].busy && (k < 0 || s->out[i].used < s->out[k].used)) k = i;  /* not the slot just released: the compositor may still read it */
    /* apklayer patch (frame generation): a free slot already made at this size first (least recently used among them), so the larger ring only makes the
     * buffers a window really holds at once (each is 20 MB at 3440x1440) */
    int made = -1;
    for (int i = 0; i < SLOTS; i++)
        if (!s->out[i].busy && s->out[i].bo && s->out[i].w == ow && s->out[i].h == oh && (made < 0 || s->out[i].used < s->out[made].used)) made = i;
    if (made >= 0) k = made;
    else  /* none at this size: a free buffer of another size goes for the new one, before an empty slot is filled (a resized window kept both sets) */
        for (int i = 0, old = -1; i < SLOTS; i++)
            if (!s->out[i].busy && s->out[i].bo && (old < 0 || s->out[i].used < s->out[old].used)) k = old = i;
    if (k < 0) {  /* the compositor holds them all: the newest frame waits for a release */
        if (!said_busy++) fprintf(stderr, "[sharpen] all %d output buffers are held by the compositor: the newest frame waits for a release\n", SLOTS);
        return -2;
    }
    struct slot *o = &s->out[k];
    int ring = ring_has(s, ow, oh);  /* there are buffers of this size, all held: where no more can be made, the picture waits for one of them */
    *fresh = 0;
    if (!o->bo || o->w != ow || o->h != oh) {
        if (nobuf(s, ow, oh)) return ring ? -2 : -1;  /* failed at this size a moment ago: not three 4-byte-per-pixel allocations again on every frame */
        if (slot_make(s, o, ow, oh) < 0) {
            slot_free(s, o);
            s->nobuf_s = s->nobuf_w != ow || s->nobuf_h != oh || s->nobuf_s <= 0 ? 2 : s->nobuf_s * 4 > 300 ? 300 : s->nobuf_s * 4;
            s->nobuf_w = ow; s->nobuf_h = oh; s->nobuf_until = sh_now() + s->nobuf_s;
            fprintf(stderr, "[sharpen] no output buffer %dx%d (%d modifiers offered, gl error 0x%x): tried again in %.0f s\n", ow, oh, s->accept_n, glGetError(), s->nobuf_s);
            return ring ? -2 : -1;
        }
        if (s->nobuf_w == ow && s->nobuf_h == oh) s->nobuf_w = s->nobuf_h = 0;
        *fresh = 1;
        __atomic_or_fetch(&s->trimmed, 1u << k, __ATOMIC_RELAXED);  /* a new buffer: the wl_buffer of the old one goes, also when this picture is never shown */
    }
    slots_trim(s, k, ow, oh);
    return k;
}

/* The filter's budget (apklayer patch): a pass that takes over FLT_BUDGET ms a frame (a weak GPU at a large output under a game) takes the GPU from the game.
 * The cost is the pass's GPU time (timer queries), the fence's wall time where they do not work; after 12 frames in a row over it the window is shown
 * unfiltered */
#define FLT_BUDGET 16.0  /* APKLAYER_SHARPEN_BUDGET_MS sets it, 0 turns the guard off */
#define FLT_WARMUP 4      /* frames not counted at a new output size: output buffers and first-use shader work */
static void flt_size(struct sharpen *s, int ow, int oh)
{
    if (ow == s->flt_ow && oh == s->flt_oh) return;
    s->flt_ow = ow; s->flt_oh = oh;  /* a new size (a resize, another render scale): measured from scratch, a window that gave up tries again */
    s->flt_ms = 0; s->flt_gms = 0; s->flt_nogpu = 0;
    s->flt_slow = 0;
    s->flt_skip = FLT_WARMUP;
}

static void flt_timed(struct sharpen *s, const struct timespec *t0, int fresh, int iw, int ih, int ow, int oh)
{
    static double budget = -1;
    if (budget < 0) { const char *e = getenv("APKLAYER_SHARPEN_BUDGET_MS"); budget = e && *e ? atof(e) : FLT_BUDGET; }
    if (budget <= 0) return;
    double gus = gt_take(&s->flt_time);  /* a frame or two old: the queries are collected without waiting */
    if (s->flt_skip > 0 || fresh) { if (s->flt_skip > 0) s->flt_skip--; return; }  /* warm-up or a newly made output buffer: not the filter's steady cost */
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0->tv_sec) * 1000 + (double)(t1.tv_nsec - t0->tv_nsec) / 1e6;
    s->flt_ms = s->flt_ms ? s->flt_ms * 0.8 + ms * 0.2 : ms;
    if (gus >= 0) { s->flt_gms = s->flt_gms ? s->flt_gms * 0.8 + gus / 1000 * 0.2 : gus / 1000; s->flt_nogpu = 0; }
    else if (s->flt_time.state == 1 && ++s->flt_nogpu < 8) return;  /* the GPU time is still in flight: no decision on the wall time alone */
    double cost = gus >= 0 ? s->flt_gms : s->flt_ms;  /* the GPU time where timer queries work, the fence's wall time as the fallback */
    s->flt_slow = cost > budget ? s->flt_slow + 1 : 0;
    if (s->flt_slow < 12) return;  /* it stays at 12: render_impl and sharpen_gave_up stop the filter for this size */
    fprintf(stderr, "[sharpen] the filter takes %.1f ms per frame at %dx%d -> %dx%d (GPU %.1f ms%s, wall %.1f ms, budget %.1f): the window is shown unfiltered\n", cost, iw, ih, ow, oh, s->flt_gms,
            s->flt_time.state == 1 ? "" : ": no timer queries", s->flt_ms, budget);
}

int sharpen_gave_up(struct sharpen *s, int ow, int oh)
{
    return s && ((s->flt_slow >= 12 && s->flt_ow == ow && s->flt_oh == oh) || (nobuf(s, ow, oh) && !ring_has(s, ow, oh)));
}

static int render_impl(struct sharpen *s, int buf, int ow, int oh, float sharpness, int *slot, int *fresh)
{
    static int said_in;
    if (!s || !s->ready || buf < 0 || buf >= BUFS || !s->in[buf].image || ow <= 0 || oh <= 0) {
        if (!said_in++) fprintf(stderr, "[sharpen] nothing to draw: buffer %d %s\n", buf, s && buf >= 0 && buf < BUFS && s->in[buf].image ? "ok" : "not imported");
        return -1;
    }
    flt_size(s, ow, oh);
    if (s->flt_slow >= 12) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    sh_up_sync(s);
    int iw = s->in[buf].w, ih = s->in[buf].h;
    int shrink = iw > ow || ih > oh;  /* render scale above 100 */
    int neural = ow > iw && oh > ih && nn_available(s);
    if (shrink ? !s->down_prog : !neural && !s->fast_prog) return -1;  /* its shader does not build */
    int k = pick_slot(s, ow, oh, fresh);
    if (k < 0) return k;
    struct slot *o = &s->out[k];
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDisable(GL_BLEND);
    if (neural) {
        if (nn_capture(s->nn, s->in[buf].tex, iw, ih, 0, s->vbo) == 0 && (nn_aa(s, 0, ow), 1) && neural_frame(s, 0, o, k, ow, oh, sharpness, slot) == 0) return 0;
        nn_failed(s);
        if (!s->fast_prog) return -1;
    }
    if (shrink) {  /* the larger picture is shrunk with the Lanczos 2 area filter, then anti-aliased */
        int aa = s->aa_off ? 0 : s->cmaa && !s->aa_smaa ? 2 : s->smaa ? 1 : 0;
        static int said_aa, said_cmaa;
        if (!s->aa_off && !s->cmaa && s->smaa && !said_cmaa++) fprintf(stderr, "[sharpen] CMAA2 needs OpenGL ES 3.1 compute, not available here: SMAA ultra runs\n");
        if (!s->aa_off && !s->smaa && !said_aa++) fprintf(stderr, "[sharpen] SMAA unavailable on this GPU: no anti-aliasing\n");
        GLuint dst = aa ? rt_ensure(&s->t0, ow, oh) : o->fbo;  /* t0: the shrunk picture waits there for its anti-aliasing */
        if (!dst) { aa = 0; dst = o->fbo; }
        glBindFramebuffer(GL_FRAMEBUFFER, dst);
        glViewport(0, 0, ow, oh);
        glUseProgram(s->down_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->in[buf].tex);
        glUniform1i(glGetUniformLocation(s->down_prog, "tex"), 0);
        glUniform2f(glGetUniformLocation(s->down_prog, "src"), (float)iw, (float)ih);
        glUniform2f(glGetUniformLocation(s->down_prog, "scl"), (float)ow / (float)iw, (float)oh / (float)ih);
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        draw();
        if (aa) post_run(s, o->fbo, ow, oh, (float)ow / (float)iw, aa);
        gpu_end(s);
    } else {  /* SGSR 1 (sharpen_fast.h): one pass into the output, nothing else */
        struct timespec ft0;
        clock_gettime(CLOCK_MONOTONIC, &ft0);
        gt_begin(&s->flt_time);
        gm_mark(&s->passes, "start");  /* APKLAYER_SHARPEN_PASSTIME */
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glViewport(0, 0, ow, oh);
        sh_discard(s);
        glActiveTexture(GL_TEXTURE0);
        GLuint fp = sh_fast_bind(s, buf);
        glUseProgram(fp);
        glUniform1i(glGetUniformLocation(fp, "tex"), 0);
        glUniform2f(glGetUniformLocation(fp, "src"), (float)iw, (float)ih);
        glUniform1f(glGetUniformLocation(fp, "sharp"), sh_sgsr_sharpness(sharpness));
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gm_mark(&s->passes, "sgsr1");
        gt_end(&s->flt_time);
        gm_frame(&s->passes);
        gpu_end(s);  /* the compositor reads the dmabuf next: no explicit sync here (async: the window commits when the fence signals) */
        if (s->fence >= 0) { s->pend_timed = 1; s->pend_t0 = ft0; s->pend_fresh = *fresh; s->pend_iw = iw; s->pend_ih = ih; s->pend_ow = ow; s->pend_oh = oh; }
        else flt_timed(s, &ft0, *fresh, iw, ih, ow, oh);
    }
    o->busy = 1;
    o->used = ++s->tick;
    s->last = k;
    *slot = k;
    return 0;
}


int sharpen_slot_info(struct sharpen *s, int slot, struct sharpen_out *out)
{
    if (!s || slot < 0 || slot >= SLOTS || !s->out[slot].bo) return -1;
    struct slot *o = &s->out[slot];
    out->fd = dup(o->fd);
    out->w = o->w; out->h = o->h;
    out->fourcc = DRM_FORMAT_XRGB8888; out->stride = o->stride; out->offset = gbm_bo_get_offset(o->bo, 0); out->modifier = o->modifier;
    return out->fd < 0 ? -1 : 0;
}

int sharpen_slots_free(struct sharpen *s)
{
    int n = 0;
    if (!s) return 0;
    for (int i = 0; i < SLOTS; i++) n += !s->out[i].busy;  /* no lock, as sharpen_slot_release: the neural thread holds it for a whole run */
    return n;
}

void sharpen_slot_release(struct sharpen *s, int slot)
{
    if (s && slot >= 0 && slot < SLOTS) s->out[slot].busy = 0;
}

static int readback_impl(struct sharpen *s, int slot, void *rgba)
{
    if (!s || !s->ready || slot < 0 || slot >= SLOTS || !s->out[slot].fbo) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    glBindFramebuffer(GL_FRAMEBUFFER, s->out[slot].fbo);
    glReadPixels(0, 0, s->out[slot].w, s->out[slot].h, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
    return glGetError() == GL_NO_ERROR ? 0 : -1;
}

/* the helpers sharpen_fg.c uses (sharpen_int.h) */
GLuint sh_program(const char *fs) { return program(fs); }
GLuint sh_program_2d(const char *fs) { return program_2d(fs); }
GLuint sh_program_start(const char *fs) { return program_start(fs); }
GLuint sh_program_start_2d(const char *fs) { return program_by(program_start, fs, 0, 1); }
GLuint sh_program_start_vs(const char *vs, const char *fs, int is2d)
{
    char *t = source_as(fs, 0, is2d);
    GLuint g = t ? program_start_vs(vs, t) : 0;
    free(t);
    return g;
}
GLuint sh_rt_ensure(struct rt *r, int w, int h) { return rt_ensure(r, w, h); }
int sh_pick_slot(struct sharpen *s, int ow, int oh, int *fresh) { return pick_slot(s, ow, oh, fresh); }
int sh_slot_make(struct sharpen *s, struct slot *o, int w, int h) { return slot_make(s, o, w, h); }
void sh_slot_free(struct sharpen *s, struct slot *o) { slot_free(s, o); }
void sh_slot_trim(struct sharpen *s, int i) { slot_trim(s, i); }
uint32_t sharpen_trimmed(struct sharpen *s) { return s && __atomic_load_n(&s->trimmed, __ATOMIC_RELAXED) ? __atomic_exchange_n(&s->trimmed, 0, __ATOMIC_RELAXED) : 0; }
void sh_gpu_end(struct sharpen *s) { gpu_end(s); }
void sh_draw(void) { draw(); }


int sharpen_import(struct sharpen *s, int buf, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = import_impl(s, buf, fourcc, w, h, n, fds, strides, offsets, mod));
    return rc;
}

void sharpen_forget(struct sharpen *s, int buf)
{
    if (!s) return;
    LOCKED(s, forget_impl(s, buf));
}

int sharpen_render(struct sharpen *s, int buf, int ow, int oh, float sharpness, int *slot, int *fresh)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = render_impl(s, buf, ow, oh, sharpness, slot, fresh));
    return sh_drawn(s, rc, slot);
}

int sharpen_render_async(struct sharpen *s, int buf, int ow, int oh, float sharpness, int *slot, int *fresh, int *fence)
{
    int rc = -1;
    *fence = -1;
    if (!s) return -1;
    pthread_mutex_lock(&s->lock);
    s->async = 1;
    s->fence = -1;
    LOCKED(s, rc = render_impl(s, buf, ow, oh, sharpness, slot, fresh));
    rc = sh_drawn(s, rc, slot);
    s->async = 0;
    if (rc == 0) *fence = s->fence;
    else if (s->fence >= 0) close(s->fence);
    s->fence = -1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void sharpen_render_done(struct sharpen *s)
{
    if (!s || !s->pend_timed) return;  /* nothing to measure: never wait for the neural pass here, which holds the lock for its whole run (pend_timed is this thread's) */
    pthread_mutex_lock(&s->lock);
    if (s->pend_timed) { s->pend_timed = 0; flt_timed(s, &s->pend_t0, s->pend_fresh, s->pend_iw, s->pend_ih, s->pend_ow, s->pend_oh); }
    pthread_mutex_unlock(&s->lock);
}


int sharpen_neural_capture(struct sharpen *s, int buf, int ow, int oh, int snap)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = capture_impl(s, buf, ow, oh, snap));
    return s->lost ? -1 : rc;  /* the snapshot went with the context: the app's buffer is still here to show */
}

int sharpen_render_snapshot(struct sharpen *s, int snap, int ow, int oh, float sharpness, int *slot, int *fresh)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = render_snap_impl(s, snap, ow, oh, sharpness, slot, fresh));
    return sh_drawn(s, rc, slot);
}

int sharpen_readback(struct sharpen *s, int slot, void *rgba)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = readback_impl(s, slot, rgba));
    return rc;
}

void sharpen_close(struct sharpen *s)
{
    if (!s) return;
#ifdef HAVE_SHARPEN_ZFG
    zfg_close(s->zfg);
    s->zfg = NULL;
#endif
    if (s->ready) {
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
        for (int i = 0; i < BUFS; i++) forget_impl(s, i);
        for (int i = 0; i < SLOTS; i++) slot_free(s, &s->out[i]);
        for (int i = 0; i < MIDS; i++) if (s->gmid[i].bo) slot_free(s, &s->gmid[i]);
#ifdef HAVE_SHARPEN_ZFG
        for (int i = 0; i < BUFS; i++) if (s->zst[i].bo) slot_free(s, &s->zst[i]);
        for (int i = 0; i < MIDS; i++) {
            if (s->zmid[i].bo) slot_free(s, &s->zmid[i]);
            if (s->zrd[i] >= 0) close(s->zrd[i]);
        }
        if (s->omid.bo) slot_free(s, &s->omid);
#endif
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglDestroyContext(s->dpy, s->ctx);
        eglTerminate(s->dpy);
        gbm_device_destroy(s->gbm);
        close(s->drm_fd);
    }
    free(s->smaa);
    free(s->flow);  /* its GL objects went with the context */
    free(s->feather);
    cmaa_free(s->cmaa);
    nn_free(s->nn);
    tmpl_free(s->tmpl_nn);
    free(s);
}
