/* The upscale pass: see sharpen.h. EGL on the first render node that imports the app's dmabuf, two GLES2 passes: FSR 1's EASU upscale into an
 * intermediate texture, then its RCAS sharpening into one of the exportable dmabufs (a source larger than the output is shrunk with an area filter instead). */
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

#define BUFS 8
#define SLOTS 16  /* 8 before frame generation, which holds up to three filtered pictures as blend sources and draws up to 9 ahead (apklayer patch); slots are made on demand */
#define DRM_FORMAT_XRGB8888 0x34325258u

struct slot {
    struct gbm_bo *bo;
    EGLImage image;
    GLuint tex, fbo;
    int fd, w, h, busy;
    uint64_t used;  /* the render count of its last use (the least recently used free slot is drawn into next) */
    uint32_t stride;
    uint64_t modifier;
};


struct sharpen {
    pthread_mutex_t lock;                         /* recursive: the neural window renders on its own thread (sharpen_win.c) while the main thread imports and forgets buffers; the context is bound only inside a locked call */
    int drm_fd;
    struct gbm_device *gbm;
    EGLDisplay dpy;
    EGLContext ctx;
    int ready;
    PFNEGLCREATEIMAGEKHRPROC create_image;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target;
    PFNEGLCREATESYNCKHRPROC create_sync;      /* native fences: wait for the GPU asleep in poll(), glFinish spins a CPU core on NVIDIA */
    PFNEGLDESTROYSYNCKHRPROC destroy_sync;
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC dup_fence;
    struct { EGLImage image; GLuint tex; int w, h; uint32_t fourcc; } in[BUFS];
#ifdef HAVE_SHARPEN_ZFG
    struct zfg_buf zin[BUFS];                     /* the app buffers as ZeroFG imports them (one plane; fd -1: none) */
    struct zfg *zfg; int zfg_tried, zfg_fail;     /* frame generation by ZeroFG (sharpen_zfg.h); NULL: our motion pass */
    struct slot zmid;                             /* ZeroFG's picture at its own size, before FS_ZCAS sharpens it into the output slot */
    struct slot omid;                             /* the hybrid's other half: our motion pass's picture at the output size (APKLAYER_FRAMEGEN_HYBRID) */
    int zfg_hyb;                                  /* the hybrid ran: fg_time holds our pass's GL time (framegen_gpu_us adds it) */
    float zfg_hybw;                               /* the hybrid's weight (-1: not read yet; zfg_impl) */
    GLuint zcas_prog;
    PFNEGLWAITSYNCKHRPROC wait_sync;
    struct slot zst[BUFS]; long long zst_id[BUFS]; /* an app buffer without an explicit modifier (Vulkan cannot import it) copied to one, per frame number */
#endif
    GLuint up_prog, cas_prog, down_prog, mid_tex, mid_fbo, vbo;
    int mid_w, mid_h;
    uint64_t tick;
    struct cmaa *cmaa;                            /* CMAA2 (ultra), NULL without an ES 3.1 context (then SMAA ultra runs) */
    struct smaa *smaa;                            /* SMAA 1x (sharpen_smaa.c), NULL when its tables or shaders failed */
    GLuint up2d_prog;                             /* EASU reading a GL_TEXTURE_2D: the anti-aliased source (SMAA / CMAA2 run before the upscale) */
    struct rt sm_src;                             /* their output: the source-sized picture before EASU, or the output-sized one before RCAS */
    GLuint blit_prog;                             /* a copy (FS_BLIT), where SMAA / CMAA2 fail */
    struct sflow *flow; int flow_tried;           /* the motion pass of frame generation (sharpen_flow.c); NULL: blends without motion */
    struct gtimer fg_time;                        /* framegen pictures' GPU execution time (framegen_gpu_us) */
    long long fg_ida, fg_idb;                     /* the frame numbers of the next framegen draw's pair (framegen_set_pair; -1 unknown: no motion) */
    int fg_sharp;                                 /* the motion pass's samples sharp (framegen_set_sharp; on by default) */
    GLuint mix2d_prog;                            /* FS_MIX2D: the same blend of two output slots (filtered pictures; framegen_slots_render) */
    GLuint mix_prog;                              /* FS_MIX: mix(in[a], in[b], t), the frame-generation blend (framegen_render, GLES backend only; apklayer patch) */
    struct tmpl *tmpl_nn;                         /* the temporal pass of the neural output (its source is the snapshot, a plain texture) */
    struct tmpl *tmpl;                            /* the temporal pass, NULL where it does not build or APKLAYER_SHARPEN_TEMPORAL=off (a test knob) */
    struct rt t0;                                 /* the filter's output before SMAA / CMAA2 on it */
    int tmp_off;
    int nn_want, nn_want_env, nn_tried, nn_slow;  /* nn_slow: frames in a row over the budget; at 12 the pass is switched off for this window */
    double nn_ms;                                 /* moving average of a neural frame, ms */
    double fsr_ms;                                /* the same for an FSR 1 frame (passes and the GPU wait); fsr_slow: frames in a row over the budget, at 12 the window is shown unfiltered */
    int fsr_slow;
    int fsr_ow, fsr_oh, fsr_skip;                 /* the output size the guard measures (a new one starts it again) and the warm-up frames it does not count */
    struct gmarks passes;                         /* APKLAYER_SHARPEN_PASSTIME=N: each pass's GPU time, printed every N frames (a test knob) */
    struct gtimer fsr_time;                       /* the FSR passes' GPU execution time: the budget's measure where timer queries work (the fence's wall time
                                                   * also holds the wait behind the game's own work in the queue: a busy AMD iGPU tripped the guard on it) */
    double fsr_gms;                               /* its moving average, ms (fsr_ms: the wall time's) */
    int fsr_nogpu;                                /* frames in a row without a GPU time (still in flight): at 8 the wall time decides */
    int fsr_notmp, fsr_good, fsr_back;            /* the guard's first step, the temporal pass dropped (1: its pictures still to free, 2: freed); fsr_good: frames
                                                   * in a row under half the budget since, at 120 it comes back (twice that after each return, fsr_back) */
    double nn_busy, nn_t0;                        /* ms spent in neural frames since nn_t0 (ms, CLOCK_MONOTONIC): the duty-cycle guard */                        /* sharpen_set_neural; the network is made at the first frame that wants it */
    struct nn *nn;                                /* the neural upscale pass (sharpen_nn.c), NULL unless APKLAYER_SHARPEN_NN=1 and ES 3.1 compute and the weights are there */
    GLuint fast_prog;                             /* FS_FAST (sharpen_fast.h): render-filter fast, one pass, no AA / temporal (apklayer patch) */
    int fast, fast_env;                           /* sharpen_set_fast; APKLAYER_SHARPEN_FAST=1 is a test knob */
    int aa_off, aa_smaa;                          /* APKLAYER_SHARPEN_AA=off|smaa: test knobs (FSR 1 alone; SMAA ultra where CMAA2 would run), not settings */
    int fp32;                                     /* the passes in highp, bit 0 EASU, bit 1 RCAS: APKLAYER_SHARPEN_FP16=0 both, =easu / =rcas only that one in 16 bit (A/B) */
    struct slot out[SLOTS];
    int nobuf_w, nobuf_h;                         /* the output size no buffer could be made for (pick_slot does not try it again) */
    int last;
    uint64_t accept[64];
    int accept_n;
    int async, fence;                             /* sharpen_render_async: the pass is submitted, not waited for; fence: its native fence fd (-1: done already) */
    struct timespec pend_t0;                      /* the submitted frame's start and sizes, for the budget guard when its fence signals (sharpen_render_done) */
    int pend_timed, pend_fresh, pend_iw, pend_ih, pend_ow, pend_oh;
};

