/* An app for tests/vm/framegen-window.py: a window of apklayer-shell through the display HAL, fed at a steady frame rate with a scrolling pattern the GPU
 * draws into the dmabufs (EGL; the CPU has no way into an NVIDIA buffer), presented when the drawing is done, as the composer HAL does after the fence.
 *   framegen-client <name> <fps> <seconds> <width> <height> <buffers> <pixels a frame> [<iterations a pass> <passes a frame>]
 * With the last two it is a GPU-bound game (tests/vm/framegen-load.py): so much more GPU work a frame (gpu-burn.h), at an app's low priority, and the next
 * frame is queued before the last one is done, so the GPU never waits for it.
 * FG_SCENE=<k>[,<vary>]: instead of those passes (given as 0 0) the render passes of a game (gpu-scene.h), k from "gpu-load scene <ms>"; the work of a frame goes up
 *   and down by <vary> of it over 4 s (0.15), and <fps> is the game's own limit. FG_SCENE_VK=1: the Vulkan one (gpu-scene-vk.h), k from "gpu-load scene-vk <ms>".
 * FG_FLUSH=n: every n of those passes are a submission of their own, as a real game's render passes are.
 * FG_PACE=ms: a frame goes to the GPU no sooner than so long after the last one is done there, instead of queued behind it: the gap lets the shell's pictures and
 *   the compositor in (the game's CPU time is next to nothing here; a real game's would go on meanwhile). FG_PACE=auto (GL only): as an app's EGL does it, by
 *   aosp/hals/graphics/FramePace.h: only while the GPU is full; "pace <time> 1" and "-1" when it begins and ends.
 * The pattern: cells of 16 x 16 pixels, their colours from cell() below, moved left by <pixels a frame> each frame, and a still block of 96 x 48 in the top
 * left corner (a HUD). The test computes the same picture to tell which frame is on screen. Output, times in seconds of CLOCK_MONOTONIC:
 *   frame <n> <time>        presented
 *   wait <time> <ms>        no free buffer for more than 50 ms, from <time> on
 *   buffer <time> <ms>      waited so long for a free buffer, if over 1 ms
 * FG_VSYNC=1: each frame starts at a vsync asked for after the one before, as an app's Choreographer does (<fps> is unused); then also
 *   vsync <time> <its timestamp>
 *   end <frames> <fps> <released> <longest wait in ms> */
#include "apklayer/display.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "gpu-burn.h"
#include "gpu-scene.h"
#include "../../aosp/hals/graphics/FramePace.h"
#ifdef HAVE_SCENE_VK
#include "gpu-scene-vk.h"
#endif

#define MAX_BUFFERS 8  /* the display HAL's slots */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv;
static int is_free[MAX_BUFFERS], released;

static int64_t vsync_t;  /* FG_VSYNC=1: the last vsync's time, 0 while one is asked for */
static double now(void);
static void on_vsync(void *u, int64_t t)
{
    (void)u;
    printf("vsync %.4f %.4f\n", now(), (double)t / 1e9);
    pthread_mutex_lock(&mu);
    vsync_t = t ? t : 1;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
}
static void on_refresh(void *u, uint32_t mhz) { (void)u; (void)mhz; }
static void on_released(void *u, int slot)
{
    (void)u;
    pthread_mutex_lock(&mu);
    if (slot >= 0 && slot < MAX_BUFFERS) is_free[slot] = 1;
    released++;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
}

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }
static struct timespec at(double t) { return (struct timespec){ (time_t)t, (long)((t - (double)(time_t)t) * 1e9) }; }

static _Noreturn void die(const char *what)
{
    printf("error %s (EGL 0x%x, GL 0x%x)\n", what, eglGetError(), eglGetCurrentContext() ? glGetError() : 0);
    exit(2);
}

static const char *VS = "#version 300 es\nvoid main() { gl_Position = vec4(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0, 0.0, 1.0); }\n";
/* cell(): framegen-window.py has the same function. gl_FragCoord.y = 0 is the buffer's first row (a dmabuf as the render target), the top one on screen */
static const char *FS = "#version 300 es\nprecision highp float; precision highp int; uniform int shift; out vec4 color;\n"
    "vec3 cell(uint x, uint y) { uint h = x * 0x9E3779B1u ^ y * 0x85EBCA77u; h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;\n"
    "    return vec3(float(h & 7u), float((h >> 3) & 7u), float((h >> 6) & 7u)) * 24.0 / 255.0 + 40.0 / 255.0; }\n"
    "void main() { ivec2 p = ivec2(gl_FragCoord.xy);\n"
    "    color = vec4(p.x < 96 && p.y < 48 ? vec3(1.0, 1.0, 0.0) : cell(uint((p.x + shift) >> 4), uint(p.y >> 4)), 1.0); }\n";
