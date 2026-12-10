/* apklayer graphics HAL, host side: the composer's GPU copy of an app's buffer into a virtual display's output buffer (the "device"
 * composition of a window that is one layer, aosp/hals/graphics/composer/VirtualDisplays.h): its source crop into its display frame,
 * scaled bilinear when the sizes differ, the rest of the output cleared. SurfaceFlinger then skips RenderEngine for that frame. The copy waits for the app's acquire fence and the output buffer's fence on the GPU (EGL_KHR_wait_sync on
 * imported sync_files) and returns a sync_file of its own completion: no CPU wait anywhere. Own EGL context (the host driver's EGL on GBM,
 * also in ANGLE instances), surfaceless; imports are kept per allocation (dma-buf inode) until forgotten. */
#define _GNU_SOURCE
#include "apklayer/graphics.h"

#include <dlfcn.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef void *EGLp;
typedef intptr_t EGLAttrib;
#define EGL_NONE 0x3038
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_CONTEXT_MAJOR_VERSION 0x3098
#define EGL_PLATFORM_GBM_KHR 0x31D7
#define EGL_LINUX_DMA_BUF_EXT 0x3270
#define EGL_LINUX_DRM_FOURCC_EXT 0x3271
#define EGL_DMA_BUF_PLANE0_FD_EXT 0x3272
#define EGL_DMA_BUF_PLANE0_OFFSET_EXT 0x3273
#define EGL_DMA_BUF_PLANE0_PITCH_EXT 0x3274
#define EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT 0x3443
#define EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT 0x3444
#define EGL_DMA_BUF_PLANE1_FD_EXT 0x3275
#define EGL_DMA_BUF_PLANE1_OFFSET_EXT 0x3276
#define EGL_DMA_BUF_PLANE1_PITCH_EXT 0x3277
#define EGL_DMA_BUF_PLANE2_FD_EXT 0x3278
#define EGL_DMA_BUF_PLANE2_OFFSET_EXT 0x3279
#define EGL_DMA_BUF_PLANE2_PITCH_EXT 0x327A
#define EGL_DMA_BUF_PLANE3_FD_EXT 0x3440
#define EGL_DMA_BUF_PLANE3_OFFSET_EXT 0x3441
#define EGL_DMA_BUF_PLANE3_PITCH_EXT 0x3442
#define EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT 0x3445
#define EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT 0x3446
#define EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT 0x3447
#define EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT 0x3448
#define EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT 0x3449
#define EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT 0x344A
#define EGL_SYNC_NATIVE_FENCE_ANDROID 0x3144
#define EGL_SYNC_NATIVE_FENCE_FD_ANDROID 0x3145
#define EGL_DRAW 0x3059
#define EGL_READ 0x305A
#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE0 0x84C0
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_NEAREST 0x2600
#define GL_LINEAR 0x2601
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_FRAMEBUFFER 0x8D40
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_TRIANGLES 0x0004
#define GL_BLEND 0x0BE2
#define GL_SCISSOR_TEST 0x0C11
#define GL_NO_ERROR 0