#ifdef HAVE_SHARPEN_ZFG
/* ZeroFG's picture sharpened (apklayer patch): AMD FidelityFX CAS at its lightest (peak -1/8, no scaling: px is the picture's own texel, the bilinear tap at the
 * output's uv scales), mixed back by amt. ZeroFG's pictures keep 0.76-0.78 of the real frames' detail (mean |Laplacian| on 1080p60 game recordings), ours 0.92;
 * amt 0.6 brings it to 0.94-0.95 (CHANGELOG 2026-12-09). The hybrid (w2 > 0): each tap is mix(ZeroFG's, our motion pass's picture in tex2, w2) first, the
 * two engines' errors are independent enough that their average beats either (Xiph game footage, CHANGELOG 2026-12-09) */
static const char *FS_ZCAS =
    "precision highp float;\n"
    "uniform sampler2D tex; uniform sampler2D tex2; uniform vec2 px; uniform vec2 px2; uniform float amt; uniform float w2; varying vec2 uv;\n"
    "vec3 T(float x, float y) { vec3 z = texture2D(tex, uv + vec2(x, y) * px).rgb; return w2 > 0.0 ? mix(z, texture2D(tex2, uv + vec2(x, y) * px2).rgb, w2) : z; }\n"
    "void main() {\n"
    "  vec3 a = T(-1.0, -1.0), b = T(0.0, -1.0), c = T(1.0, -1.0), d = T(-1.0, 0.0), e = T(0.0, 0.0), f = T(1.0, 0.0), g = T(-1.0, 1.0), h = T(0.0, 1.0), i = T(1.0, 1.0);\n"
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

#include "sharpen_fsr.h"
#include "sharpen_fast.h"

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

static GLuint program(const char *fs)
{
    GLuint v = compile(GL_VERTEX_SHADER, VS), f = compile(GL_FRAGMENT_SHADER, fs), p = 0;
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

/* EASU / RCAS with their 16 bit math (mediump, sharpen_fsr.h) or, hp, the same in highp (APKLAYER_SHARPEN_FP16=0); 2d: reading a plain 2D texture (the external-image
 * extension line dropped and the sampler type changed) */
static char *fsr_text(const char *fs, int hp, int is2d)
{
    static const char ext[] = "#extension GL_OES_EGL_image_external : require\n", mp[] = "precision mediump float;", hpl[] = "precision highp float;  ";
    char *t = strdup(fs), *q;
    if (!t) return NULL;
    if (hp && (q = strstr(t, mp))) memcpy(q, hpl, sizeof mp - 1);  /* the same length (two spaces more) */
    if (!is2d) return t;
    if ((q = strstr(t, ext))) memmove(q, q + sizeof ext - 1, strlen(q + sizeof ext - 1) + 1);
    while ((q = strstr(t, "samplerExternalOES"))) { memcpy(q, "sampler2D", 9); memmove(q + 9, q + 18, strlen(q + 18) + 1); }
    return t;
}

static GLuint program_fsr(const char *fs, int hp, int is2d)
{
    char *t = fsr_text(fs, hp, is2d);
    GLuint g = t ? program(t) : 0;
    free(t);
    return g;
}

static GLuint program_2d(const char *fs) { return program_fsr(fs, 0, 1); }

struct sharpen *sharpen_open(void)
{
    struct sharpen *s = calloc(1, sizeof *s);
    if (s) { pthread_mutexattr_t a; pthread_mutexattr_init(&a); pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE); pthread_mutex_init(&s->lock, &a); pthread_mutexattr_destroy(&a); }
    if (s) { const char *t = getenv("APKLAYER_SHARPEN_TEMPORAL"); s->tmp_off = t && !strcmp(t, "off"); s->fg_sharp = 1; }
    if (s) { const char *t = getenv("APKLAYER_SHARPEN_FAST"); s->fast = s->fast_env = t && !strcmp(t, "1"); }
    if (s) { const char *t = getenv("APKLAYER_SHARPEN_FP16"); s->fp32 = !t ? 0 : !strcmp(t, "0") ? 3 : !strcmp(t, "easu") ? 2 : !strcmp(t, "rcas") ? 1 : 0; }
    if (s) { const char *a = getenv("APKLAYER_SHARPEN_AA"); s->aa_off = a && !strcmp(a, "off"); s->aa_smaa = a && !strcmp(a, "smaa"); s->drm_fd = -1; for (int i = 0; i < SLOTS; i++) s->out[i].fd = -1; }
#ifdef HAVE_SHARPEN_ZFG
    if (s) { s->zmid.fd = s->omid.fd = -1; s->zfg_hybw = -1; }
    if (s) for (int i = 0; i < BUFS; i++) { s->zin[i].fd = -1; s->zst[i].fd = -1; s->zst_id[i] = -2; }
#endif
    return s;
}

static const EGLint kCtx[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
static const EGLint kCtx31[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE };  /* tried first: CMAA2 needs compute; the GLES2 shaders run in it unchanged (APKLAYER_SHARPEN_ES2 skips it) */

/* the device's context, made current; 0 on failure */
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
    EGLContext ctx = getenv("APKLAYER_SHARPEN_ES2") ? EGL_NO_CONTEXT : eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, kCtx31);
    if (ctx != EGL_NO_CONTEXT && !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) { eglDestroyContext(dpy, ctx); ctx = EGL_NO_CONTEXT; }
    if (ctx == EGL_NO_CONTEXT) ctx = eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, kCtx);
    if (ctx == EGL_NO_CONTEXT || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) goto fail_term;
    const char *gl = (const char *)glGetString(GL_EXTENSIONS);
    if (!gl || !strstr(gl, "GL_OES_EGL_image_external") || !strstr(gl, "GL_OES_EGL_image")) { eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); eglDestroyContext(dpy, ctx); goto fail_term; }
    s->drm_fd = fd; s->gbm = gbm; s->dpy = dpy; s->ctx = ctx;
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

/* The slow part (device probe with a sample buffer, context, shaders), callable from a helper thread; the context is left unbound, the next call
 * on any thread binds it. */
