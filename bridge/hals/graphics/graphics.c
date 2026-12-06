/* apklayer graphics HAL, host side: GPU buffers from libgbm (see include/apklayer/graphics.h). */
#define _GNU_SOURCE
#include "apklayer/graphics.h"
#include "readback.h"

#include <dirent.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#if __has_include(<linux/dma-buf.h>)
#include <linux/dma-buf.h>
#else
/* Sailfish OS's kernel headers have no linux/dma-buf.h: the sync ioctl as the kernel's uapi defines it (Linux 4.6+) */
#include <linux/types.h>
struct dma_buf_sync { __u64 flags; };
#define DMA_BUF_SYNC_READ (1 << 0)
#define DMA_BUF_SYNC_WRITE (2 << 0)
#define DMA_BUF_SYNC_RW (DMA_BUF_SYNC_READ | DMA_BUF_SYNC_WRITE)
#define DMA_BUF_SYNC_START (0 << 2)
#define DMA_BUF_SYNC_END (1 << 2)
#define DMA_BUF_BASE 'b'
#define DMA_BUF_IOCTL_SYNC _IOW(DMA_BUF_BASE, 0, struct dma_buf_sync)
#endif
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

struct apklayer_gfx {
    int fd;
    struct gbm_device *gbm;
    bool other_gpu;  /* not the compositor's GPU: window buffers must be importable there */
    bool angle;      /* ANGLE handles GPU transfers when a CPU buffer needs staging */
    bool amd;        /* amdgpu: GBM's implicit-modifier layout (pitch aligned its own way) is not what RADV or ANGLE derive from "LINEAR" */
    bool intel;      /* i915 / xe: Mesa GBM's implicit tiled layout, same trap as amd */
    bool shadowed;   /* virtio-gpu: a dma-buf's mmap is the guest's shadow copy, not what the host GPU drew (GBM maps through a transfer) */
    bool tiled_unmappable;  /* GBM imported a tiled buffer but did not map it (NVIDIA): later maps go to the GPU transfer at once */
};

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
static const struct pack_spec {
    uint32_t fourcc, base;  /* base: DRM_FORMAT_R8 or DRM_FORMAT_R16 */
    int planes;
    struct { int num, den; int stride_div; } plane[3]; /* plane height = h * num / den; stride = luma stride / stride_div */
} packs[] = {
    { DRM_FORMAT_NV12, DRM_FORMAT_R8, 2, { { 1, 1, 1 }, { 1, 2, 1 } } },
    { DRM_FORMAT_NV21, DRM_FORMAT_R8, 2, { { 1, 1, 1 }, { 1, 2, 1 } } },
    { DRM_FORMAT_NV16, DRM_FORMAT_R8, 2, { { 1, 1, 1 }, { 1, 1, 1 } } },
    { DRM_FORMAT_YUV420, DRM_FORMAT_R8, 3, { { 1, 1, 1 }, { 1, 2, 2 }, { 1, 2, 2 } } },
    { DRM_FORMAT_YVU420, DRM_FORMAT_R8, 3, { { 1, 1, 1 }, { 1, 2, 2 }, { 1, 2, 2 } } },
    { DRM_FORMAT_P010, DRM_FORMAT_R16, 2, { { 1, 1, 1 }, { 1, 2, 1 } } },
};

static const struct pack_spec *find_pack(uint32_t fourcc)
{
    for (size_t i = 0; i < sizeof packs / sizeof *packs; i++) if (packs[i].fourcc == fourcc) return &packs[i];
    return NULL;
}

/* apklayer patch: keep GPU plane resources typed correctly. Reinterpreting a
 * tall R8 resource as NV12 imports on virgl but samples the wrong texels. */