/* a scene's last pass: tone mapping and bloom, over the same pattern (it must move) */
static const char *POST = "#version 300 es\nprecision highp float; precision highp int; uniform int shift; uniform sampler2D t0; uniform sampler2D t1; out vec4 color;\n"
    "void main() { ivec2 p = ivec2(gl_FragCoord.xy); vec2 uv = gl_FragCoord.xy / vec2(1280.0, 720.0); vec3 c = texture(t0, uv).xyz + texture(t1, uv).xyz * 0.3; c = c / (1.0 + c);\n"
    "    uint h = uint((p.x + shift) >> 4) * 0x9E3779B1u ^ uint(p.y >> 4) * 0x85EBCA77u; color = vec4(c * 0.6 + float((h >> 13) & 7u) * 0.04, 1.0); }\n";

static GLuint shader(GLenum type, const char *src)
{
    GLuint s = glCreateShader(type);
    GLint ok = 0;
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) die("shader");
    return s;
}

static GLuint target(EGLDisplay dpy, const struct apklayer_gfx_buffer *b)
{
    static PFNEGLCREATEIMAGEKHRPROC create;
    static PFNGLEGLIMAGETARGETTEXTURE2DOESPROC bind;
    if (!create) create = (PFNEGLCREATEIMAGEKHRPROC)eglGetProcAddress("eglCreateImageKHR");
    if (!bind) bind = (PFNGLEGLIMAGETARGETTEXTURE2DOESPROC)eglGetProcAddress("glEGLImageTargetTexture2DOES");
    if (!create || !bind) die("no EGLImage");
    EGLint a[6 + 4 * 10 + 1] = { EGL_WIDTH, (EGLint)b->width, EGL_HEIGHT, (EGLint)b->height, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)b->fourcc };
    int n = 6;
    for (int i = 0; i < (int)b->num_planes && i < 4; i++) {  /* AMD's compressed layouts have more than one; their attributes come in threes, plane 3's elsewhere */
        const EGLint fd = i < 3 ? EGL_DMA_BUF_PLANE0_FD_EXT + 3 * i : EGL_DMA_BUF_PLANE3_FD_EXT, mod = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT + 2 * i;
        a[n++] = fd; a[n++] = b->fd[i]; a[n++] = fd + 1; a[n++] = (EGLint)b->offset[i]; a[n++] = fd + 2; a[n++] = (EGLint)b->stride[i];
        if (b->modifier == DRM_FORMAT_MOD_INVALID) continue;
        a[n++] = mod; a[n++] = (EGLint)(b->modifier & 0xffffffff); a[n++] = mod + 1; a[n++] = (EGLint)(b->modifier >> 32);
    }
    a[n] = EGL_NONE;
    EGLImageKHR image = create(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
    if (!image) die("buffer import");
    GLuint tex, fbo;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    bind(GL_TEXTURE_2D, image);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) die("buffer is no render target");
    return fbo;
}

int main(int argc, char **argv)
{
    if (argc != 8 && argc != 10) { fprintf(stderr, "usage: framegen-client <name> <fps> <seconds> <width> <height> <buffers> <pixels a frame> [<iterations a pass> <passes a frame>]\n"); return 2; }
    const double fps = atof(argv[2]), secs = atof(argv[3]);
    const int w = atoi(argv[4]), h = atoi(argv[5]), n = atoi(argv[6]), step = atoi(argv[7]), iter = argc > 9 ? atoi(argv[8]) : 0, passes = argc > 9 ? atoi(argv[9]) : 0;
    const char *sc = getenv("FG_SCENE");
    const double scene_k = sc ? atof(sc) : 0, vary = sc && strchr(sc, ',') ? atof(strchr(sc, ',') + 1) : 0.15;
    const int bound = passes > 0 || sc;  /* frames are queued ahead, at an app's priority */
    if (fps <= 0 || n < 2 || n > MAX_BUFFERS) return 2;
    setvbuf(stdout, NULL, _IOLBF, 0);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&cv, &ca);

    struct apklayer_gfx *gfx = apklayer_gfx_open(NULL);
    if (!gfx) die("graphics HAL");
    PFNEGLGETPLATFORMDISPLAYEXTPROC getpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    EGLDisplay dpy = getpd ? getpd(EGL_PLATFORM_GBM_KHR, apklayer_gfx_gbm_device(gfx), NULL) : EGL_NO_DISPLAY;
    if (!eglInitialize(dpy, NULL, NULL)) die("EGL");
    eglBindAPI(EGL_OPENGL_ES_API);
    EGLConfig config;
    EGLint count = 0;
    eglChooseConfig(dpy, (EGLint[]){ EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE }, &config, 1, &count);
    EGLContext ctx = count > 0 ? burn_context(dpy, config, bound ? EGL_CONTEXT_PRIORITY_LOW_IMG : 0, &(EGLint){ 0 }) : EGL_NO_CONTEXT;
    if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) die("GLES 3 context");
    struct burn burn;
    if (passes > 0 && burn_init(&burn)) die("load");
    struct scene scene;
    if (sc && !getenv("FG_SCENE_VK") && scene_init(&scene)) die("scene");
