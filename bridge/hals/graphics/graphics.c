/* apklayer graphics HAL, host side: GPU buffers from libgbm (see include/apklayer/graphics.h). */
#define _GNU_SOURCE
#include "apklayer/graphics.h"
#include "gfx_private.h"
#include "readback.h"

#include <dirent.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

static int open_node(const char *path)
{
    return open(path, O_RDWR | O_CLOEXEC);
}

/* Whether fd and the node at path belong to different DRM devices (any node of a device: primary or render). */
static bool other_device(int fd, const char *render_node, const char *path)
{
    /* The CLI supplies the same render node when the window stays on one GPU. */
    struct stat render, compositor;
    if (path && render_node && !strcmp(path, render_node) &&
        fstat(fd, &render) == 0 && stat(path, &compositor) == 0 &&
        S_ISCHR(render.st_mode) && S_ISCHR(compositor.st_mode) && render.st_rdev == compositor.st_rdev)
        return false;
    int other = path ? open_node(path) : -1;
    drmDevicePtr a = NULL, b = NULL;
    bool differ = other >= 0 && drmGetDevice2(fd, 0, &a) == 0 && drmGetDevice2(other, 0, &b) == 0 && !drmDevicesEqual(a, b);
    drmFreeDevice(&a);
    drmFreeDevice(&b);
    if (other >= 0) close(other);
    return differ;
}

/* A device without a GPU driver (vgem: Mesa gives it kms_swrast, whose dumb buffers its render node refuses, and the primary node shares
 * none across processes) allocates nothing: refused here with a reason rather than failing in a renderer later. */
static bool allocates(struct gbm_device *gbm)
{
    struct gbm_bo *probe = gbm_bo_create(gbm, 1, 1, GBM_FORMAT_ARGB8888, GBM_BO_USE_RENDERING);
    if (probe) gbm_bo_destroy(probe);
    return probe != NULL;
}

struct apklayer_gfx *apklayer_gfx_open(const char *render_node)
{
    if (!render_node) render_node = getenv("APKLAYER_RENDER_NODE");
    int fd = -1;
    if (render_node) {
        fd = open_node(render_node);
    } else {
        char path[64];
        for (int i = 128; i < 192 && fd < 0; i++) {
            snprintf(path, sizeof path, "/dev/dri/renderD%d", i);
            fd = open_node(path);
        }
    }
    if (fd < 0) return NULL;
    struct apklayer_gfx *gfx = calloc(1, sizeof *gfx);
    if (!gfx) { close(fd); errno = ENOMEM; return NULL; }
    gfx->fd = fd;
    const char *angle = getenv("APKLAYER_ANGLE_ACTIVE");
    gfx->angle = angle && *angle;
    drmVersionPtr version = drmGetVersion(fd);
    gfx->shadowed = version && version->name && !strcmp(version->name, "virtio_gpu");
    gfx->amd = version && version->name && !strcmp(version->name, "amdgpu");
    gfx->intel = version && version->name && (!strcmp(version->name, "i915") || !strcmp(version->name, "xe"));
    drmFreeVersion(version);
    gfx->gbm = gbm_create_device(fd);
    if (gfx->gbm && !allocates(gfx->gbm)) {
        fprintf(stderr, "apklayer-gfx: %s allocates no buffers (no GPU driver): choose another GPU (apklayer gpus)\n", render_node ? render_node : "the render node");
        gbm_device_destroy(gfx->gbm);
        gfx->gbm = NULL;
    }
    if (!gfx->gbm) { close(fd); free(gfx); errno = ENODEV; return NULL; }
    gfx->other_gpu = other_device(fd, render_node, getenv("APKLAYER_COMPOSITOR_NODE"));  /* CLI compositor DMA-BUF feedback */
    if (gfx->other_gpu) fprintf(stderr, "apklayer-gfx: %s is not the compositor's GPU: window buffers are LINEAR\n", render_node ? render_node : "the render node");
    return gfx;
}

void apklayer_gfx_close(struct apklayer_gfx *gfx)
{
    if (!gfx) return;
    apklayer_gfx_shadow_close();
    apklayer_gfx_transfer_close(gfx->gbm);
    gbm_device_destroy(gfx->gbm);
    close(gfx->fd);
    free(gfx);
}

struct gbm_device *apklayer_gfx_gbm_device(struct apklayer_gfx *gfx) { return gfx->gbm; }

