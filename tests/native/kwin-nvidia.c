/* Preloaded into the tests' own `kwin_wayland --virtual` (tests/lib/headless.py), nothing else: makes it draw on NVIDIA. KWin 6.3's virtual output takes
 * its buffers from gbm_bo_create and imports them into EGL without their modifier; NVIDIA then takes a block-linear buffer for a linear one, which it cannot
 * draw into: every frame goes into an incomplete framebuffer, nothing is on screen, and a ScreenShot2 call never answers. Here the import gets the buffer's
 * modifier. Imports that name one, and other drivers' buffers, pass unchanged. */
#define _GNU_SOURCE
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <dlfcn.h>
#include <drm_fourcc.h>
#include <gbm.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static struct { dev_t dev; ino_t ino; uint64_t modifier; } known[64];  /* the last buffers made; an output has three or four */
static unsigned made;
static PFNEGLCREATEIMAGEKHRPROC create_image;

static EGLImageKHR EGLAPIENTRY import(EGLDisplay dpy, EGLContext ctx, EGLenum target, EGLClientBuffer buffer, const EGLint *attr)
{
    EGLint a[64];
    int n = 0, fd = -1, planes = 1, named = 0;
    struct stat st;
    if (target != EGL_LINUX_DMA_BUF_EXT || !attr) return create_image(dpy, ctx, target, buffer, attr);
    for (; attr[n] != EGL_NONE && n < 56; n += 2) {
        if (attr[n] == EGL_DMA_BUF_PLANE0_FD_EXT) fd = attr[n + 1];
        else if (attr[n] == EGL_DMA_BUF_PLANE1_FD_EXT) planes = 2;
        else if (attr[n] == EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT) named = 1;
    }
    if (attr[n] != EGL_NONE || named || planes > 1 || fd < 0 || fstat(fd, &st)) return create_image(dpy, ctx, target, buffer, attr);
    for (unsigned i = 0; i < sizeof known / sizeof *known; i++) {
        if (!known[i].ino || known[i].ino != st.st_ino || known[i].dev != st.st_dev) continue;
        memcpy(a, attr, (size_t)n * sizeof *a);
        a[n++] = EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT; a[n++] = (EGLint)(known[i].modifier & 0xffffffff);
        a[n++] = EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT; a[n++] = (EGLint)(known[i].modifier >> 32);
        a[n] = EGL_NONE;
        return create_image(dpy, ctx, target, buffer, a);
    }
    return create_image(dpy, ctx, target, buffer, attr);
}

struct gbm_bo *gbm_bo_create(struct gbm_device *gbm, uint32_t width, uint32_t height, uint32_t format, uint32_t flags)
{
    static struct gbm_bo *(*real)(struct gbm_device *, uint32_t, uint32_t, uint32_t, uint32_t);
    if (!real) real = (__typeof__(real))dlsym(RTLD_NEXT, "gbm_bo_create");
    struct gbm_bo *bo = real ? real(gbm, width, height, format, flags) : NULL;
    uint64_t modifier = bo ? gbm_bo_get_modifier(bo) : DRM_FORMAT_MOD_INVALID;
    if (modifier == DRM_FORMAT_MOD_INVALID || modifier >> 56 != DRM_FORMAT_MOD_VENDOR_NVIDIA) return bo;
    int fd = gbm_bo_get_fd(bo);
    struct stat st;
    if (fd >= 0 && fstat(fd, &st) == 0) {
        unsigned i = made++ % (sizeof known / sizeof *known);
        known[i].dev = st.st_dev; known[i].ino = st.st_ino; known[i].modifier = modifier;
    }
    if (fd >= 0) close(fd);
    return bo;
}

/* KWin asks libepoxy's eglGetProcAddress for eglCreateImageKHR; libepoxy exports its entry points as function pointers */
static __eglMustCastToProperFunctionPointerType EGLAPIENTRY get_proc(const char *name)
{
    __eglMustCastToProperFunctionPointerType f = eglGetProcAddress(name);
    if (!f || strcmp(name, "eglCreateImageKHR")) return f;
    create_image = (PFNEGLCREATEIMAGEKHRPROC)f;
    return (__eglMustCastToProperFunctionPointerType)import;
}

/* APKLAYER_TEST_HZ=<n>: the virtual output runs at n Hz; KWin's is fixed at 60 (VirtualOutput's mode and render loop, both called through the PLT).
 * KWin 6.8 makes the mode from an OutputModeline, and its new VsyncSource takes the rate from there: with the render loop's rate alone the output stayed at 60 */
static int test_mhz(int mhz) { const char *v = getenv("APKLAYER_TEST_HZ"); return v && atoi(v) > 0 ? atoi(v) * 1000 : mhz; }
void _ZN4KWin10RenderLoop14setRefreshRateEi(void *loop, int mhz)
{
    static void (*real)(void *, int);
    if (!real) real = (__typeof__(real))dlsym(RTLD_NEXT, "_ZN4KWin10RenderLoop14setRefreshRateEi");
    if (real) real(loop, test_mhz(mhz));
}
#define OUTPUT_MODE(sym) void sym(void *mode, const void *size, uint32_t mhz, int flags) \
{ \
    static void (*real)(void *, const void *, uint32_t, int); \
    if (!real) real = (__typeof__(real))dlsym(RTLD_NEXT, #sym); \
    if (real) real(mode, size, (uint32_t)test_mhz((int)mhz), flags); \
}
OUTPUT_MODE(_ZN4KWin10OutputModeC1ERK5QSizej6QFlagsINS0_4FlagEE)
OUTPUT_MODE(_ZN4KWin10OutputModeC2ERK5QSizej6QFlagsINS0_4FlagEE)
OUTPUT_MODE(_ZN4KWin14OutputModelineC1ERK5QSizej6QFlagsINS0_4FlagEE)
OUTPUT_MODE(_ZN4KWin14OutputModelineC2ERK5QSizej6QFlagsINS0_4FlagEE)

__attribute__((constructor)) static void hook(void)
{
    PFNEGLGETPROCADDRESSPROC *slot = (PFNEGLGETPROCADDRESSPROC *)dlsym(RTLD_DEFAULT, "epoxy_eglGetProcAddress");
    if (slot) *slot = get_proc;
}