#ifdef HAVE_SCENE_VK
    static struct vkscene vk;
    const int use_vk = sc && getenv("FG_SCENE_VK");
    if (use_vk && vks_init(&vk)) die("Vulkan scene");
#else
    if (sc && getenv("FG_SCENE_VK")) die("built without the Vulkan scene");
#endif
    GLuint program = glCreateProgram(), fbo[MAX_BUFFERS], vao;
    glAttachShader(program, shader(GL_VERTEX_SHADER, VS));
    glAttachShader(program, shader(GL_FRAGMENT_SHADER, sc ? POST : FS));
    glLinkProgram(program);
    glUseProgram(program);
    glUniform1i(glGetUniformLocation(program, "t1"), 1);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glViewport(0, 0, w, h);
    const GLint shift = glGetUniformLocation(program, "shift");
    struct apklayer_gfx_buffer buf[MAX_BUFFERS];
    for (int i = 0; i < n; i++) {
        if (apklayer_gfx_alloc(gfx, (uint32_t)w, (uint32_t)h, DRM_FORMAT_ABGR8888, APKLAYER_GFX_SAMPLE | APKLAYER_GFX_RENDER, &buf[i])) die("alloc");
        fbo[i] = target(dpy, &buf[i]);
#ifdef HAVE_SCENE_VK
        if (use_vk && vks_image(&vk, &vk.out[i], VK_FORMAT_R8G8B8A8_UNORM, (uint32_t)w, (uint32_t)h, buf[i].fd[0], buf[i].modifier, buf[i].stride[0], buf[i].offset[0])) die("buffer import (Vulkan)");
#endif
        is_free[i] = 1;
    }
    struct apklayer_display_callbacks cb = { NULL, on_vsync, on_refresh, on_released };
    struct apklayer_display *d = apklayer_display_open(argv[1], (uint32_t)w, (uint32_t)h, &cb);
    if (!d) die("no shell");

    const double start = now(), end = start + secs;
    double due = start, longest = 0;
    const double heavy_s = getenv("FG_HEAVY_S") ? atof(getenv("FG_HEAVY_S")) : 0;  /* the GPU-bound part ends after so long (0: never) */
    const double heavy_from = getenv("FG_HEAVY_FROM") ? atof(getenv("FG_HEAVY_FROM")) : 0;  /* and begins after so long */
    const int paced_auto = bound && getenv("FG_PACE") && !strcmp(getenv("FG_PACE"), "auto");
    const double pace = bound && getenv("FG_PACE") && !paced_auto ? atof(getenv("FG_PACE")) : -1;
    struct frame_pace fp = FRAME_PACE_INIT;
    PFNEGLCREATESYNCKHRPROC sync_new = (PFNEGLCREATESYNCKHRPROC)eglGetProcAddress("eglCreateSyncKHR");
    PFNEGLDUPNATIVEFENCEFDANDROIDPROC sync_fd = (PFNEGLDUPNATIVEFENCEFDANDROIDPROC)eglGetProcAddress("eglDupNativeFenceFDANDROID");
    PFNEGLDESTROYSYNCKHRPROC sync_end = (PFNEGLDESTROYSYNCKHRPROC)eglGetProcAddress("eglDestroySyncKHR");
    const int follow = getenv("FG_VSYNC") != NULL;
    int f = 0, drawn = 0, slot = n - 1, last = -1;
    GLsync queued = 0;
    double paced = 0;  /* FG_PACE: no frame to the GPU before this */
    for (;;) {
        const double from = now();
        if (from >= end) break;
        const struct timespec limit = at(end);
        if (follow) {
            pthread_mutex_lock(&mu); vsync_t = 0; pthread_mutex_unlock(&mu);
            apklayer_display_request_vsync(d);
            pthread_mutex_lock(&mu);
            while (!vsync_t && !pthread_cond_timedwait(&cv, &mu, &limit)) {}
            pthread_mutex_unlock(&mu);
        }
        int s = -1, timeout = 0;
        pthread_mutex_lock(&mu);
        for (;;) {
            for (int i = 1; i <= n && s < 0; i++) if (is_free[(slot + i) % n]) s = (slot + i) % n;
            if (s >= 0 || timeout) break;
            timeout = pthread_cond_timedwait(&cv, &mu, &limit);
        }
        if (s >= 0) is_free[s] = 0;
        pthread_mutex_unlock(&mu);
        const double waited = now() - from;
        if (waited > longest) longest = waited;
        if (waited > 0.05) printf("wait %.4f %.1f\n", from, waited * 1000);
        if (waited > 0.001) printf("buffer %.4f %.1f\n", from, waited * 1000);
        if (s < 0) break;
        slot = s;
        if (paced > now()) { struct timespec t = at(paced); clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL); }