static struct {
    void *(*getProcAddress)(const char *);
    EGLp (*getPlatformDisplay)(unsigned, void *, const EGLAttrib *);
    unsigned (*initialize)(EGLp, int *, int *), (*bindAPI)(unsigned);
    EGLp (*createContext)(EGLp, EGLp, EGLp, const int *);
    unsigned (*makeCurrent)(EGLp, EGLp, EGLp, EGLp);
    EGLp (*getCurrentContext)(void), (*getCurrentDisplay)(void), (*getCurrentSurface)(int);
    EGLp (*createImage)(EGLp, EGLp, unsigned, void *, const EGLAttrib *);
    unsigned (*destroyImage)(EGLp, EGLp);
    EGLp (*createSync)(EGLp, unsigned, const EGLAttrib *);
    unsigned (*destroySync)(EGLp, EGLp), (*waitSync)(EGLp, EGLp, int);
    int (*dupNativeFence)(EGLp, EGLp);
    int (*eglError)(void);
    void (*imageTargetTexture2D)(unsigned, void *);
    void (*genTextures)(int, unsigned *), (*deleteTextures)(int, const unsigned *), (*bindTexture)(unsigned, unsigned);
    void (*texParameteri)(unsigned, unsigned, int);
    void (*genFramebuffers)(int, unsigned *), (*deleteFramebuffers)(int, const unsigned *), (*bindFramebuffer)(unsigned, unsigned);
    void (*framebufferTexture2D)(unsigned, unsigned, unsigned, unsigned, int);
    unsigned (*checkFramebufferStatus)(unsigned);
    unsigned (*createShader)(unsigned), (*createProgram)(void);
    void (*shaderSource)(unsigned, int, const char *const *, const int *), (*compileShader)(unsigned);
    void (*getShaderiv)(unsigned, unsigned, int *), (*deleteShader)(unsigned);
    void (*attachShader)(unsigned, unsigned), (*linkProgram)(unsigned), (*getProgramiv)(unsigned, unsigned, int *);
    void (*useProgram)(unsigned), (*activeTexture)(unsigned), (*uniform1i)(int, int);
    void (*uniform4f)(int, float, float, float, float), (*uniform1f)(int, float);
    void (*clearColor)(float, float, float, float), (*clear)(unsigned);
    int (*getUniformLocation)(unsigned, const char *);
    void (*viewport)(int, int, int, int), (*drawArrays)(unsigned, int, int), (*flush)(void), (*finish)(void), (*disable)(unsigned);
    unsigned (*getError)(void);
} gl;

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_once_t load_once = PTHREAD_ONCE_INIT;
static void *egl_handle;
static struct gbm_device *ctx_gbm;
static EGLp dpy, ctx;
static unsigned program;
static int u_uv, u_alpha;  /* the program's uniforms: the crop in uv (offset, size); 1 keeps src's alpha */
static bool told_fence;
static int last_egl;  /* the EGL error of the last refused import */

struct import {
    dev_t dev;
    ino_t ino;
    uint64_t modifier, used;
    uint32_t width, height, fourcc;
    int planes;
    uint32_t stride[APKLAYER_GFX_MAX_PLANES], offset[APKLAYER_GFX_MAX_PLANES];
    unsigned tex, fb;  /* fb: 0 until the import is a copy's target */
    bool forgotten;    /* its buffer is gone: deleted at the next copy (the context is current then) */
};
static struct import imports[32];
static uint64_t clock_;