int sharpen_prepare(struct sharpen *s, uint32_t fourcc, int w, int h, int n, const int *fds, const uint32_t *strides, const uint32_t *offsets, uint64_t mod)
{
    if (!s) return -1;
    if (s->ready) return 0;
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
        s->up_prog = program_fsr(FS_UP, s->fp32 & 1, 0);
        s->cas_prog = program_fsr(FS_CAS, s->fp32 & 2, 0);
        if (!s->up_prog || !s->cas_prog) { if (d) closedir(d); return -1; }
        s->up2d_prog = program_fsr(FS_UP, s->fp32 & 1, 1);
        s->smaa = s->up2d_prog ? smaa_create(program) : NULL;
        s->cmaa = s->smaa ? cmaa_create(program) : NULL;
        fprintf(stderr, "[sharpen] %s; FSR 1 math %s; SMAA %s, CMAA2 %s\n", glGetString(GL_VERSION), (const char *[]){ "16 bit", "16 bit RCAS only", "16 bit EASU only", "32 bit" }[s->fp32], s->smaa ? "ready" : "unavailable", s->cmaa ? "ready" : "unavailable (needs OpenGL ES 3.1 compute)");
        s->blit_prog = program(FS_BLIT);
#ifdef HAVE_SHARPEN_ZFG
        s->zcas_prog = program(FS_ZCAS);  /* 0 if it does not build: ZeroFG's picture goes into the slot unsharpened */
#endif
        s->fast_prog = program(FS_FAST);  /* 0 if it does not build: FSR 1 runs */
        s->mix_prog = program(FS_MIX);  /* framegen's blends; 0 if one does not build, framegen_impl just declines then */
        s->mix2d_prog = program(FS_MIX2D);
        s->tmpl = s->tmp_off ? NULL : tmpl_create(program, 0);
        { char *c = fsr_text(FS_CAS, s->fp32 & 2, 0); if (c) tmpl_fuse(s->tmpl, c); free(c); }  /* RCAS inside the temporal pass (ES 3) */
        s->tmpl_nn = s->tmp_off ? NULL : tmpl_create(program, 1);
        { const char *e = getenv("APKLAYER_SHARPEN_NN"); s->nn_want = s->nn_want_env = e && !strcmp(e, "1"); }  /* a test knob; the setting arrives through sharpen_set_neural */
        s->down_prog = program(FS_DOWN);  /* optional: without it a larger source is shrunk by EASU's own `down` branch */
        static const GLfloat tri[] = { -1, -1, 3, -1, -1, 3 };
        glGenBuffers(1, &s->vbo);
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glBufferData(GL_ARRAY_BUFFER, sizeof tri, tri, GL_STATIC_DRAW);
        glFinish();
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);  /* unbound: the thread that renders binds it */
        s->ready = 1;
        fprintf(stderr, "[sharpen] using %s\n", path);
    }
    if (d) closedir(d);
    return s->ready ? 0 : -1;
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
    glDeleteTextures(1, &s->in[buf].tex);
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

/* The GPU work is done when this returns; the thread sleeps meanwhile (a native fence fd in poll) where the driver has them. */
static void gpu_wait(struct sharpen *s)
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
                do r = poll(&pf, 1, 1000); while (r < 0 && errno == EINTR);
                close(fd);
                if (r > 0) return;
            }
        }
    }
    glFinish();
}

/* The end of a pass: waited for (gpu_wait) or, for sharpen_render_async, a native fence fd of it in s->fence (-1: the GPU is done, glFinish where the
 * driver has no native fences). The shell's main thread never waits for the GPU then: the window commits when the fence signals (sharpen_win.c). */
static void gpu_end(struct sharpen *s)
{
    s->fence = -1;
    if (!s->async) { gpu_wait(s); return; }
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

/* The post pass (GLES backend): SMAA / CMAA2 on the filter's output (the downscale path: no place before an upscale), t0 into the output. */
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
static int aa_run(struct sharpen *s, int ext, GLuint src, int w, int h, int aa, float ratio, GLuint dst)
{
    static int said;
    if (aa == 2 && s->cmaa) {
        if (cmaa_run(s->cmaa, ext, src, w, h, ratio, dst, s->vbo) == 0) return 0;
        if (!said++) fprintf(stderr, "[sharpen] CMAA2 failed (gl error 0x%x): SMAA ultra runs\n", glGetError());
    }
    return smaa_run(s->smaa, rt_ensure, ext, src, w, h, ratio, dst, s->vbo);
}

static void post_run(struct sharpen *s, GLuint out_fbo, int w, int h, float ratio, int aa)
{
    if (aa_run(s, 0, s->t0.tex, w, h, aa, ratio, out_fbo) < 0) { post_tex(s->blit_prog, 0, "tex", s->t0.tex); post_draw(s, s->blit_prog, out_fbo, w, h); }
}

void sharpen_set_fast(struct sharpen *s, int on)
{
    if (s) s->fast = on || s->fast_env;
}

void sharpen_set_neural(struct sharpen *s, int on)
{
    if (s) s->nn_want = on || s->nn_want_env;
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

/* CMAA2 on snapshot `snap` (the source, before the network, as FSR 1's path does): the game's aliased 3D edges would otherwise be enlarged as stairs. APKLAYER_NN_AA=off is a test knob */
static void nn_aa(struct sharpen *s, int snap, int ow)
{
    int w, h, aa = s->aa_off ? 0 : s->cmaa && !s->aa_smaa ? 2 : s->smaa ? 1 : 0;
    const char *e = getenv("APKLAYER_NN_AA");
    nn_snap_aa(s->nn, snap, 0);
    if (!aa || (e && !strcmp(e, "off")) || nn_snap_size(s->nn, snap, &w, &h) < 0) return;
    GLuint f = nn_snap_aa_fbo(s->nn, snap);
    if (f && aa_run(s, 0, nn_snap_tex(s->nn, snap), w, h, aa, (float)ow / (float)w, f) == 0) nn_snap_aa(s->nn, snap, 1);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

/* the intermediate (upscaled, unsharpened) picture at ow x oh, which RCAS reads: EASU's output, or the neural pass's (apklayer patch) */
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

/* the neural pass from snapshot `snap` into output slot k: timed, and ended for this window when it is too slow (the guard) */
static int neural_frame(struct sharpen *s, int snap, struct slot *o, int k, int ow, int oh, float sharp, int *slot)
{
    static int said_nn_on;
    int iw = 0, ih = 0;
    nn_snap_size(s->nn, snap, &iw, &ih);
    if (!said_nn_on++) fprintf(stderr, "[sharpen] neural pass: %dx%d -> %dx%d\n", iw, ih, ow, oh);
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    GLuint mid = sharp > 0 ? mid_ensure(s, ow, oh) : 0;  /* RCAS after the network, as after EASU (the app's render-sharpness; off: none) */
    if (nn_run(s->nn, snap, mid ? mid : o->fbo, ow, oh, s->vbo) != 0) return -1;
    if (mid) cas_draw(s, s->mid_tex, o->fbo, ow, oh, sharp);
    tmpl_run(s->tmpl_nn, rt_ensure, s->vbo, o->tex, o->fbo, ow, oh, nn_snap_tex(s->nn, snap), iw, ih, 0.0f, 0, 0.0f);  /* the shimmer calming, from the raw snapshot */
    gpu_wait(s);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    static int n_nn; static double sum_nn;
    double ms = (double)(t1.tv_sec - t0.tv_sec) * 1000 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
    sum_nn += ms;
    /* a pass over 25 ms a frame (a big window, a GPU busy with a game) is no use: FSR 1 runs for this window */
    s->nn_ms = s->nn_ms ? s->nn_ms * 0.8 + ms * 0.2 : ms;
    s->nn_slow = s->nn_ms > 25.0 ? s->nn_slow + 1 : 0;
    if (s->nn_slow == 12) fprintf(stderr, "[sharpen] the neural pass takes %.0f ms per frame at %dx%d -> %dx%d: FSR 1 runs for this window\n", s->nn_ms, iw, ih, ow, oh);
    if (getenv("APKLAYER_RUNTIME_DEBUG") && n_nn < 10) fprintf(stderr, "[sharpen] neural frame %d: %.1f ms\n", n_nn, ms);
    if (getenv("APKLAYER_RUNTIME_DEBUG") && ++n_nn % 30 == 0) { fprintf(stderr, "[sharpen] neural pass: %.1f ms per frame (last 30)\n", sum_nn / 30); sum_nn = 0; }
    o->busy = 1;
    o->used = ++s->tick;
    s->last = k;
    *slot = k;
    if (s->nn_slow == 12) {  /* the pass is over for this window: its feature maps (1.5 GB for a 4K source), snapshots and temporal pictures go */
        nn_free(s->nn);
        s->nn = NULL;
        tmpl_drop(s->tmpl_nn);
        glFinish();  /* once: without it the driver (NVIDIA) frees them after FSR 1's pictures were made, and keeps 500 MB more */
    }
    return 0;
}

static int pick_slot(struct sharpen *s, int ow, int oh, int *fresh);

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
        if (!s->nn) fprintf(stderr, "[sharpen] neural upscaler unavailable: FSR 1 runs\n");
    }
    return s->nn != NULL;
}

/* snapshot `snap` of app buffer `buf` for the neural pass (render thread, sharpen_win.c): 0 when taken and the GPU has copied it (the app's buffer is free to go back at
 * once); -1 when the neural pass cannot take this frame (not wanted, unavailable, too slow, no upscale): the caller shows it the usual way */
static int capture_impl(struct sharpen *s, int buf, int ow, int oh, int snap)
{
    if (!s || !s->ready || buf < 0 || buf >= BUFS || !s->in[buf].image || ow <= 0 || oh <= 0) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    if (!nn_available(s) || !(ow > s->in[buf].w && oh > s->in[buf].h) || (s->nobuf_w == ow && s->nobuf_h == oh)) return -1;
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
    return neural_frame(s, snap, &s->out[k], k, ow, oh, sharp, slot);
}

/* the least recently used free output slot, its dmabuf made for ow x oh; -2: all are with the compositor, -1: no buffer could be made */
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
    if (k < 0) {  /* the compositor holds them all: the newest frame waits for a release */
        if (!said_busy++) fprintf(stderr, "[sharpen] all %d output buffers are held by the compositor: the newest frame waits for a release\n", SLOTS);
        return -2;
    }
    struct slot *o = &s->out[k];
    *fresh = 0;
    if (!o->bo || o->w != ow || o->h != oh) {
        if (s->nobuf_w == ow && s->nobuf_h == oh) return -1;  /* failed at this size before: not three 4-byte-per-pixel allocations again on every frame */
        if (slot_make(s, o, ow, oh) < 0) { slot_free(s, o); s->nobuf_w = ow; s->nobuf_h = oh; fprintf(stderr, "[sharpen] no output buffer %dx%d (%d modifiers offered, gl error 0x%x)\n", ow, oh, s->accept_n, glGetError()); return -1; }
        *fresh = 1;
    }
    return k;
}