static uint32_t gbm_flags(struct apklayer_gfx *gfx, uint32_t usage)
{
    uint32_t f = 0;
    /* APKLAYER_GFX_SAMPLE needs no flag: GBM has no texturing bit, any allocated buffer can be imported as a texture */
    if (usage & APKLAYER_GFX_RENDER) f |= GBM_BO_USE_RENDERING;
    /* shortcut: window buffers rendered on another GPU are LINEAR (what every compositor GPU imports; its GPU scans out); a modifier
     * both share (the compositor's dmabuf feedback tranches against this device's) would keep tiling: worth it for dGPU frame times */
    if (usage & APKLAYER_GFX_SCANOUT) f |= gfx->other_gpu ? GBM_BO_USE_LINEAR : GBM_BO_USE_SCANOUT;
    if (usage & (APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE)) f |= GBM_BO_USE_LINEAR; /* the CPU needs a linear layout */
    return f;
}

/* YUV plane geometry when GBM lacks native multi-planar allocation. Each
 * plane has its own correctly typed R/RG resource; no format reinterpretation. */
static const struct pack_spec packs[] = {
    { DRM_FORMAT_NV12, DRM_FORMAT_R8, 2, { { 1, 1, 1 }, { 1, 2, 1 } } },
    { DRM_FORMAT_NV21, DRM_FORMAT_R8, 2, { { 1, 1, 1 }, { 1, 2, 1 } } },
    { DRM_FORMAT_NV16, DRM_FORMAT_R8, 2, { { 1, 1, 1 }, { 1, 1, 1 } } },
    { DRM_FORMAT_YUV420, DRM_FORMAT_R8, 3, { { 1, 1, 1 }, { 1, 2, 2 }, { 1, 2, 2 } } },
    { DRM_FORMAT_YVU420, DRM_FORMAT_R8, 3, { { 1, 1, 1 }, { 1, 2, 2 }, { 1, 2, 2 } } },
    { DRM_FORMAT_P010, DRM_FORMAT_R16, 2, { { 1, 1, 1 }, { 1, 2, 1 } } },
};

const struct pack_spec *find_pack(uint32_t fourcc)
{
    for (size_t i = 0; i < sizeof packs / sizeof *packs; i++) if (packs[i].fourcc == fourcc) return &packs[i];
    return NULL;
}

/* apklayer patch: keep GPU plane resources typed correctly. Reinterpreting a
 * tall R8 resource as NV12 imports on virgl but samples the wrong texels. */
uint32_t plane_format(const struct pack_spec *sp, int p)
{
    if (!p || sp->plane[p].stride_div == 2) return sp->base;
    return sp->base == DRM_FORMAT_R16 ? DRM_FORMAT_GR1616 : DRM_FORMAT_GR88;
}

static bool supports_packed(struct apklayer_gfx *gfx, const struct pack_spec *sp, uint32_t flags)
{
    if (!sp) return false;
    for (int p = 0; p < sp->planes; p++)
        if (!gbm_device_is_format_supported(gfx->gbm, plane_format(sp, p), flags | GBM_BO_USE_LINEAR)) return false;
    return true;
}

bool apklayer_gfx_supports(struct apklayer_gfx *gfx, uint32_t fourcc, uint32_t usage)
{
    uint32_t flags = gbm_flags(gfx, usage);
    return gbm_device_is_format_supported(gfx->gbm, fourcc, flags) != 0 ||
        supports_packed(gfx, find_pack(fourcc), flags);
}

static void buffer_init(struct apklayer_gfx_buffer *out, uint32_t w, uint32_t h, uint32_t fourcc)
{
    memset(out, 0, sizeof *out);
    for (int i = 0; i < APKLAYER_GFX_MAX_PLANES; i++) out->fd[i] = -1;
    out->width = w;
    out->height = h;
    out->fourcc = fourcc;
    out->alloc_fourcc = fourcc;
    out->alloc_width = w;
    out->alloc_height = h;
}