static uint32_t plane_format(const struct pack_spec *sp, int p)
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
        struct gbm_bo *bo = gbm_bo_create(gfx->gbm, width, height, plane_format(sp, p), gbm_flags(gfx, usage) | GBM_BO_USE_LINEAR);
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
     * lock/read/write through its Vulkan transfer path; SurfaceFlinger still imports the buffer through EGL, so it needs this layout. */
    if ((f & GBM_BO_USE_LINEAR) && (usage & APKLAYER_GFX_SCANOUT) && (usage & (APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE))
        && !gfx->other_gpu  /* another GPU's compositor needs LINEAR */
        && apklayer_gfx_transfer_supported(fourcc)  /* what readback.c copies (RGBA/BGRA/RGBX/BGRX, RGB888, RGB565) */
        && apklayer_gfx_linear_external_only(gfx->gbm, fourcc)) {
        uint32_t tiled = (f & ~GBM_BO_USE_LINEAR) | GBM_BO_USE_RENDERING;  /* rendering: the upload is a blit into it */
        if (gbm_device_is_format_supported(gfx->gbm, fourcc, tiled)) {
            *supported = true;
            return tiled;
        }
        fprintf(stderr, "apklayer-gfx: fourcc 0x%x cannot be tiled here: its CPU-drawn window stays LINEAR (the compositor may not show it)\n", fourcc);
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
        if (flags & GBM_BO_USE_LINEAR) bo = gbm_bo_create(gfx->gbm, width, height, fourcc, flags);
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

struct apklayer_gfx_mapping {
    struct gbm_bo *bo;
    void *map_data;
    void *blob;      /* a direct mmap, or NULL */
    size_t blob_len;
    int dma_fds[APKLAYER_GFX_MAX_PLANES];
    int num_dma_fds;
    uint64_t dma_access;
    void *stage;
    size_t stage_offset[4], plane_size[4];
    void *plane_addr[4];
    struct apklayer_gfx_mapping *plane_map[4];
    int planes;
    bool write;
    void *mapped;                        /* a tiled buffer's map, read and written through the linear copy in stage */
    uint32_t map_stride, stage_stride, row_bytes, rows;
    struct gbm_device *upload_gbm;       /* a tiled buffer the driver maps not at all, written: stage goes back through the GPU */
    int upload_fd;
    uint32_t upload_w, upload_h, upload_fourcc, upload_stride, upload_offset;
    uint64_t upload_modifier;
    void *shadow;                        /* shadow.c's token: stage is its persistent copy (not freed here) */
    uint32_t row_top, row_bottom;        /* apklayer_gfx_mapping_rows: the rows written back at the unmap (bottom 0: all) */
    bool suspended;                      /* apklayer_gfx_mapping_suspend: kept mapped, the CPU access ended */
};

/* One diagnostic per graphics-HAL process: Surface lock/unlock may request
 * several CPU mappings per frame, so never log every ANGLE copy. */
static pthread_mutex_t angle_map_log_lock = PTHREAD_MUTEX_INITIALIZER;
static bool angle_map_logged;

static void log_angle_map_once(uint32_t width, uint32_t height, uint32_t format, uint32_t stride, uint64_t modifier)
{
    const char *debug = getenv("APKLAYER_GFX_DEBUG");
    if (!debug || !*debug || !strcmp(debug, "0")) return;
    pthread_mutex_lock(&angle_map_log_lock);
    if (!angle_map_logged) {
        fprintf(stderr, "[gfx] ANGLE GPU CPU-map path: %ux%u format 0x%x stride %u modifier 0x%llx\n",
                width, height, format, stride, (unsigned long long)modifier);
        angle_map_logged = true;
    }
    pthread_mutex_unlock(&angle_map_log_lock);
}

static int dma_buf_sync(int fd, uint64_t flags)
{
    struct dma_buf_sync sync = { .flags = flags };
    int rc;
    do {
        rc = ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
    } while (rc < 0 && (errno == EINTR || errno == EAGAIN));
    return rc;
}

static bool dma_buf_covers(int fd, size_t length)
{
    struct stat st;
    if (fstat(fd, &st) < 0) return false;
    if (st.st_size < 0 || (uint64_t)st.st_size < length) { errno = EINVAL; return false; }
    return true;
}

static void *map_linear_dma_buf(int fd, size_t length, bool write,
                               struct apklayer_gfx_mapping *mapping)
{
    if (!dma_buf_covers(fd, length)) return NULL;
    void *base = mmap(NULL, length, PROT_READ | (write ? PROT_WRITE : 0), MAP_SHARED, fd, 0);
    if (base == MAP_FAILED) return NULL;
    uint64_t access = write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ;
    if (dma_buf_sync(fd, DMA_BUF_SYNC_START | access) < 0) {
        int error = errno;
        munmap(base, length);
        errno = error;
        return NULL;
    }
    mapping->blob = base;
    mapping->blob_len = length;
    mapping->dma_fds[0] = fd;
    mapping->num_dma_fds = 1;
    mapping->dma_access = access;
    return base;
}

/* A write map of a tiled buffer through stage: its pixels go to the buffer through the GPU at the unmap. */
static void set_upload(struct apklayer_gfx_mapping *m, struct apklayer_gfx *gfx, const struct gbm_import_fd_data *fd_data,
                       const struct apklayer_gfx_buffer *buf)
{
    m->upload_gbm = gfx->gbm; m->upload_fd = fd_data->fd; m->upload_w = fd_data->width; m->upload_h = fd_data->height;
    m->upload_fourcc = fd_data->format; m->upload_stride = buf->stride[0]; m->upload_offset = buf->offset[0]; m->upload_modifier = buf->modifier;
}

void *apklayer_gfx_map(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *buf, int plane, bool write,
                       uint32_t *stride, struct apklayer_gfx_mapping **mapping)
{
    if (plane < 0 || plane >= buf->num_planes) { errno = EINVAL; return NULL; }
    if (!buf->packed && buf->num_planes > 1) {
        if (buf->modifier != DRM_FORMAT_MOD_LINEAR) { errno = ENOTSUP; return NULL; }
        uint8_t *base = apklayer_gfx_map_linear(gfx, buf, write, stride, mapping);
        if (!base) return NULL;
        *stride = buf->stride[plane];
        return base + buf->offset[plane];
    }
    struct apklayer_gfx_mapping *m = calloc(1, sizeof *m);
    if (!m) { errno = ENOMEM; return NULL; }
    uint8_t *addr = NULL;
    size_t offset = buf->fourcc == 0 ? 0 : buf->offset[plane];
    if (buf->fourcc != 0 && !buf->packed && buf->num_planes == 1 && buf->modifier == DRM_FORMAT_MOD_LINEAR && !gfx->shadowed) {
        uint64_t bytes = (uint64_t)buf->stride[0] * buf->alloc_height;
        if (bytes && bytes <= SIZE_MAX - offset &&
            (addr = map_linear_dma_buf(buf->fd[0], offset + (size_t)bytes, write, m))) {
            *stride = buf->stride[plane];
            *mapping = m;
            return addr + offset;
        }
    }
    if (buf->fourcc == 0 || buf->packed == 3) { /* plain memory: a BLOB, or CPU-only YUV planes (apklayer_gfx_alloc_memory) */
        struct stat st;
        m->blob_len = buf->fourcc == 0 ? buf->width : fstat(buf->fd[0], &st) == 0 ? (size_t)st.st_size : 0;
        void *p = mmap(NULL, m->blob_len, PROT_READ | (write ? PROT_WRITE : 0), MAP_SHARED, buf->fd[0], 0);
        if (p != MAP_FAILED) { addr = p; m->blob = p; }
    } else {
        struct gbm_import_fd_data fd_data = {
            .fd = buf->fd[0], .width = buf->alloc_width, .height = buf->alloc_height,
            .stride = buf->packed ? buf->stride[0] : buf->stride[plane], .format = buf->alloc_fourcc,
        };
        if (buf->packed == 2) {
            const struct pack_spec *sp = find_pack(buf->fourcc);
            if (!sp) { free(m); errno = ENOTSUP; return NULL; }
            fd_data.fd = buf->fd[plane];
            fd_data.width = buf->width / (plane ? 2 : 1);
            fd_data.height = buf->height * sp->plane[plane].num / sp->plane[plane].den;
            fd_data.stride = buf->stride[plane];
            fd_data.format = plane_format(sp, plane);
            uint64_t bytes = (uint64_t)fd_data.stride * fd_data.height;
            if (buf->modifier == DRM_FORMAT_MOD_LINEAR && !gfx->shadowed && bytes && bytes <= SIZE_MAX - offset &&
                (addr = map_linear_dma_buf(fd_data.fd, offset + (size_t)bytes, write, m))) {
                *stride = fd_data.stride;
                *mapping = m;
                return addr + offset;
            }
        }
        uint32_t map_stride = 0;
        bool can_transfer = !buf->packed && buf->num_planes == 1 && apklayer_gfx_transfer_supported(fd_data.format);
        bool tiled = buf->modifier != DRM_FORMAT_MOD_LINEAR && buf->modifier != DRM_FORMAT_MOD_INVALID;
        /* a CPU-drawn tiled window this process locked for writing before: its persistent copy, no GPU work (shadow.c) */
        if (can_transfer && tiled)
            addr = apklayer_gfx_shadow_get(gfx->gbm, fd_data.fd, fd_data.width, fd_data.height, fd_data.format,
                                           buf->stride[0], buf->offset[0], buf->modifier, false, &m->shadow);
        /* Try GBM when a LINEAR buffer cannot be mapped directly. Tiled buffers in an
         * ANGLE instance still use its GPU transfer path, as do they where GBM mapped none before. */
        if (!addr && (!gfx->angle || buf->modifier == DRM_FORMAT_MOD_LINEAR || !can_transfer) && !(tiled && can_transfer && gfx->tiled_unmappable)) {
            /* A tiled buffer (e.g. SurfaceFlinger's capture) needs its modifier on import before GBM can map it. */
            if (!buf->packed && buf->num_planes == 1 && buf->modifier != DRM_FORMAT_MOD_INVALID && buf->modifier != DRM_FORMAT_MOD_LINEAR) {
                struct gbm_import_fd_modifier_data md = { .width = fd_data.width, .height = fd_data.height, .format = fd_data.format, .num_fds = 1,
                    .fds = { fd_data.fd }, .strides = { (int)fd_data.stride }, .offsets = { (int)buf->offset[0] }, .modifier = buf->modifier };
                if ((m->bo = gbm_bo_import(gfx->gbm, GBM_BO_IMPORT_FD_MODIFIER, &md, GBM_BO_USE_RENDERING))) offset = 0;
            }
            /* A rendering buffer may refuse linear usage on import; try the usage it was allocated with too. */
            static const uint32_t import_usage[] = { GBM_BO_USE_LINEAR, GBM_BO_USE_RENDERING, GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT, 0 };
            for (size_t u = 0; u < sizeof import_usage / sizeof *import_usage && !m->bo; u++)
                m->bo = gbm_bo_import(gfx->gbm, GBM_BO_IMPORT_FD, &fd_data, import_usage[u]);
            if (!m->bo && getenv("APKLAYER_RUNTIME_DEBUG")) { char link[64] = "?", path[40]; snprintf(path, sizeof path, "/proc/self/fd/%d", fd_data.fd); ssize_t n = readlink(path, link, sizeof link - 1); if (n > 0) link[n] = 0; fprintf(stderr, "[gfx] gbm_bo_import fd %d (%s) %ux%u stride %u format 0x%x: %s\n", fd_data.fd, link, fd_data.width, fd_data.height, fd_data.stride, fd_data.format, strerror(errno)); }
            if (m->bo) {
                addr = gbm_bo_map(m->bo, 0, 0, fd_data.width, fd_data.height,
                                  write ? GBM_BO_TRANSFER_READ_WRITE : GBM_BO_TRANSFER_READ, &map_stride, &m->map_data);
                if (!addr && getenv("APKLAYER_RUNTIME_DEBUG")) fprintf(stderr, "[gfx] gbm_bo_map %ux%u: %s\n", fd_data.width, fd_data.height, strerror(errno));
                if (!addr) { gbm_bo_destroy(m->bo); m->bo = NULL; if (tiled && can_transfer) gfx->tiled_unmappable = true; }
            }
        }
        /* the first write lock of a tiled buffer GBM cannot map: one readback into its persistent copy */
        if (!addr && can_transfer && tiled && write)
            addr = apklayer_gfx_shadow_get(gfx->gbm, fd_data.fd, fd_data.width, fd_data.height, fd_data.format,
                                           buf->stride[0], buf->offset[0], buf->modifier, true, &m->shadow);
        if (m->shadow) {
            m->stage = addr;
            offset = 0;
            map_stride = buf->stride[0];
            if (write) set_upload(m, gfx, &fd_data, buf);
        }
        if (!addr && can_transfer && (m->stage = malloc((size_t)buf->stride[0] * fd_data.height))) {
            if (gfx->angle)
                log_angle_map_once(fd_data.width, fd_data.height, fd_data.format, buf->stride[0], buf->modifier);
            int r = apklayer_gfx_readback(gfx->gbm, fd_data.fd, fd_data.width, fd_data.height, fd_data.format, buf->stride[0], buf->offset[0],
                                          buf->modifier, m->stage, buf->stride[0]);
            if (r) { free(m->stage); m->stage = NULL; errno = -r; }
            else {
                addr = m->stage;
                offset = 0;
                map_stride = buf->stride[0];
                if (write) set_upload(m, gfx, &fd_data, buf);
            }
        }
        /* Android reads a locked buffer at its own stride: a map with another one (a driver's detiled staging copy) is read and written
         * through a copy at that stride */
        if (addr && map_stride && map_stride != buf->stride[plane]) {
            m->rows = fd_data.height;
            m->row_bytes = map_stride < buf->stride[plane] ? map_stride : buf->stride[plane];
            m->stage = malloc((size_t)buf->stride[plane] * m->rows);
            if (!m->stage) { gbm_bo_unmap(m->bo, m->map_data); gbm_bo_destroy(m->bo); free(m); errno = ENOMEM; return NULL; }
            for (uint32_t y = 0; y < m->rows; y++) memcpy((char *)m->stage + (size_t)y * buf->stride[plane], addr + offset + (size_t)y * map_stride, m->row_bytes);
            m->mapped = addr + offset;
            m->map_stride = map_stride;
            m->stage_stride = buf->stride[plane];
            m->write = write;
            addr = m->stage;
            offset = 0;
        }
    }
    if (!addr) { free(m); return NULL; }
    *stride = buf->stride[plane];
    *mapping = m;
    return addr + offset;
}

/* The mapper describes these planes as consecutive regions of one CPU view. When their
 * boundaries are page-aligned, map the original buffers at those offsets in a reserved
 * address range. MAP_FIXED only replaces pages in this mapping, which we own. */
static void *map_separate_linear_planes(const struct apklayer_gfx_buffer *buf, size_t size, bool write,
                                         struct apklayer_gfx_mapping *m)
{
    if (buf->modifier != DRM_FORMAT_MOD_LINEAR) return NULL;
    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0) return NULL;
    for (int p = 0; p < buf->num_planes; p++) {
        if (buf->offset[p] || m->stage_offset[p] % (size_t)page_size ||
            !dma_buf_covers(buf->fd[p], m->plane_size[p])) return NULL;
    }
    uint8_t *base = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) return NULL;
    int prot = PROT_READ | (write ? PROT_WRITE : 0);
    uint64_t access = write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ;
    int started = 0;
    for (int p = 0; p < buf->num_planes; p++) {
        if (mmap(base + m->stage_offset[p], m->plane_size[p], prot, MAP_SHARED | MAP_FIXED,
                 buf->fd[p], 0) == MAP_FAILED ||
            dma_buf_sync(buf->fd[p], DMA_BUF_SYNC_START | access) < 0) {
            int error = errno;
            while (started) dma_buf_sync(buf->fd[--started], DMA_BUF_SYNC_END | access);
            munmap(base, size);
            errno = error;
            return NULL;
        }
        m->dma_fds[started++] = buf->fd[p];
    }
    m->num_dma_fds = started;
    m->dma_access = access;
    m->blob = base;
    m->blob_len = size;
    return base;
}