/* FSR 1's budget (apklayer patch): a pass that takes over FSR_BUDGET ms a frame (a weak GPU at a large output: Vega 8 iGPU, 1720x720 -> 3440x1440 under a game,
 * ~45 ms) holds the shell's main thread that long each frame and takes the GPU from the game. The cost is the passes' GPU time (timer queries), the fence's
 * wall time where they do not work; after 12 frames in a row over it the temporal pass is dropped (back after 120 frames under half the budget), after 12 more
 * the window is shown unfiltered */
#define FSR_BUDGET 16.0  /* APKLAYER_SHARPEN_BUDGET_MS sets it, 0 turns the guard off */
#define FSR_WARMUP 4      /* frames not counted at a new output size: output buffers, the intermediate texture and first-use shader work */
static void fsr_size(struct sharpen *s, int ow, int oh)
{
    if (ow == s->fsr_ow && oh == s->fsr_oh) return;
    s->fsr_ow = ow; s->fsr_oh = oh;  /* a new size (a resize, another render scale): measured from scratch, a window that gave up tries again */
    s->fsr_ms = 0; s->fsr_gms = 0; s->fsr_nogpu = 0;
    s->fsr_slow = 0;
    s->fsr_skip = FSR_WARMUP;
    s->fsr_notmp = 0; s->fsr_good = 0; s->fsr_back = 0;  /* the temporal pass comes back (tmpl_run makes its pictures again) */
}

static void fsr_timed(struct sharpen *s, const struct timespec *t0, int fresh, int iw, int ih, int ow, int oh)
{
    static double budget = -1;
    if (budget < 0) { const char *e = getenv("APKLAYER_SHARPEN_BUDGET_MS"); budget = e && *e ? atof(e) : FSR_BUDGET; }
    if (budget <= 0) return;
    double gus = gt_take(&s->fsr_time);  /* a frame or two old: the queries are collected without waiting */
    if (s->fsr_skip > 0 || fresh) { if (s->fsr_skip > 0) s->fsr_skip--; return; }  /* warm-up or a newly made output buffer: not the filter's steady cost */
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (double)(t1.tv_sec - t0->tv_sec) * 1000 + (double)(t1.tv_nsec - t0->tv_nsec) / 1e6;
    s->fsr_ms = s->fsr_ms ? s->fsr_ms * 0.8 + ms * 0.2 : ms;
    if (gus >= 0) { s->fsr_gms = s->fsr_gms ? s->fsr_gms * 0.8 + gus / 1000 * 0.2 : gus / 1000; s->fsr_nogpu = 0; }
    else if (s->fsr_time.state == 1 && ++s->fsr_nogpu < 8) return;  /* the GPU time is still in flight: no decision on the wall time alone */
    double cost = gus >= 0 ? s->fsr_gms : s->fsr_ms;  /* the GPU time where timer queries work, the fence's wall time as the fallback */
    s->fsr_slow = cost > budget ? s->fsr_slow + 1 : 0;
    if (s->fsr_notmp) {  /* the temporal pass is off: it comes back after 120 frames in a row under half the budget (240, 480, 960 after each return) */
        s->fsr_good = cost < budget / 2 ? s->fsr_good + 1 : 0;
        if (s->fsr_good >= 120 << (s->fsr_back < 3 ? s->fsr_back : 3)) {
            static int said_back;
            if (said_back++ < 4) fprintf(stderr, "[sharpen] the filter takes %.1f ms per frame (GPU %.1f, wall %.1f) at %dx%d -> %dx%d: the temporal pass is on again\n", cost, s->fsr_gms, s->fsr_ms, iw, ih, ow, oh);
            s->fsr_notmp = 0; s->fsr_good = 0; s->fsr_slow = 0; s->fsr_back++;
        }
    }
    if (s->fsr_slow < 12) return;
    int tmp = s->tmpl && !s->fsr_notmp && !(s->fast && s->fast_prog) && iw <= ow && ih <= oh;  /* the temporal pass ran on these frames (render_impl; never with render-filter fast) */
    fprintf(stderr, "[sharpen] the filter takes %.1f ms per frame at %dx%d -> %dx%d (GPU %.1f ms%s, wall %.1f ms, budget %.1f): %s\n", cost, iw, ih, ow, oh, s->fsr_gms,
            s->fsr_time.state == 1 ? "" : ": no timer queries", s->fsr_ms, budget, tmp ? "the temporal pass is dropped" : "the window is shown unfiltered");
    if (!tmp) return;  /* fsr_slow stays at 12: render_impl and sharpen_gave_up stop the filter for this size */
    s->fsr_notmp = 1;  /* render_impl frees its pictures (the context current there) */
    s->fsr_slow = 0; s->fsr_good = 0; s->fsr_nogpu = 0;
    s->fsr_ms = 0; s->fsr_gms = 0; s->fsr_skip = FSR_WARMUP;  /* measured afresh without it */
}