static int alloc_packed(struct apklayer_gfx *gfx, struct apklayer_gfx_buffer *out, const struct pack_spec *sp, uint32_t usage)
{
    out->packed = 2; /* separate GPU plane resources, presented using the original DMA-BUFs */
    out->num_planes = sp->planes;
    out->modifier = DRM_FORMAT_MOD_LINEAR;
    for (int p = 0; p < sp->planes; p++) {
        uint32_t width = out->width / (p ? 2 : 1);
        uint32_t height = out->height * sp->plane[p].num / sp->plane[p].den;
        uint32_t pf = gbm_flags(gfx, usage) | GBM_BO_USE_LINEAR;
        struct gbm_bo *bo = NULL;
        /* apklayer patch: radeonsi's plain USE_LINEAR plane reports DRM_FORMAT_MOD_INVALID (-ENOTSUP below: no YUV buffer for a video decoder's surface on AMD),
         * so ask for LINEAR by its modifier as the single-plane path does */
        if (gfx->amd && !gfx->other_gpu) {
            bo = gbm_bo_create_with_modifiers2(gfx->gbm, width, height, plane_format(sp, p), &(uint64_t){ DRM_FORMAT_MOD_LINEAR }, 1, pf & ~GBM_BO_USE_LINEAR);
            if (bo && gbm_bo_get_modifier(bo) != DRM_FORMAT_MOD_LINEAR) { gbm_bo_destroy(bo); bo = NULL; }
        }
        if (!bo) bo = gbm_bo_create(gfx->gbm, width, height, plane_format(sp, p), pf);
        if (!bo) return errno ? -errno : -ENOMEM;
        out->fd[p] = gbm_bo_get_fd(bo);
        out->stride[p] = gbm_bo_get_stride(bo);
        uint64_t modifier = gbm_bo_get_modifier(bo);
        gbm_bo_destroy(bo);
        if (out->fd[p] < 0) return -EIO;
        if (modifier != DRM_FORMAT_MOD_LINEAR) return -ENOTSUP;
    }
    return 0;
}

/* The flags of a new buffer: gbm_flags, but a buffer the CPU draws and the GPU samples (a software-rendered window, composed by
 * SurfaceFlinger) is tiled where the GPU samples LINEAR only as an external texture (NVIDIA: SurfaceFlinger's GL_TEXTURE_2D import failed,
 * glEGLImageTargetTexture2DOES 0x502, and PGR's login dialog showed only its dim). Its CPU map goes through the GPU (readback.c). */
static uint32_t alloc_flags(struct apklayer_gfx *gfx, uint32_t fourcc, uint32_t usage,
                            uint32_t f, bool *supported)
{
    /* UTM's virtio-gpu (virglrenderer) drops the CPU transfers into RGBX/BGRX scanout resources (the pixels stay 0,0,0,ff;
     * gfx-readback "window buffer"): a CPU-drawn X window is a plain resource there (the compositor samples it; it is not scanned out) */
    if (gfx->shadowed && (f & GBM_BO_USE_SCANOUT) && (usage & (APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE)) &&
        (fourcc == DRM_FORMAT_XBGR8888 || fourcc == DRM_FORMAT_XRGB8888)) f &= ~GBM_BO_USE_SCANOUT;
    /* Intel's plain LINEAR buffer has the exact pitch (865 px: 3460 B) and AMD's compositor refuses to
     * import it ("importing the supplied dmabufs failed"); with SCANOUT too the pitch is 256-aligned, which every GPU imports */
    if (gfx->other_gpu && (usage & APKLAYER_GFX_SCANOUT) && gbm_device_is_format_supported(gfx->gbm, fourcc, f | GBM_BO_USE_SCANOUT)) {
        *supported = true;
        return f | GBM_BO_USE_SCANOUT;
    }
    /* CPU-drawn windows need a tiled modifier when the compositor EGL can sample LINEAR only as an external texture. ANGLE handles their CPU
     * lock/read/write through its Vulkan transfer path; SurfaceFlinger still imports the buffer through EGL, so it needs this layout.
     * The same for any CPU-written texture (GPU_SAMPLED_IMAGE | CPU_WRITE: YouTube's AVIF thumbnails wrapped as HARDWARE bitmaps): Skia binds
     * them as GL_TEXTURE_2D (NVIDIA: glEGLImageTargetTexture2DOES 0x502 on LINEAR, the thumbnails showed stale texels) and ANGLE's Vulkan
     * import of a LINEAR one failed (vkCreateImage VK_ERROR_FORMAT_NOT_SUPPORTED, EGL_BAD_PARAMETER). */
    if ((f & GBM_BO_USE_LINEAR) && (usage & (APKLAYER_GFX_SCANOUT | APKLAYER_GFX_SAMPLE)) && (usage & (APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE))
        && !(gfx->other_gpu && (usage & APKLAYER_GFX_SCANOUT))  /* another GPU's compositor needs LINEAR */
        && apklayer_gfx_transfer_supported(fourcc)  /* what readback.c copies (RGBA/BGRA/RGBX/BGRX, RGB888, RGB565) */
        && apklayer_gfx_linear_external_only(gfx->gbm, fourcc)) {
        uint32_t tiled = (f & ~GBM_BO_USE_LINEAR) | GBM_BO_USE_RENDERING;  /* rendering: the upload is a blit into it */
        if (gbm_device_is_format_supported(gfx->gbm, fourcc, tiled)) {
            *supported = true;
            return tiled;
        }
        fprintf(stderr, "apklayer-gfx: fourcc 0x%x cannot be tiled here: its CPU-drawn buffer stays LINEAR (the GPU may not sample it)\n", fourcc);
    }
    return f;
}