#ifdef HAVE_SCENE_VK
        if (use_vk) {  /* as below: this frame is queued behind the one before, which goes on screen when it is done */
            const int light = from < start + heavy_from || (heavy_s && from >= start + heavy_s), show = last;
            if (vks_draw(&vk, light ? 0 : scene_k * (1 + vary * sin((from - start) * M_PI / 2)), drawn, drawn * step, &vk.out[s])) die("Vulkan draw");
            last = s;
            if (pace >= 0) { drawn++; if (vks_wait(&vk, drawn + 1)) die("Vulkan wait"); paced = now() + pace / 1000; goto present; }
            if (drawn++ && vks_wait(&vk, drawn)) die("Vulkan wait");
            if (show < 0) continue;
            s = show;
            goto present;
        }
#endif
        if (paced_auto && fp.on && queued) {  /* the last frame goes on screen at its end, not after the gap */
            glClientWaitSync(queued, 0, 1000000000); glDeleteSync(queued); queued = 0;
            if (apklayer_display_present(d, last, &buf[last], NULL)) die("present");
            printf("frame %d %.4f\n", f++, now());
            last = -1;
        }
        if (paced_auto) frame_pace_wait(&fp);
        if (sc) {
            if (from >= start + heavy_from && (!heavy_s || from < start + heavy_s)) scene_draw(&scene, scene_k * (1 + vary * sin((from - start) * M_PI / 2)), drawn, NULL);
            scene_bind(0, scene.hdr); scene_bind(1, scene.bloom[0]);
            glUseProgram(program); glBindVertexArray(vao); glViewport(0, 0, w, h);
        }
        if (passes > 0) {
            if (from >= start + heavy_from && (!heavy_s || from < start + heavy_s)) burn_pieces(&burn, iter, passes);
            glUseProgram(program); glBindVertexArray(vao); glViewport(0, 0, w, h);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, fbo[s]);
        glUniform1i(shift, drawn++ * step);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        if (bound) {  /* the frame before this one goes on screen when it is done; this one is queued behind it */
            GLsync mine = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
            glFlush();
            if (paced_auto) {
                EGLSyncKHR sy = sync_new(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, NULL);
                glFlush();
                int fd = sync_fd(dpy, sy), c = frame_pace_presented(&fp, fd);
                if (fd >= 0) close(fd);
                sync_end(dpy, sy);
                if (c) printf("pace %.4f %d\n", now(), c);
            }
            int show = last;
            last = s;
            if (pace >= 0) { glClientWaitSync(mine, 0, 1000000000); glDeleteSync(mine); paced = now() + pace / 1000; show = s; }
            else if (queued) { glClientWaitSync(queued, 0, 1000000000); glDeleteSync(queued); }
            if (pace < 0) queued = mine;
            if (show < 0) continue;
            s = show;
        } else glFinish();
        if (glGetError() != GL_NO_ERROR) die("draw");
#ifdef HAVE_SCENE_VK
present:
#endif
        if (apklayer_display_present(d, s, &buf[s], NULL)) die("present");
        printf("frame %d %.4f\n", f++, now());
        if (follow) continue;
        due += 1 / fps;
        if (due > now()) { struct timespec t = at(due); clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL); }
        else due = now();
    }
    pthread_mutex_lock(&mu);
    printf("end %d %.2f %d %.1f\n", f, f / (now() - start), released, longest * 1000);
    pthread_mutex_unlock(&mu);
    apklayer_display_close(d);
    return 0;
}