int sharpen_gave_up(struct sharpen *s, int ow, int oh)
{
    return s && ((s->fsr_slow >= 12 && s->fsr_ow == ow && s->fsr_oh == oh) || (s->nobuf_w == ow && s->nobuf_h == oh));
}

static int render_impl(struct sharpen *s, int buf, int ow, int oh, float sharpness, int *slot, int *fresh)
{
    static int said_in, said_busy;
    (void)said_busy;
    if (!s || !s->ready || buf < 0 || buf >= BUFS || !s->in[buf].image || ow <= 0 || oh <= 0) {
        if (!said_in++) fprintf(stderr, "[sharpen] nothing to draw: buffer %d %s\n", buf, s && buf >= 0 && buf < BUFS && s->in[buf].image ? "ok" : "not imported");
        return -1;
    }
    fsr_size(s, ow, oh);
    if (s->fsr_slow >= 12) return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    if (s->fsr_notmp == 1) { tmpl_drop(s->tmpl); s->fsr_notmp = 2; }  /* the budget guard's first step (fsr_timed) */
    int k = pick_slot(s, ow, oh, fresh);
    if (k < 0) return k;
    struct slot *o = &s->out[k];
    int shrink = s->down_prog && (s->in[buf].w > ow || s->in[buf].h > oh);  /* render scale above 100: one pass, no EASU */
    if (!shrink && s->fast && s->fast_prog) {  /* render-filter fast (sharpen_fast.h): one pass into the output, nothing else */
        struct timespec ft0;
        clock_gettime(CLOCK_MONOTONIC, &ft0);
        gt_begin(&s->fsr_time);
        gm_mark(&s->passes, "start");
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glViewport(0, 0, ow, oh);
        glDisable(GL_BLEND);
        glUseProgram(s->fast_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->in[buf].tex);
        glUniform1i(glGetUniformLocation(s->fast_prog, "tex"), 0);
        glUniform2f(glGetUniformLocation(s->fast_prog, "src"), (float)s->in[buf].w, (float)s->in[buf].h);
        glUniform2f(glGetUniformLocation(s->fast_prog, "px"), 1.0f / (float)ow, 1.0f / (float)oh);
        glUniform1f(glGetUniformLocation(s->fast_prog, "sharp"), sharpness < 0 ? 0 : sharpness > 1 ? 1 : sharpness);
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        gm_mark(&s->passes, "fast");
        gt_end(&s->fsr_time);
        gm_frame(&s->passes);
        gpu_end(s);
        if (s->fence >= 0) { s->pend_timed = 1; s->pend_t0 = ft0; s->pend_fresh = *fresh; s->pend_iw = s->in[buf].w; s->pend_ih = s->in[buf].h; s->pend_ow = ow; s->pend_oh = oh; }
        else fsr_timed(s, &ft0, *fresh, s->in[buf].w, s->in[buf].h, ow, oh);
        o->busy = 1;
        o->used = ++s->tick;
        s->last = k;
        *slot = k;
        return 0;
    }
    if (!shrink) mid_ensure(s, ow, oh);
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDisable(GL_BLEND);
    int up = ow > s->in[buf].w && oh > s->in[buf].h;  /* an upscale: SMAA / CMAA2 run on the app's buffer before EASU */
    struct timespec ft0;
    clock_gettime(CLOCK_MONOTONIC, &ft0);
    nn_available(s);
    if (s->nn && s->nn_want && up && s->nn_slow < 12) {
        if (nn_capture(s->nn, s->in[buf].tex, s->in[buf].w, s->in[buf].h, 0, s->vbo) == 0 && (nn_aa(s, 0, ow), 1) && neural_frame(s, 0, o, k, ow, oh, sharpness, slot) == 0) return 0;
        static int said_nn;
        if (!said_nn++) fprintf(stderr, "[sharpen] the neural pass failed (gl error 0x%x): FSR 1 runs\n", glGetError());
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    int aa = s->aa_off ? 0 : s->cmaa && !s->aa_smaa ? 2 : s->smaa ? 1 : 0;
    static int said_aa, said_cmaa;
    if (!s->aa_off && !s->cmaa && s->smaa && !said_cmaa++) fprintf(stderr, "[sharpen] CMAA2 needs OpenGL ES 3.1 compute, not available here: SMAA ultra runs\n");
    if (!s->aa_off && !s->smaa && !said_aa++) fprintf(stderr, "[sharpen] SMAA unavailable on this GPU: no anti-aliasing\n");
    GLuint dst = aa && shrink ? rt_ensure(&s->t0, ow, oh) : o->fbo;  /* t0: only a shrunk picture waits there for its anti-aliasing (an upscale is anti-aliased before EASU) */
    if (!dst) { aa = 0; dst = o->fbo; }
    if (shrink) {  /* the larger picture is shrunk with the Lanczos 2 area filter, one pass straight into dst */
        glBindFramebuffer(GL_FRAMEBUFFER, dst);
        glViewport(0, 0, ow, oh);
        glUseProgram(s->down_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->in[buf].tex);
        glUniform1i(glGetUniformLocation(s->down_prog, "tex"), 0);
        glUniform2f(glGetUniformLocation(s->down_prog, "src"), (float)s->in[buf].w, (float)s->in[buf].h);
        glUniform2f(glGetUniformLocation(s->down_prog, "scl"), (float)ow / (float)s->in[buf].w, (float)oh / (float)s->in[buf].h);
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        draw();
        if (aa) post_run(s, o->fbo, ow, oh, (float)ow / (float)s->in[buf].w, aa);
        gpu_end(s);
        o->busy = 1;
        o->used = ++s->tick;
        s->last = k;
        *slot = k;
        return 0;
    }
    /* CMAA2 / SMAA before FSR 1 (AMD: anti-alias the source, then upscale): on the app's buffer when it is smaller than the output (EASU then reads the result),
     * else on the shrunk picture before RCAS */
    gt_begin(&s->fsr_time);  /* the GPU time of the FSR passes, for the budget guard (fsr_timed) */
    gm_mark(&s->passes, "start");
    int inl = aa, aa4 = aa, pre = 0;
    GLuint e_tex = s->in[buf].tex, e_prog = s->up_prog;
    GLenum e_tgt = GL_TEXTURE_EXTERNAL_OES;
    if (inl) {
        aa = 0;
        dst = o->fbo;
        if (up && rt_ensure(&s->sm_src, s->in[buf].w, s->in[buf].h) && aa_run(s, 1, s->in[buf].tex, s->in[buf].w, s->in[buf].h, aa4, (float)ow / (float)s->in[buf].w, s->sm_src.fbo) == 0) {
            e_tex = s->sm_src.tex; e_prog = s->up2d_prog; e_tgt = GL_TEXTURE_2D; inl = 0; pre = 1;
        }
    }
    gm_mark(&s->passes, "aa");  /* APKLAYER_SHARPEN_PASSTIME: the passes one by one */
    /* pass 1: the app's buffer, resampled to the output size */
    glBindFramebuffer(GL_FRAMEBUFFER, s->mid_fbo);
    glViewport(0, 0, ow, oh);
    glUseProgram(e_prog);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(e_tgt, e_tex);
    glUniform1i(glGetUniformLocation(e_prog, "tex"), 0);
    glUniform2f(glGetUniformLocation(e_prog, "src"), (float)s->in[buf].w, (float)s->in[buf].h);
    glUniform1f(glGetUniformLocation(e_prog, "down"), !pre && s->in[buf].w > ow ? (float)s->in[buf].w / (float)ow : 0.0f);
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    gm_mark(&s->passes, "easu");
    GLuint cas_in = s->mid_tex;
    if (inl) {
        glBindTexture(GL_TEXTURE_2D, s->mid_tex);  /* SMAA's blending reads with the bilinear filter */
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        if (rt_ensure(&s->sm_src, ow, oh) && aa_run(s, 0, s->mid_tex, ow, oh, aa4, 1.0f, s->sm_src.fbo) == 0) cas_in = s->sm_src.tex;
        glBindTexture(GL_TEXTURE_2D, s->mid_tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    }
    /* pass 2: sharpened into the output dmabuf, or (fused) inside the temporal pass's first pass, which writes the output itself */
    float cs = sharpness < 0 ? 0 : sharpness > 1 ? 1 : sharpness;
    int tmp = !s->fsr_notmp && s->in[buf].w <= ow && s->in[buf].h <= oh;  /* off under the budget guard's first step; no temporal pass on a downscale: the area filter is stable by itself and the history would only blur it (tests/vm/shimmer.py, 150 %) */
    if (tmp && !aa && tmpl_run(s->tmpl, rt_ensure, s->vbo, o->tex, o->fbo, ow, oh, s->in[buf].tex, s->in[buf].w, s->in[buf].h, sharpness, cas_in, cs) == 0) {
        gm_mark(&s->passes, "rcas+temporal");
    } else {
        glBindFramebuffer(GL_FRAMEBUFFER, dst);
        glViewport(0, 0, ow, oh);
        glUseProgram(s->cas_prog);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, cas_in);
        glUniform1i(glGetUniformLocation(s->cas_prog, "tex"), 0);
        glUniform2f(glGetUniformLocation(s->cas_prog, "px"), 1.0f / (float)ow, 1.0f / (float)oh);
        glUniform1f(glGetUniformLocation(s->cas_prog, "sharp"), cs);
        draw();
        gm_mark(&s->passes, "rcas");
        if (aa) post_run(s, o->fbo, ow, oh, (float)ow / (float)s->in[buf].w, aa);
        if (tmp) tmpl_run(s->tmpl, rt_ensure, s->vbo, o->tex, o->fbo, ow, oh, s->in[buf].tex, s->in[buf].w, s->in[buf].h, sharpness, 0, 0.0f);
        gm_mark(&s->passes, "temporal");
    }
    gt_end(&s->fsr_time);
    gm_frame(&s->passes);
    gpu_end(s);  /* the compositor reads the dmabuf next: no explicit sync here (async: the window commits when the fence signals) */
    if (s->fence >= 0) { s->pend_timed = 1; s->pend_t0 = ft0; s->pend_fresh = *fresh; s->pend_iw = s->in[buf].w; s->pend_ih = s->in[buf].h; s->pend_ow = ow; s->pend_oh = oh; }
    else fsr_timed(s, &ft0, *fresh, s->in[buf].w, s->in[buf].h, ow, oh);
    o->busy = 1;
    o->used = ++s->tick;
    s->last = k;
    *slot = k;
    return 0;
}

#ifdef HAVE_SHARPEN_ZFG
static struct zfg_buf slot_buf(struct sharpen *s, int k)
{
    struct slot *o = &s->out[k];
    struct zfg_buf z = { o->fd, DRM_FORMAT_XRGB8888, o->w, o->h, o->stride, o->bo ? gbm_bo_get_offset(o->bo, 0) : 0, o->modifier };
    return z;
}

/* app buffer buf (frame number id, -1 unknown) as ZeroFG can import it: copied by FS_MIX at t = 0 (exactly in[buf]) into a buffer of a listed modifier at
 * size ow x oh (the caller gives the buffer's own), once per frame number */
static int zfg_stage(struct sharpen *s, int buf, long long id, int ow, int oh, struct zfg_buf *z)
{
    struct slot *o = &s->zst[buf];
    if (!o->bo || o->w != ow || o->h != oh) {
        if (o->bo) slot_free(s, o);
        if (slot_make(s, o, ow, oh) < 0) { slot_free(s, o); return -1; }
        s->zst_id[buf] = -2;
    }
    if (id < 0 || s->zst_id[buf] != id) {
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glViewport(0, 0, ow, oh);
        glUseProgram(s->mix_prog);
        for (int u = 0; u < 2; u++) { glActiveTexture(GL_TEXTURE0 + u); glBindTexture(GL_TEXTURE_EXTERNAL_OES, s->in[buf].tex); }
        glUniform1i(glGetUniformLocation(s->mix_prog, "texA"), 0);
        glUniform1i(glGetUniformLocation(s->mix_prog, "texB"), 1);
        glActiveTexture(GL_TEXTURE0);
        glUniform1f(glGetUniformLocation(s->mix_prog, "t"), 0.0f);
        glUniform1f(glGetUniformLocation(s->mix_prog, "ag"), 0.0f);
        draw();
        s->zst_id[buf] = id;
    }
    struct zfg_buf r = { o->fd, DRM_FORMAT_XRGB8888, o->w, o->h, o->stride, gbm_bo_get_offset(o->bo, 0), o->modifier };
    *z = r;
    return 0;
}

/* Frame generation by ZeroFG (sharpen_zfg.h) into slot k: the pictures are the app's buffers or (src_slots) the filter's output slots, whose GL work it waits
 * for. Its sync fd becomes s->fence (the async callers hand it on; a plain call waits for it). 0, or -1: our motion pass draws it (ZeroFG declined; three
 * failures in a row switch ZeroFG off for this window) */
static int zfg_impl(struct sharpen *s, int a, int b, float t, int k, int src_slots)
{
    struct zfg_buf za = src_slots ? slot_buf(s, a) : s->zin[a], zb = src_slots ? slot_buf(s, b) : s->zin[b], zo = slot_buf(s, k);
    int gl = src_slots;
    if (!s->zfg_tried) {
        s->zfg_tried = 1;
        struct zfg_buf probe = zo;  /* a buffer of ours: the app's may have no explicit modifier */
        if (probe.fd >= 0) s->zfg = zfg_open(&probe);
    }
    if (!s->zfg) return -1;
    if (s->async && zfg_busy(s->zfg)) return -3;  /* pictures drawn ahead fill its contexts: later, never a wait on the main thread */
    /* an app buffer of no explicit modifier, or with metadata planes (fd -1: ZeroFG takes one plane), goes through a copy of ours */
    if (!src_slots && (za.modifier == 0x00ffffffffffffffull || zb.modifier == 0x00ffffffffffffffull || za.fd < 0 || zb.fd < 0)) {
        /* at the app's own size: ZeroFG works on the game's pixels, the blit into the slot scales (a render scale below 100 %: fewer pixels) */
        if (!s->in[a].tex || !s->in[b].tex || zfg_stage(s, a, s->fg_ida, s->in[a].w, s->in[a].h, &za) < 0 || zfg_stage(s, b, s->fg_idb, s->in[b].w, s->in[b].h, &zb) < 0) return -1;
        gl = 1;
    }
    /* APKLAYER_FRAMEGEN_HYBRID: the weight of our motion pass's picture averaged into ZeroFG's (0 off). Default 0.5 on a dedicated GPU (RTX 5060 Ti at
     * 2236x936: 0.69 ms of GPU a picture against 0.31), off on an integrated one (our pass alone takes ~3 ms on mp100's Vega 8, its budget is 3.3) */
    float hyb = s->zfg_hybw;
    if (hyb < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_HYBRID"); hyb = e && *e ? (float)atof(e) : zfg_discrete(s->zfg) ? 0.5f : 0.0f; hyb = hyb < 0 ? 0 : hyb > 1 ? 1 : hyb; s->zfg_hybw = hyb; }
    static float amt_env = -2;  /* APKLAYER_FRAMEGEN_ZFG_SHARP; default 0.6 alone, 0.5 with the hybrid (whose average is sharper: the same 0.95-0.96 of the real frames' detail) */
    if (amt_env < -1) { const char *e = getenv("APKLAYER_FRAMEGEN_ZFG_SHARP"); amt_env = e && *e ? (float)atof(e) : -1; }
    float amt = amt_env >= 0 ? (amt_env > 1 ? 1 : amt_env) : hyb > 0 ? 0.5f : 0.6f;
    int cas = (amt > 0 || hyb > 0) && s->zcas_prog && s->create_sync && s->wait_sync && za.w == zb.w && za.h == zb.h;
    if (cas && (!s->zmid.bo || s->zmid.w != za.w || s->zmid.h != za.h) && slot_make(s, &s->zmid, za.w, za.h) < 0) { slot_free(s, &s->zmid); cas = 0; }
    struct zfg_buf zk = zo;  /* where ZeroFG's picture goes: zmid, then FS_ZCAS into slot k */
    if (cas) zk = (struct zfg_buf){ s->zmid.fd, DRM_FORMAT_XRGB8888, s->zmid.w, s->zmid.h, s->zmid.stride, gbm_bo_get_offset(s->zmid.bo, 0), s->zmid.modifier };
    if (za.fd < 0 || zb.fd < 0 || zk.fd < 0) return -1;
    int wait = -1;
    if (gl || cas) {  /* the filter drew those slots with GL, or GL still reads zmid for a picture drawn ahead: a native fence after that work, else all of it finished here */
        EGLSyncKHR sy = s->create_sync && s->dup_fence ? s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL) : EGL_NO_SYNC_KHR;
        if (sy != EGL_NO_SYNC_KHR) { glFlush(); wait = s->dup_fence(s->dpy, sy); s->destroy_sync(s->dpy, sy); }
        if (wait < 0) glFinish();
    }
    int fence = -1;
    if (zfg_draw(s->zfg, &za, &zb, s->fg_ida >= 0 ? (uint64_t)s->fg_ida + 1 : 0, s->fg_idb >= 0 ? (uint64_t)s->fg_idb + 1 : 0, t, &zk, wait, &fence) < 0) {
        if (++s->zfg_fail >= 3) { fprintf(stderr, "[sharpen] ZeroFG failed 3 times in a row: our motion pass from now on\n"); zfg_close(s->zfg); s->zfg = NULL; }
        return -1;
    }
    s->zfg_fail = 0;
    struct slot *o = &s->out[k];
    int ours = 0;  /* the hybrid's other half, drawn by GL while ZeroFG's Vulkan work runs */
    if (cas && hyb > 0 && s->flow && ((s->omid.bo && s->omid.w == o->w && s->omid.h == o->h) || (slot_free(s, &s->omid), slot_make(s, &s->omid, o->w, o->h) == 0))) {
        int sharp = s->fg_sharp && (src_slots || (s->in[a].w == o->w && s->in[a].h == o->h && s->in[b].w == o->w && s->in[b].h == o->h));
        static float ag = -1;
        if (ag < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_ANTIGHOST"); ag = e && *e ? (float)atof(e) : 1.0f; ag = ag < 0 ? 0 : ag > 1 ? 1 : ag; }
        ours = sflow_draw(s->flow, rt_ensure, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, ag, sharp,
                          o->w, o->h, s->omid.fbo) == 0;
        gt_end(&s->fg_time);  /* the GL timer holds our pass alone (not the wait for ZeroFG below): framegen_gpu_us adds it to ZeroFG's time */
        s->zfg_hyb = 1;
        glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
        glEnableVertexAttribArray(0);
        glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
        glDisable(GL_BLEND);
    }
    if (cas) {  /* GL waits for ZeroFG's work on the GPU (its sync fd as an EGL native fence), then sharpens zmid into slot k */
        if (fence >= 0) {
            const EGLint at[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fence, EGL_NONE };
            EGLSyncKHR sy = s->create_sync(s->dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, at);  /* owns the fd now */
            if (sy == EGL_NO_SYNC_KHR) { struct pollfd p = { fence, POLLIN, 0 }; poll(&p, 1, -1); close(fence); }
            else { s->wait_sync(s->dpy, sy, 0); s->destroy_sync(s->dpy, sy); }
        }
        glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
        glViewport(0, 0, o->w, o->h);
        glUseProgram(s->zcas_prog);
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, ours ? s->omid.tex : s->zmid.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "tex2"), 1);
        glUniform2f(glGetUniformLocation(s->zcas_prog, "px2"), 1.0f / (float)o->w, 1.0f / (float)o->h);
        glUniform1f(glGetUniformLocation(s->zcas_prog, "w2"), ours ? hyb : 0.0f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, s->zmid.tex);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glUniform1i(glGetUniformLocation(s->zcas_prog, "tex"), 0);
        glUniform2f(glGetUniformLocation(s->zcas_prog, "px"), 1.0f / (float)s->zmid.w, 1.0f / (float)s->zmid.h);
        glUniform1f(glGetUniformLocation(s->zcas_prog, "amt"), amt);
        draw();
        gpu_end(s);  /* s->fence for the async callers, else waited for */
        return 0;
    }
    if (s->async) s->fence = fence;
    else if (fence >= 0) { struct pollfd p = { fence, POLLIN, 0 }; poll(&p, 1, -1); close(fence); }
    return 0;
}
#endif