static void load_symbols(void)
{
    /* the host driver's own EGL, also in an ANGLE instance: nothing else in the composer's process uses EGL, and ANGLE's GBM display and
     * native fences are not what this needs (its readback crashes in eglInitialize on a GBM device here; its fence fds broke the
     * composer's binder fd) */
    egl_handle = dlopen("libEGL.so.1", RTLD_NOW);
    if (!egl_handle) return;
#define E(field, name) gl.field = (__typeof__(gl.field))dlsym(egl_handle, name)
    E(getProcAddress, "eglGetProcAddress"); E(getPlatformDisplay, "eglGetPlatformDisplay"); E(initialize, "eglInitialize");
    E(bindAPI, "eglBindAPI"); E(createContext, "eglCreateContext"); E(makeCurrent, "eglMakeCurrent");
    E(getCurrentContext, "eglGetCurrentContext"); E(getCurrentDisplay, "eglGetCurrentDisplay"); E(getCurrentSurface, "eglGetCurrentSurface");
    E(createImage, "eglCreateImage"); E(destroyImage, "eglDestroyImage"); E(createSync, "eglCreateSync");
    E(destroySync, "eglDestroySync"); E(waitSync, "eglWaitSync"); E(eglError, "eglGetError");
#undef E
    if (!gl.getProcAddress || !gl.getPlatformDisplay || !gl.initialize || !gl.bindAPI || !gl.createContext || !gl.makeCurrent ||
        !gl.getCurrentContext || !gl.getCurrentDisplay || !gl.getCurrentSurface || !gl.createImage || !gl.destroyImage) return;
    gl.dupNativeFence = (int (*)(EGLp, EGLp))gl.getProcAddress("eglDupNativeFenceFDANDROID");
    struct { void **slot; const char *name; } fns[] = {
#define F(field, name) { (void **)&gl.field, name }
        F(imageTargetTexture2D, "glEGLImageTargetTexture2DOES"), F(genTextures, "glGenTextures"), F(deleteTextures, "glDeleteTextures"),
        F(bindTexture, "glBindTexture"), F(texParameteri, "glTexParameteri"), F(genFramebuffers, "glGenFramebuffers"),
        F(deleteFramebuffers, "glDeleteFramebuffers"), F(bindFramebuffer, "glBindFramebuffer"), F(framebufferTexture2D, "glFramebufferTexture2D"),
        F(checkFramebufferStatus, "glCheckFramebufferStatus"), F(createShader, "glCreateShader"), F(shaderSource, "glShaderSource"),
        F(compileShader, "glCompileShader"), F(getShaderiv, "glGetShaderiv"), F(deleteShader, "glDeleteShader"),
        F(createProgram, "glCreateProgram"), F(attachShader, "glAttachShader"), F(linkProgram, "glLinkProgram"),
        F(getProgramiv, "glGetProgramiv"), F(useProgram, "glUseProgram"), F(getUniformLocation, "glGetUniformLocation"),
        F(activeTexture, "glActiveTexture"), F(uniform1i, "glUniform1i"), F(viewport, "glViewport"), F(drawArrays, "glDrawArrays"),
        F(flush, "glFlush"), F(finish, "glFinish"), F(disable, "glDisable"), F(getError, "glGetError"),
        F(uniform4f, "glUniform4f"), F(uniform1f, "glUniform1f"), F(clearColor, "glClearColor"), F(clear, "glClear"),
#undef F
    };
    for (size_t i = 0; i < sizeof fns / sizeof *fns; i++)
        if (!(*fns[i].slot = gl.getProcAddress(fns[i].name))) { gl.getError = NULL; return; }
}

static bool context(struct gbm_device *gbm)
{
    if (ctx && ctx_gbm == gbm) return true;
    if (ctx) return false;  /* one GPU per process (the composer's) */
    EGLp d = gl.getPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
    int major, minor;
    if (!d || !gl.initialize(d, &major, &minor) || !gl.bindAPI(EGL_OPENGL_ES_API)) return false;
    static const int attrs[] = { EGL_CONTEXT_MAJOR_VERSION, 3, EGL_NONE };
    EGLp c = gl.createContext(d, NULL /* EGL_NO_CONFIG_KHR */, NULL, attrs);
    if (!c) return false;
    dpy = d, ctx = c, ctx_gbm = gbm;
    return true;
}

static bool ensure_program(void)
{
    if (program) return true;
    static const char *vertex =
        "#version 300 es\n"
        "out vec2 uv;uniform vec4 crop;\n"
        "void main(){vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));uv=crop.xy+p*crop.zw;gl_Position=vec4(p*2.0-1.0,0.0,1.0);}\n";
    static const char *fragment =  /* keep 0: opaque, the alpha a composition of an opaque layer writes; 1: a premultiplied layer's own */
        "#version 300 es\n"
        "precision highp float;in vec2 uv;uniform sampler2D src;uniform float keep;out vec4 color;"
        "void main(){vec4 t=texture(src,uv);color=vec4(t.rgb,max(t.a,1.0-keep));}\n";
    unsigned vs = gl.createShader(GL_VERTEX_SHADER), fs = gl.createShader(GL_FRAGMENT_SHADER), p = 0;
    int ok = 0;
    gl.shaderSource(vs, 1, &vertex, NULL); gl.compileShader(vs); gl.getShaderiv(vs, GL_COMPILE_STATUS, &ok);
    if (ok) { gl.shaderSource(fs, 1, &fragment, NULL); gl.compileShader(fs); gl.getShaderiv(fs, GL_COMPILE_STATUS, &ok); }
    if (ok) {
        p = gl.createProgram();
        gl.attachShader(p, vs); gl.attachShader(p, fs); gl.linkProgram(p); gl.getProgramiv(p, GL_LINK_STATUS, &ok);
    }
    gl.deleteShader(vs); gl.deleteShader(fs);
    if (!ok) return false;
    program = p;
    gl.useProgram(program);
    gl.uniform1i(gl.getUniformLocation(program, "src"), 0);
    u_uv = gl.getUniformLocation(program, "crop");
    u_alpha = gl.getUniformLocation(program, "keep");
    return true;
}