/* Android's mapper lock API exposes one base pointer. Use the original DMA-BUFs
 * when their layout can provide it directly, and stage incompatible layouts. */
void *apklayer_gfx_map_linear(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *buf, bool write,
                             uint32_t *stride, struct apklayer_gfx_mapping **mapping)
{
    // Android's mapper returns one pointer. A native linear YUV allocation can
    // use several fds for planes in the same DMA-BUF, with offsets from that pointer.
    if (!buf->packed && buf->num_planes > 1 && buf->modifier == DRM_FORMAT_MOD_LINEAR) {
        const struct pack_spec *sp = find_pack(buf->fourcc);
        struct stat first;
        if (!sp || buf->num_planes != sp->planes) {
            errno = ENOTSUP;
            return NULL;
        }
        if (fstat(buf->fd[0], &first) < 0) return NULL;
        size_t length = 0;
        for (int p = 0; p < sp->planes; p++) {
            struct stat plane;
            uint64_t rows = ((uint64_t)buf->alloc_height * sp->plane[p].num + sp->plane[p].den - 1) / sp->plane[p].den;
            uint64_t bytes = rows * buf->stride[p];
            if (fstat(buf->fd[p], &plane) < 0) return NULL;
            if (plane.st_dev != first.st_dev || plane.st_ino != first.st_ino) {
                errno = ENOTSUP;
                return NULL;
            }
            if (!bytes || bytes > SIZE_MAX - buf->offset[p]) { errno = EINVAL; return NULL; }
            size_t end = buf->offset[p] + (size_t)bytes;
            if (end > length) length = end;
        }
        struct apklayer_gfx_mapping *m = calloc(1, sizeof *m);
        if (!m) return NULL;
        void *base = map_linear_dma_buf(buf->fd[0], length, write, m);
        if (!base) { free(m); return NULL; }
        *stride = buf->stride[0];
        *mapping = m;
        return base;
    }
    if (buf->packed != 2) return apklayer_gfx_map(gfx, buf, 0, write, stride, mapping);
    const struct pack_spec *sp = find_pack(buf->fourcc);
    if (!sp || buf->num_planes != sp->planes) { errno = ENOTSUP; return NULL; }
    struct apklayer_gfx_mapping *m = calloc(1, sizeof *m);
    if (!m) return NULL;
    size_t size = 0;
    for (int p = 0; p < buf->num_planes; p++) {
        uint64_t rows = (uint64_t)buf->height * sp->plane[p].num / sp->plane[p].den;
        uint64_t bytes = (uint64_t)buf->stride[p] * rows;
        if (!bytes || bytes > SIZE_MAX - size) { free(m); errno = EINVAL; return NULL; }
        m->stage_offset[p] = size;
        m->plane_size[p] = (size_t)bytes;
        size += m->plane_size[p];
    }
    void *base = map_separate_linear_planes(buf, size, write, m);
    if (base) {
        *stride = buf->stride[0];
        *mapping = m;
        return base;
    }
    m->stage = malloc(size);
    if (!m->stage) { free(m); return NULL; }
    m->planes = buf->num_planes;
    for (int p = 0; p < m->planes; p++) {
        uint32_t mapped_stride;
        m->plane_addr[p] = apklayer_gfx_map(gfx, buf, p, write, &mapped_stride, &m->plane_map[p]);
        if (!m->plane_addr[p] || mapped_stride != buf->stride[p]) { apklayer_gfx_unmap(m); errno = EIO; return NULL; }
        memcpy((char *)m->stage + m->stage_offset[p], m->plane_addr[p], m->plane_size[p]);
    }
    m->write = write;
    *stride = buf->stride[0];
    *mapping = m;
    return m->stage;
}