/* Frame generation (apklayer patch): a straight blend mix(in[a], in[b], t) into an output slot, t clamped to 0..1 (0 = a, 1 = b). A single fullscreen-triangle
 * pass with FS_MIX, modelled on render_impl's shrink branch (no FSR/AA/temporal/neural/budget).  Returns the same
 * 0/-1/-2 contract as render_impl. */
static int framegen_impl(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int src_slots)
{
    if (src_slots) {  /* a and b are output slots (filtered pictures at the output size), held by the caller */
        if (!s || !s->ready || !s->mix2d_prog || a < 0 || a >= SLOTS || b < 0 || b >= SLOTS || !s->out[a].fbo || !s->out[b].fbo ||
            s->out[a].w != ow || s->out[a].h != oh || s->out[b].w != ow || s->out[b].h != oh)
            return -1;
    }
    if (!src_slots && (!s || !s->ready || !s->mix_prog || a < 0 || a >= BUFS || b < 0 || b >= BUFS ||
        !s->in[a].image || !s->in[b].image || ow <= 0 || oh <= 0))
        return -1;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    int k = pick_slot(s, ow, oh, fresh);
    if (k < 0) return k;
    gt_begin(&s->fg_time);  /* ended by the callers (framegen_async, framegen_render) */
    struct slot *o = &s->out[k];
    glBindBuffer(GL_ARRAY_BUFFER, s->vbo);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, 0);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    glViewport(0, 0, ow, oh);
    static float ag = -1;
    if (ag < 0) { const char *e = getenv("APKLAYER_FRAMEGEN_ANTIGHOST"); ag = e && *e ? (float)atof(e) : 1.0f; ag = ag < 0 ? 0 : ag > 1 ? 1 : ag; }
    if (!s->flow_tried) {  /* APKLAYER_FRAMEGEN_FLOW=0: the plain blend (a test knob) */
        const char *e = getenv("APKLAYER_FRAMEGEN_FLOW");
        s->flow_tried = 1;
        if (!(e && !strcmp(e, "0"))) { s->flow = sflow_create(program, program_2d); if (!s->flow) fprintf(stderr, "[sharpen] frame generation: no motion pass (a shader did not build): plain blends\n"); }
    }