int apklayer_gfx_alloc(struct apklayer_gfx *gfx, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t usage,
                       struct apklayer_gfx_buffer *out)
{
    uint32_t flags = gbm_flags(gfx, usage);
    bool supported = gbm_device_is_format_supported(gfx->gbm, fourcc, flags) != 0;
    const struct pack_spec *pack = supported ? NULL : find_pack(fourcc);
    if (!supported && !supports_packed(gfx, pack, flags)) return -ENOTSUP;
    buffer_init(out, width, height, fourcc);
    int r = 0;
    flags = alloc_flags(gfx, fourcc, usage, flags, &supported);
    if (supported) {
        struct gbm_bo *bo = NULL;
        /* AMD: LINEAR asked for by its modifier. radeonsi's plain USE_LINEAR buffer reports DRM_FORMAT_MOD_INVALID, so its CPU-drawn windows missed the
         * mapper's direct mmap and shadow paths (map.c: modifier LINEAR), the shell's Vulkan filter, and under framegen paid zfg_stage's copy (sharpen.c).
         * Another GPU's buffer keeps the plain call (its importer's pitch); APKLAYER_GFX_AMD_LINEAR_MOD=0 too (A/B). Intel already reports LINEAR. */
        if ((flags & GBM_BO_USE_LINEAR) && gfx->amd && !gfx->other_gpu) {
            static int mod_off = -1;
            if (mod_off < 0) { const char *e = getenv("APKLAYER_GFX_AMD_LINEAR_MOD"); mod_off = e && strcmp(e, "0") == 0; }
            if (!mod_off) bo = gbm_bo_create_with_modifiers2(gfx->gbm, width, height, fourcc, &(uint64_t){ DRM_FORMAT_MOD_LINEAR }, 1, flags & ~GBM_BO_USE_LINEAR);
            if (bo && gbm_bo_get_modifier(bo) != DRM_FORMAT_MOD_LINEAR) { gbm_bo_destroy(bo); bo = NULL; }
        }
        if ((flags & GBM_BO_USE_LINEAR) && !bo) bo = gbm_bo_create(gfx->gbm, width, height, fourcc, flags);
        /* apklayer patch: NVIDIA GBM rejects LINEAR render targets such as SurfaceFlinger's screenshot buffer.
         * ANGLE can render to the shared tiled modifiers and the mapper can read them back through EGL. */
        bool cpu_render = gfx->angle && !bo && (flags & GBM_BO_USE_LINEAR) && (flags & GBM_BO_USE_RENDERING)
            && (usage & (APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE))
            && !(gfx->other_gpu && (usage & APKLAYER_GFX_SCANOUT)) && apklayer_gfx_transfer_supported(fourcc);
        if (!(flags & GBM_BO_USE_LINEAR) || cpu_render) {
            uint64_t mods[64];
            int n = apklayer_gfx_shared_modifiers(gfx->gbm, fourcc, mods, 64);
            if (n > 0) bo = gbm_bo_create_with_modifiers2(gfx->gbm, width, height, fourcc, mods, (unsigned)n, flags & ~GBM_BO_USE_LINEAR);
        }
        if (!bo && !(flags & GBM_BO_USE_LINEAR)) bo = gbm_bo_create(gfx->gbm, width, height, fourcc, flags);
        /* NVIDIA's GBM makes no LINEAR render target (EINVAL; its EGL renders to no pitch-linear image either): SurfaceFlinger's capture
         * (GPU render + CPU read) is then tiled and the CPU reads it through the GPU (apklayer_gfx_map). Mesa never gets here. */
        if (!bo && !gfx->angle && (flags & (GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING)) == (GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING))
            bo = gbm_bo_create(gfx->gbm, width, height, fourcc, flags & ~GBM_BO_USE_LINEAR);
        /* shortcut: AMD under ANGLE, GPU-render buffers whose GBM pitch is not the LINEAR one are made LINEAR. GBM reports no modifier for them; the Vulkan
         * HAL and ANGLE's EGL read that as LINEAR with GBM's pitch (1024 B for 161 px, RADV: 768) and RADV refuses the layout (hardware bitmaps; the
         * buffers of a resized window: SurfaceFlinger's import failed). Equal pitches keep GBM's layout (always LINEAR made the 3072x1920 windows black).
         * Tiled, DCC-aware modifiers (modifiers.c) are the way to the full speed. */
        if (bo && gfx->angle && gfx->amd && (usage & APKLAYER_GFX_RENDER)) {
            uint64_t linear = DRM_FORMAT_MOD_LINEAR;
            struct gbm_bo *lin = gbm_bo_create_with_modifiers2(gfx->gbm, width, height, fourcc, &linear, 1, flags & ~GBM_BO_USE_LINEAR);
            if (lin && getenv("APKLAYER_GFX_DEBUG"))
                fprintf(stderr, "apklayer-gfx: amd render buffer %ux%u fourcc 0x%x usage 0x%x flags 0x%x: gbm modifier 0x%llx stride %u, linear stride %u -> %s\n", width, height, fourcc, usage, flags,
                        (unsigned long long)gbm_bo_get_modifier(bo), gbm_bo_get_stride_for_plane(bo, 0), gbm_bo_get_stride_for_plane(lin, 0),
                        gbm_bo_get_stride_for_plane(lin, 0) != gbm_bo_get_stride_for_plane(bo, 0) ? "made linear" : "kept as GBM made it");
            if (lin && gbm_bo_get_stride_for_plane(lin, 0) != gbm_bo_get_stride_for_plane(bo, 0)) { gbm_bo_destroy(bo); bo = lin; }
            else if (lin) gbm_bo_destroy(lin);
        }
        /* AMD and Intel (Mesa GBM): a GPU-render buffer gets an explicit modifier. GBM's implicit tiled layout is exported with no modifier and its
         * importers (the Vulkan HAL's swapchain images, the shell, SurfaceFlinger) read that as LINEAR: Endfield's title screen came out cut into repeating
         * tiles on RADV Renoir (its data and decode were right; with LINEAR the picture is clean, CHANGELOG 2026-11-23). First choice: an explicit tiled
         * modifier every importer lists (modifiers.c apklayer_gfx_tiled_modifiers); else LINEAR. APKLAYER_GFX_LINEAR=0 keeps GBM's implicit layout,
         * =1 makes every GPU-render buffer LINEAR on any GPU (NVIDIA's GBM refuses LINEAR render targets: it keeps its own layout there). */
        const char *lin_env = getenv("APKLAYER_GFX_LINEAR");
        bool want_linear = lin_env ? strcmp(lin_env, "0") != 0 : (gfx->amd || gfx->intel);
        if (bo && !lin_env && !gfx->angle && (gfx->amd || gfx->intel) && (usage & APKLAYER_GFX_RENDER) && !(flags & GBM_BO_USE_LINEAR)) {
            uint64_t mods[64];
            int n = apklayer_gfx_tiled_modifiers(gfx->gbm, fourcc, (usage & APKLAYER_GFX_SCANOUT) != 0, mods, 64);
            struct gbm_bo *tiled = n > 0 ? gbm_bo_create_with_modifiers2(gfx->gbm, width, height, fourcc, mods, (unsigned)n, flags) : NULL;
            if (getenv("APKLAYER_GFX_DEBUG")) fprintf(stderr, "apklayer-gfx: render buffer %ux%u fourcc 0x%x usage 0x%x: %d tiled modifiers -> %s 0x%llx\n", width, height, fourcc,
                                                      usage, n, tiled ? "tiled" : "linear", tiled ? (unsigned long long)gbm_bo_get_modifier(tiled) : 0ull);
            if (tiled) { gbm_bo_destroy(bo); bo = tiled; want_linear = false; }
        }
        if (bo && (usage & APKLAYER_GFX_RENDER) && want_linear) {
            uint64_t linear = DRM_FORMAT_MOD_LINEAR;
            struct gbm_bo *lin = gbm_bo_create_with_modifiers2(gfx->gbm, width, height, fourcc, &linear, 1, flags & ~GBM_BO_USE_LINEAR);
            if (lin) { gbm_bo_destroy(bo); bo = lin; }
            if (getenv("APKLAYER_GFX_DEBUG")) fprintf(stderr, "apklayer-gfx: LINEAR %ux%u fourcc 0x%x usage 0x%x: %s\n", width, height, fourcc, usage, lin ? "made" : "refused");
        }
        if (!bo) { fprintf(stderr, "apklayer-gfx: gbm_bo_create %ux%u fourcc 0x%x flags 0x%x failed: %s\n", width, height, fourcc, flags, strerror(errno)); return errno ? -errno : -ENOMEM; }
        out->modifier = gbm_bo_get_modifier(bo);
        if (getenv("APKLAYER_GFX_DEBUG")) fprintf(stderr, "apklayer-gfx: alloc %ux%u fourcc 0x%x usage 0x%x flags 0x%x: modifier 0x%llx\n", width, height, fourcc, usage, flags, (unsigned long long)out->modifier);
        out->num_planes = gbm_bo_get_plane_count(bo);
        r = out->num_planes < 1 || out->num_planes > APKLAYER_GFX_MAX_PLANES ? -ENOTSUP : 0;
        for (int i = 0; !r && i < out->num_planes; i++) {
            out->fd[i] = gbm_bo_get_fd_for_plane(bo, i);
            out->stride[i] = gbm_bo_get_stride_for_plane(bo, i);
            out->offset[i] = gbm_bo_get_offset(bo, i);
            if (out->fd[i] < 0) r = errno ? -errno : -EIO;
        }
        gbm_bo_destroy(bo);
    } else {
        r = alloc_packed(gfx, out, pack, usage);
    }
    if (r) apklayer_gfx_buffer_close(out);
    return r;
}