static void drop(struct import *e)
{
    if (e->fb) gl.deleteFramebuffers(1, &e->fb);
    if (e->tex) gl.deleteTextures(1, &e->tex);
    memset(e, 0, sizeof *e);
}

/* plane 0 of a one-plane image as a buffer of planes */
static struct apklayer_gfx_blit_planes one_plane(const struct apklayer_gfx_blit_image *img)
{
    struct apklayer_gfx_blit_planes p = { *img, 1, { img->fd, -1, -1, -1 }, { img->stride }, { img->offset } };
    return p;
}

/* Whether e is the import of img's allocation (st) with img's layout. */
static bool same_import(const struct import *e, const struct stat *st, const struct apklayer_gfx_blit_planes *img)
{
    const struct apklayer_gfx_blit_image *i = &img->image;
    if (!e->tex || e->dev != st->st_dev || e->ino != st->st_ino || e->width != i->width || e->height != i->height || e->fourcc != i->fourcc ||
        e->modifier != i->modifier || e->planes != img->num_planes) return false;
    for (int p = 0; p < img->num_planes; p++)
        if (e->stride[p] != (p ? img->stride[p] : i->stride) || e->offset[p] != (p ? img->offset[p] : i->offset)) return false;
    return true;
}

/* The import of img (kept), its texture bound; NULL when EGL refuses it. Every plane goes to EGL: a DCC/CCS modifier's metadata plane too. */
static struct import *import(const struct apklayer_gfx_blit_planes *img)
{
    const struct apklayer_gfx_blit_image *i0 = &img->image;
    struct stat st;
    if (img->num_planes < 1 || img->num_planes > APKLAYER_GFX_MAX_PLANES) { last_egl = -EINVAL; return NULL; }
    if (fstat(i0->fd, &st) != 0) { last_egl = -errno; return NULL; }
    struct import *slot = &imports[0];
    for (size_t i = 0; i < sizeof imports / sizeof *imports; i++) {
        struct import *e = &imports[i];
        if (e->forgotten) drop(e);
        if (same_import(e, &st, img)) {
            e->used = ++clock_;
            gl.bindTexture(GL_TEXTURE_2D, e->tex);
            return e;
        }
        if (e->used < slot->used) slot = e;
    }
    static const EGLAttrib fd_a[] = { EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT };
    static const EGLAttrib off_a[] = { EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT };
    static const EGLAttrib pitch_a[] = { EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT };
    static const EGLAttrib lo_a[] = { EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT };
    static const EGLAttrib hi_a[] = { EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT };
    EGLAttrib attrs[7 + 10 * APKLAYER_GFX_MAX_PLANES];
    int n = 0;
    attrs[n++] = EGL_WIDTH; attrs[n++] = i0->width; attrs[n++] = EGL_HEIGHT; attrs[n++] = i0->height;
    attrs[n++] = EGL_LINUX_DRM_FOURCC_EXT; attrs[n++] = i0->fourcc;
    for (int p = 0; p < img->num_planes; p++) {
        attrs[n++] = fd_a[p]; attrs[n++] = p ? img->fd[p] : i0->fd;
        attrs[n++] = off_a[p]; attrs[n++] = p ? img->offset[p] : i0->offset;
        attrs[n++] = pitch_a[p]; attrs[n++] = p ? img->stride[p] : i0->stride;
        if (i0->modifier != DRM_FORMAT_MOD_INVALID) {
            attrs[n++] = lo_a[p]; attrs[n++] = (EGLAttrib)(i0->modifier & 0xffffffff);
            attrs[n++] = hi_a[p]; attrs[n++] = (EGLAttrib)(i0->modifier >> 32);
        }
    }
    attrs[n] = EGL_NONE;
    EGLp image = gl.createImage(dpy, NULL, EGL_LINUX_DMA_BUF_EXT, NULL, attrs);
    if (!image) { last_egl = gl.eglError ? gl.eglError() : 0; return NULL; }
    drop(slot);
    gl.genTextures(1, &slot->tex);
    gl.bindTexture(GL_TEXTURE_2D, slot->tex);
    gl.imageTargetTexture2D(GL_TEXTURE_2D, image);
    gl.destroyImage(dpy, image);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    if (gl.getError() != GL_NO_ERROR) { drop(slot); return NULL; }
    slot->dev = st.st_dev, slot->ino = st.st_ino, slot->modifier = i0->modifier, slot->used = ++clock_;
    slot->width = i0->width, slot->height = i0->height, slot->fourcc = i0->fourcc, slot->planes = img->num_planes;
    for (int p = 0; p < img->num_planes; p++)
        slot->stride[p] = p ? img->stride[p] : i0->stride, slot->offset[p] = p ? img->offset[p] : i0->offset;
    return slot;
}