#ifdef HAVE_SHARPEN_ZFG
    int zr = a != b && t > 0.0f && t < 1.0f ? zfg_impl(s, a, b, t, k, src_slots) : -1;
    if (zr == -3) return -3;  /* ZeroFG busy with pictures drawn ahead: the caller draws this one later */
    if (zr == 0) {
        o->busy = 1;
        o->used = ++s->tick;
        s->last = k;
        *slot = k;
        return 0;
    }
#endif
    int sharp = s->fg_sharp && (src_slots || (s->in[a].w == ow && s->in[a].h == oh && s->in[b].w == ow && s->in[b].h == oh));  /* the sharp samples work on the source's texels */
    if (s->flow && a != b && t > 0.0f && t < 1.0f &&
        sflow_draw(s->flow, rt_ensure, !src_slots, src_slots ? s->out[a].tex : s->in[a].tex, src_slots ? s->out[b].tex : s->in[b].tex, s->fg_ida, s->fg_idb, t, ag, sharp, ow, oh, o->fbo) == 0) {
        gpu_end(s);
        o->busy = 1;
        o->used = ++s->tick;
        s->last = k;
        *slot = k;
        return 0;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
    glViewport(0, 0, ow, oh);
    GLuint prog = src_slots ? s->mix2d_prog : s->mix_prog;
    GLenum target = src_slots ? GL_TEXTURE_2D : GL_TEXTURE_EXTERNAL_OES;
    glUseProgram(prog);
    for (int u = 0; u < 2; u++) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(target, src_slots ? s->out[u ? b : a].tex : s->in[u ? b : a].tex);
        if (src_slots) {  /* slot textures are render targets made without sampling state (the default min filter wants mipmaps: incomplete) */
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
    }
    glUniform1i(glGetUniformLocation(prog, "texA"), 0);
    glUniform1i(glGetUniformLocation(prog, "texB"), 1);
    glActiveTexture(GL_TEXTURE0);
    glUniform1f(glGetUniformLocation(prog, "t"), t < 0 ? 0 : t > 1 ? 1 : t);
    glUniform1f(glGetUniformLocation(prog, "ag"), ag);
    draw();
    gpu_end(s);  /* waited for, or a native fence in s->fence for the async wrapper */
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

/* the public calls: one at a time, the context released at the end so another thread can bind it */
#define LOCKED(s, call) do { pthread_mutex_lock(&(s)->lock); call; if ((s)->ready) eglMakeCurrent((s)->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT); pthread_mutex_unlock(&(s)->lock); } while (0)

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
    return rc;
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
    s->async = 0;
    if (rc == 0) *fence = s->fence;
    else if (s->fence >= 0) close(s->fence);
    s->fence = -1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

void sharpen_render_done(struct sharpen *s)
{
    if (!s) return;
    pthread_mutex_lock(&s->lock);
    if (s->pend_timed) { s->pend_timed = 0; fsr_timed(s, &s->pend_t0, s->pend_fresh, s->pend_iw, s->pend_ih, s->pend_ow, s->pend_oh); }
    pthread_mutex_unlock(&s->lock);
}

int framegen_render(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, (rc = framegen_impl(s, a, b, t, ow, oh, slot, fresh, 0), gt_end(&s->fg_time)));  /* LOCKED releases the context: the end inside it */
    return rc;
}