int apklayer_gfx_alloc_blob(struct apklayer_gfx *gfx, uint64_t size, struct apklayer_gfx_buffer *out)
{
    (void)gfx;
    buffer_init(out, (uint32_t)size, 1, 0);
    int fd = memfd_create("apklayer-blob", MFD_CLOEXEC);
    if (fd < 0) return -errno;
    if (ftruncate(fd, (off_t)size) < 0) { int e = errno; close(fd); return -e; }
    out->num_planes = 1;
    out->fd[0] = fd;
    out->stride[0] = (uint32_t)size;
    return 0;
}

/* A YUV buffer only the CPU touches (a software encoder's input, a software decoder's byte-buffer output): its planes one after another in
 * shared memory, so every process's lock maps the same pages, as a device's gralloc does. The GPU-plane fallback (packed 2) locks
 * through a private copy per lock, so a reader in another process saw the bytes from before a writer's unlock: MediaCodec queues an
 * input image while its own view is still mapped (CCodec's GraphicBlockBuffer), and the encoder read black frames. */
int apklayer_gfx_alloc_memory(struct apklayer_gfx *gfx, uint32_t width, uint32_t height, uint32_t fourcc, struct apklayer_gfx_buffer *out)
{
    (void)gfx;
    const struct pack_spec *sp = find_pack(fourcc);
    if (!sp) return -ENOTSUP;
    buffer_init(out, width, height, fourcc);
    uint32_t luma = (width * (sp->base == DRM_FORMAT_R16 ? 2 : 1) + 63) & ~63u;
    size_t size = 0;
    for (int p = 0; p < sp->planes; p++) {
        out->stride[p] = luma / sp->plane[p].stride_div;
        out->offset[p] = (uint32_t)size;
        size += (size_t)out->stride[p] * ((height * sp->plane[p].num + sp->plane[p].den - 1) / sp->plane[p].den);
    }
    int fd = memfd_create("apklayer-yuv", MFD_CLOEXEC);
    if (fd < 0) return -errno;
    if (ftruncate(fd, (off_t)size) < 0) { int e = errno; close(fd); return -e; }
    out->packed = 3;
    out->num_planes = sp->planes;
    out->modifier = DRM_FORMAT_MOD_LINEAR;
    for (int p = 0; p < sp->planes; p++) out->fd[p] = fd;  /* one fd repeated: apklayer_gfx_buffer_close closes it once */
    return 0;
}

void apklayer_gfx_buffer_close(struct apklayer_gfx_buffer *buf)
{
    for (int i = 0; i < APKLAYER_GFX_MAX_PLANES; i++) {
        if (buf->fd[i] < 0) continue;
        for (int j = i + 1; j < APKLAYER_GFX_MAX_PLANES; j++) if (buf->fd[j] == buf->fd[i]) buf->fd[j] = -1; /* a repeated fd */
        close(buf->fd[i]);
        buf->fd[i] = -1;
    }
}