/* The GPU waits for the sync_file fence (not closed); a CPU wait when EGL cannot import it (not a sync_file). */
static void wait_fence(int fence)
{
    if (fence < 0) return;
    if (gl.createSync && gl.waitSync) {
        int fd = dup(fence);
        EGLAttrib attrs[] = { EGL_SYNC_NATIVE_FENCE_FD_ANDROID, fd, EGL_NONE };
        EGLp sync = fd >= 0 ? gl.createSync(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, attrs) : NULL;
        if (sync) {  /* EGL owns fd now */
            unsigned ok = gl.waitSync(dpy, sync, 0);
            gl.destroySync(dpy, sync);
            if (ok) return;
        } else if (fd >= 0 && fcntl(fd, F_GETFD) != -1) {  /* not taken: ours to close (an EGL that closed it anyway leaves nothing) */
            close(fd);
        }
    }
    struct pollfd p = { fence, POLLIN, 0 };
    poll(&p, 1, 1000);
}

/* A sync_file that signals when the GPU work so far is done, or -1 (then the work is finished before this returns). */
static int done_fence(void)
{
    int fd = -1;
    if (gl.createSync && gl.dupNativeFence) {
        EGLAttrib none[] = { EGL_NONE };
        EGLp sync = gl.createSync(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, none);
        if (sync) {
            gl.flush();
            fd = gl.dupNativeFence(dpy, sync);
            gl.destroySync(dpy, sync);
        }
    }
    if (fd < 0) {
        if (!told_fence) { told_fence = true; fprintf(stderr, "apklayer-gfx: no EGL native fences: the composer's copies finish on the CPU\n"); }
        gl.finish();
    }
    return fd;
}

/* Draws the bound src texture's rect->crop into rect->frame of the bound framebuffer (dst), clearing the rest of it first. */
static void draw(const struct apklayer_gfx_blit_image *src, const struct apklayer_gfx_blit_rect *rect,
                 const struct apklayer_gfx_blit_image *dst)
{
    const float *c = rect->crop;
    const int32_t *f = rect->frame;
    const int fw = f[2] - f[0], fh = f[3] - f[1];
    if (f[0] > 0 || f[1] > 0 || f[2] < (int32_t)dst->width || f[3] < (int32_t)dst->height) {
        gl.clearColor(0.f, 0.f, 0.f, 0.f);  /* what RenderEngine leaves where no layer is */
        gl.clear(GL_COLOR_BUFFER_BIT);
    }
    /* the filter is the texture's state, set on every copy: one import may be drawn scaled now and 1:1 the next frame */
    const bool exact = c[2] - c[0] == (float)fw && c[3] - c[1] == (float)fh && c[0] == (float)(int32_t)c[0] && c[1] == (float)(int32_t)c[1];
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, exact ? GL_NEAREST : GL_LINEAR);
    gl.texParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, exact ? GL_NEAREST : GL_LINEAR);
    /* GL y is the buffer's row on both sides (dmabuf imports, an FBO target): no flip */
    gl.uniform4f(u_uv, c[0] / (float)src->width, c[1] / (float)src->height, (c[2] - c[0]) / (float)src->width,
                 (c[3] - c[1]) / (float)src->height);
    gl.uniform1f(u_alpha, rect->alpha ? 1.f : 0.f);
    gl.viewport(f[0], f[1], fw, fh);
    gl.drawArrays(GL_TRIANGLES, 0, 3);
}