static int framegen_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence, int src_slots)
{
    int rc = -1;
    *fence = -1;
    if (!s) return -1;
    /* slot blends (apklayer patch): never wait for the neural pass, which holds the lock for its whole run on its own thread: -3, the caller shows the
     * picture it has once more this refresh */
    if (src_slots) { if (pthread_mutex_trylock(&s->lock) != 0) return -3; }
    else pthread_mutex_lock(&s->lock);
    s->async = 1;
    s->fence = -1;
    LOCKED(s, (rc = framegen_impl(s, a, b, t, ow, oh, slot, fresh, src_slots), gt_end(&s->fg_time)));
    s->async = 0;
    if (rc == 0) *fence = s->fence;
    else if (s->fence >= 0) close(s->fence);
    s->fence = -1;
    pthread_mutex_unlock(&s->lock);
    return rc;
}

double framegen_gpu_us(struct sharpen *s)
{
#ifdef HAVE_SHARPEN_ZFG
    if (s && s->zfg) {  /* ZeroFG's own timestamps (its work is on its Vulkan queue); the hybrid's: plus our pass's GL time (zfg_impl) */
        double g = gt_take(&s->fg_time), z = zfg_gpu_us(s->zfg);
        return s->zfg_hyb && g > 0 && z >= 0 ? z + g : z;
    }
#endif
    return s ? gt_take(&s->fg_time) : -1;
}

void framegen_set_pair(struct sharpen *s, long long a, long long b) { if (s) { s->fg_ida = a; s->fg_idb = b; } }
void framegen_set_sharp(struct sharpen *s, int on) { if (s) s->fg_sharp = on; }

int framegen_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence)
{
    return framegen_async(s, a, b, t, ow, oh, slot, fresh, fence, 0);
}

int framegen_slots_render_async(struct sharpen *s, int a, int b, float t, int ow, int oh, int *slot, int *fresh, int *fence)
{
    *fence = -1;
    return framegen_async(s, a, b, t, ow, oh, slot, fresh, fence, 1);
}

int sharpen_neural_capture(struct sharpen *s, int buf, int ow, int oh, int snap)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = capture_impl(s, buf, ow, oh, snap));
    return rc;
}

int sharpen_render_snapshot(struct sharpen *s, int snap, int ow, int oh, float sharpness, int *slot, int *fresh)
{
    int rc = -1;
    if (!s) return -1;
    LOCKED(s, rc = render_snap_impl(s, snap, ow, oh, sharpness, slot, fresh));
    return rc;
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
#ifdef HAVE_SHARPEN_ZFG
        for (int i = 0; i < BUFS; i++) if (s->zst[i].bo) slot_free(s, &s->zst[i]);
        if (s->zmid.bo) slot_free(s, &s->zmid);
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
    cmaa_free(s->cmaa);
    nn_free(s->nn);
    tmpl_free(s->tmpl);
    tmpl_free(s->tmpl_nn);
    free(s);
}