void apklayer_gfx_mapping_rows(struct apklayer_gfx_mapping *m, uint32_t top, uint32_t bottom)
{
    if (!m) return;
    m->row_top = bottom > top ? top : 0;
    m->row_bottom = bottom > top ? bottom : 0;
}

/* A plain mmap of the buffer (no copy, GBM map or GPU transfer behind it) stays valid between locks: the mapper keeps it per buffer
 * instead of an mmap, page faults and an munmap (a TLB shootdown on every CPU) per lock. */
int apklayer_gfx_mapping_suspend(struct apklayer_gfx_mapping *m)
{
    if (!m || m->suspended || !m->blob || m->stage || m->bo || m->shadow || m->upload_gbm || m->mapped || m->planes) return 0;
    for (int p = 0; p < m->num_dma_fds; p++)
        if (dma_buf_sync(m->dma_fds[p], DMA_BUF_SYNC_END | m->dma_access) < 0)
            fprintf(stderr, "apklayer-gfx: finishing a linear DMA-BUF CPU access failed: %s\n", strerror(errno));
    m->suspended = true;
    m->row_top = m->row_bottom = 0;
    return 1;
}

int apklayer_gfx_mapping_resume(struct apklayer_gfx_mapping *m)
{
    if (!m || !m->suspended) return -EINVAL;
    for (int p = 0; p < m->num_dma_fds; p++)
        if (dma_buf_sync(m->dma_fds[p], DMA_BUF_SYNC_START | m->dma_access) < 0) {
            int error = errno;
            while (p--) dma_buf_sync(m->dma_fds[p], DMA_BUF_SYNC_END | m->dma_access);
            return -error;
        }
    m->suspended = false;
    return 0;
}