int apklayer_gfx_blit(struct gbm_device *gbm, const struct apklayer_gfx_blit_image *src, int src_fence,
                      const struct apklayer_gfx_blit_image *dst, int dst_fence, int *done)
{
    return apklayer_gfx_blit_region(gbm, src, src_fence, NULL, dst, dst_fence, done);
}

int apklayer_gfx_blit_region(struct gbm_device *gbm, const struct apklayer_gfx_blit_image *src, int src_fence,
                             const struct apklayer_gfx_blit_rect *rect, const struct apklayer_gfx_blit_image *dst, int dst_fence, int *done)
{
    const struct apklayer_gfx_blit_planes s = one_plane(src), d = one_plane(dst);
    return apklayer_gfx_blit_planes_region(gbm, &s, src_fence, rect, &d, dst_fence, done);
}

int apklayer_gfx_blit_planes_region(struct gbm_device *gbm, const struct apklayer_gfx_blit_planes *srcp, int src_fence,
                                    const struct apklayer_gfx_blit_rect *rect, const struct apklayer_gfx_blit_planes *dstp, int dst_fence, int *done)
{
    *done = -1;
    const struct apklayer_gfx_blit_image *src = &srcp->image, *dst = &dstp->image;
    const struct apklayer_gfx_blit_rect whole = {
        { 0.f, 0.f, (float)src->width, (float)src->height }, { 0, 0, (int32_t)dst->width, (int32_t)dst->height }, false };
    if (!rect) rect = &whole;
    const float *c = rect->crop;
    const int32_t *f = rect->frame;
    if (!(c[0] >= 0.f && c[1] >= 0.f && c[2] > c[0] && c[3] > c[1] && c[2] <= (float)src->width && c[3] <= (float)src->height) ||
        f[0] < 0 || f[1] < 0 || f[2] <= f[0] || f[3] <= f[1] || f[2] > (int32_t)dst->width || f[3] > (int32_t)dst->height)
        return -EINVAL;
    pthread_once(&load_once, load_symbols);
    if (!gl.getError) return -ENOSYS;
    pthread_mutex_lock(&lock);
    if (!context(gbm)) { pthread_mutex_unlock(&lock); return -ENODEV; }
    EGLp old_dpy = gl.getCurrentDisplay(), old_ctx = gl.getCurrentContext(), old_draw = gl.getCurrentSurface(EGL_DRAW),
         old_read = gl.getCurrentSurface(EGL_READ);
    int r = -EIO;
    unsigned err = 0;
    const char *why = "eglMakeCurrent failed";
    if (gl.makeCurrent(dpy, NULL, NULL, ctx)) {
        why = "the output buffer does not import or is not renderable";
        while (gl.getError() != GL_NO_ERROR) {}
        struct import *out = import(dstp), *in = NULL;
        if (out && !out->fb) {
            gl.genFramebuffers(1, &out->fb);
            gl.bindFramebuffer(GL_FRAMEBUFFER, out->fb);
            gl.framebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, out->tex, 0);
            unsigned status = gl.checkFramebufferStatus(GL_FRAMEBUFFER);
            if (status != GL_FRAMEBUFFER_COMPLETE) { drop(out); out = NULL; r = -ENOTSUP; err = status; why = "the output buffer is not renderable (status in GL)"; }
        } else if (out) {
            gl.bindFramebuffer(GL_FRAMEBUFFER, out->fb);
        }
        if (out) out->used = ++clock_;  /* not the slot the source's import takes */
        if (out) why = "the layer's buffer does not import, or no program";
        else if (r != -ENOTSUP) why = "the output buffer does not import (EGL error, or -errno of its fd)";
        if (out && (in = import(srcp)) != NULL && ensure_program()) {
            wait_fence(src_fence);
            wait_fence(dst_fence);
            gl.disable(GL_BLEND);
            gl.disable(GL_SCISSOR_TEST);
            gl.activeTexture(GL_TEXTURE0);
            gl.bindTexture(GL_TEXTURE_2D, in->tex);
            gl.useProgram(program);
            draw(src, rect, dst);
            err = gl.getError();
            r = err == GL_NO_ERROR ? 0 : -EIO;
            why = "a GL error";
            *done = done_fence();
        } else if (out && !in) {
            r = -ENOTSUP;
        }
        gl.bindFramebuffer(GL_FRAMEBUFFER, 0);
    }
    if (old_ctx) gl.makeCurrent(old_dpy, old_draw, old_read, old_ctx);
    else gl.makeCurrent(dpy, NULL, NULL, NULL);
    pthread_mutex_unlock(&lock);
    if (r) fprintf(stderr, "apklayer-gfx: composer copy %ux%u (0x%llx, stride %u, %d planes) -> %ux%u (0x%llx, stride %u offset %u, %d planes) failed: %s (GL 0x%x, EGL 0x%x)\n",
                   src->width, src->height, (unsigned long long)src->modifier, src->stride, srcp->num_planes, dst->width, dst->height,
                   (unsigned long long)dst->modifier, dst->stride, dst->offset, dstp->num_planes, why, err, last_egl);
    if (r && *done >= 0) { close(*done); *done = -1; }
    return r;
}

