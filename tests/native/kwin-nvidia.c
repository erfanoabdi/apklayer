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

__attribute__((constructor)) static void hook(void)
{
    PFNEGLGETPROCADDRESSPROC *slot = (PFNEGLGETPROCADDRESSPROC *)dlsym(RTLD_DEFAULT, "epoxy_eglGetProcAddress");
    if (slot) *slot = get_proc;
}