void apklayer_gfx_unmap(struct apklayer_gfx_mapping *m)
{
    if (!m) return;
    if (m->mapped && m->write) {  /* CPU writes go back through the driver's map: the rows written (apklayer_gfx_mapping_rows) */
        uint32_t y = m->row_bottom ? m->row_top : 0, end = m->row_bottom && m->row_bottom < m->rows ? m->row_bottom : m->rows;
        for (; y < end; y++)
            memcpy((char *)m->mapped + (size_t)y * m->map_stride, (char *)m->stage + (size_t)y * m->stage_stride, m->row_bytes);
    }
    int upload = 0;
    if (m->upload_gbm) {  /* the rows written; all of them without a region (upload_rows clamps) */
        uint32_t rows = m->row_bottom ? m->row_bottom - m->row_top : m->upload_h;
        upload = apklayer_gfx_upload_rows(m->upload_gbm, m->upload_fd, m->upload_w, m->upload_h, m->upload_fourcc, m->upload_stride, m->upload_offset,
                                          m->upload_modifier, m->stage, m->upload_stride, m->row_bottom ? m->row_top : 0, rows);
        if (upload) fprintf(stderr, "apklayer-gfx: writing a %ux%u tiled buffer through the GPU failed: %s\n", m->upload_w, m->upload_h, strerror(-upload));
    }
    if (m->shadow) {  /* the copy stays for the next lock */
        apklayer_gfx_shadow_put(m->shadow, upload != 0);
        m->stage = NULL;
    }
    if (m->stage) {
        for (int p = 0; p < m->planes; p++) {
            if (m->write) memcpy(m->plane_addr[p], (char *)m->stage + m->stage_offset[p], m->plane_size[p]);
            apklayer_gfx_unmap(m->plane_map[p]);
        }
        free(m->stage);
    }
    for (int p = 0; !m->suspended && p < m->num_dma_fds; p++)
        if (dma_buf_sync(m->dma_fds[p], DMA_BUF_SYNC_END | m->dma_access) < 0)
            fprintf(stderr, "apklayer-gfx: finishing a linear DMA-BUF CPU access failed: %s\n", strerror(errno));
    if (m->blob) munmap(m->blob, m->blob_len);
    if (m->bo) { gbm_bo_unmap(m->bo, m->map_data); gbm_bo_destroy(m->bo); }
    free(m);
}