/* Whether the GPU can sample src (imported and kept): the composer asks at validate, before it takes the frame. */
bool apklayer_gfx_blit_can_read(struct gbm_device *gbm, const struct apklayer_gfx_blit_image *src)
{
    const struct apklayer_gfx_blit_planes s = one_plane(src);
    return apklayer_gfx_blit_planes_can_read(gbm, &s);
}

bool apklayer_gfx_blit_planes_can_read(struct gbm_device *gbm, const struct apklayer_gfx_blit_planes *src)
{
    pthread_once(&load_once, load_symbols);
    if (!gl.getError) return false;
    pthread_mutex_lock(&lock);
    bool ok = false;
    struct stat st;
    /* imported already: no context switch (SurfaceFlinger asks every frame) */
    if (fstat(src->image.fd, &st) == 0)
        for (size_t i = 0; i < sizeof imports / sizeof *imports && !ok; i++) ok = !imports[i].forgotten && same_import(&imports[i], &st, src);
    if (!ok && context(gbm)) {
        EGLp old_dpy = gl.getCurrentDisplay(), old_ctx = gl.getCurrentContext(), old_draw = gl.getCurrentSurface(EGL_DRAW),
             old_read = gl.getCurrentSurface(EGL_READ);
        if (gl.makeCurrent(dpy, NULL, NULL, ctx)) ok = import(src) != NULL;
        if (old_ctx) gl.makeCurrent(old_dpy, old_draw, old_read, old_ctx);
        else gl.makeCurrent(dpy, NULL, NULL, NULL);
    }
    pthread_mutex_unlock(&lock);
    return ok;
}

void apklayer_gfx_blit_forget(int fd)
{
    struct stat st;
    if (fd < 0 || fstat(fd, &st) != 0) return;
    pthread_mutex_lock(&lock);
    for (size_t i = 0; i < sizeof imports / sizeof *imports; i++)
        if (imports[i].tex && imports[i].dev == st.st_dev && imports[i].ino == st.st_ino) imports[i].forgotten = true;
    pthread_mutex_unlock(&lock);
}
