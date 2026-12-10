/* apklayer graphics HAL, host side (docs/ARCHITECTURE.md "Android side and host side").
 * Plain C: the Android-side HAL services (aosp/hals/graphics) call this to get GPU buffers from the host. Buffers are dmabufs;
 * the format is a DRM fourcc (Android's formats are translated on the Android side). Vendor-neutral: libgbm on a render node
 * (Mesa, NVIDIA via nvidia-drm, AMD, Intel...). One context per instance (PLAN archive P9): nothing here is global. */
#ifndef APKLAYER_GRAPHICS_H
#define APKLAYER_GRAPHICS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum apklayer_gfx_usage {
    APKLAYER_GFX_SAMPLE = 1 << 0,     /* sampled by the GPU (textures, composition) */
    APKLAYER_GFX_RENDER = 1 << 1,     /* rendered to by the GPU (framebuffer) */
    APKLAYER_GFX_CPU_READ = 1 << 2,   /* mapped for reading: forces a linear layout */
    APKLAYER_GFX_CPU_WRITE = 1 << 3,  /* mapped for writing (software decoders, camera): forces a linear layout */
    APKLAYER_GFX_SCANOUT = 1 << 4,    /* may go to the compositor's overlay/scanout plane */
};

#define APKLAYER_GFX_MAX_PLANES 4

struct apklayer_gfx_buffer {
    uint32_t width, height;
    uint32_t fourcc;                              /* DRM_FORMAT_* */
    uint64_t modifier;                            /* DRM_FORMAT_MOD_*, DRM_FORMAT_MOD_INVALID if the driver did not say */
    int num_planes;
    int fd[APKLAYER_GFX_MAX_PLANES];              /* dmabuf per plane (the same fd may repeat); owned by the caller, close() them */
    /* 0: native driver layout; 1: legacy single packed resource; 2: separate
     * R/RG plane resources, with a staged contiguous CPU view for mapper lock;
     * 3: YUV planes in plain shared memory (apklayer_gfx_alloc_memory). */
    int packed;
    uint32_t alloc_fourcc, alloc_width, alloc_height; /* the underlying allocation (for a packed buffer: R8/R16 and the total rows) */
    uint32_t stride[APKLAYER_GFX_MAX_PLANES];     /* bytes */
    uint32_t offset[APKLAYER_GFX_MAX_PLANES];     /* bytes into the plane's dmabuf */
};

struct apklayer_gfx;

/* Opens the render node (NULL: $APKLAYER_RENDER_NODE, else the first /dev/dri/renderD* that opens). NULL on failure (errno). */
struct apklayer_gfx *apklayer_gfx_open(const char *render_node);
void apklayer_gfx_close(struct apklayer_gfx *gfx);

/* The driver's GBM device: the native display for EGL_PLATFORM_GBM_KHR, so rendering and allocation use the same GPU. */
struct gbm_device *apklayer_gfx_gbm_device(struct apklayer_gfx *gfx);

/* The explicit modifier an EGL window surface of fourcc, width x height, is drawn with (the Android-side libEGL's gbm_surface, EglWindow.cpp: its
 * buffers go to SurfaceFlinger, the shell and the compositor as they are, EglAttach.cpp). Without one Mesa makes them implicit: radeonsi's tiled
 * layout exported as DRM_FORMAT_MOD_INVALID, iris LINEAR on Arc, Meteor Lake and later (no tiling uapi there). AMD and Intel only, not under ANGLE,
 * not for another GPU than the compositor's, not with APKLAYER_GFX_LINEAR set or APKLAYER_GFX_WINDOW_MODIFIERS=0: the tiled modifiers of a scanout
 * GPU-render buffer (modifiers.c), narrowed to the one GBM picks for a buffer of this size (a gbm_surface allocates at the first draw, where a
 * failure could not fall back), one-plane unless APKLAYER_GFX_DCC allows metadata planes. The count (0: none, the caller keeps a plain gbm_surface), at most max. */
int apklayer_gfx_window_modifiers(struct apklayer_gfx *gfx, uint32_t width, uint32_t height, uint32_t fourcc, uint64_t *out, int max);

/* Can buffers of this format be allocated for these usages on this device? */
bool apklayer_gfx_supports(struct apklayer_gfx *gfx, uint32_t fourcc, uint32_t usage);

/* Allocates a buffer. Returns 0 or -errno (-ENOTSUP: format/usage not available, the caller falls back or fails explicitly). */
int apklayer_gfx_alloc(struct apklayer_gfx *gfx, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t usage,
                       struct apklayer_gfx_buffer *out);

/* Plain CPU memory shared by fd (Android's BLOB buffers: JPEG, raw sensor data); not GPU-importable. fourcc is 0. */
int apklayer_gfx_alloc_blob(struct apklayer_gfx *gfx, uint64_t size, struct apklayer_gfx_buffer *out);

/* A YUV format (NV12, NV21, NV16, YUV420, YVU420, P010) in plain shared memory, planes contiguous, for buffers only the CPU uses: every
 * mapping, in any process, is the same memory. Not GPU-importable. -ENOTSUP for other formats. */
int apklayer_gfx_alloc_memory(struct apklayer_gfx *gfx, uint32_t width, uint32_t height, uint32_t fourcc, struct apklayer_gfx_buffer *out);

void apklayer_gfx_buffer_close(struct apklayer_gfx_buffer *buf); /* closes its fds */

/* CPU access to a plane of a DMA-BUF. Try a synchronized mmap for a linear single-plane buffer,
 * then import and map through GBM when the exporter cannot provide that view. Legacy packed resources map one region; separate-plane fallback resources map
 * each R/RG plane independently. Native multi-plane GBM mapping remains unsupported (-ENOTSUP). */
struct apklayer_gfx_mapping;
void *apklayer_gfx_map(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *buf, int plane, bool write,
                       uint32_t *stride, struct apklayer_gfx_mapping **mapping);
/* Whole-buffer CPU view for Android's one-base-pointer mapper lock API. */
void *apklayer_gfx_map_linear(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *buf, bool write,
                             uint32_t *stride, struct apklayer_gfx_mapping **mapping);
/* apklayer_gfx_map_linear for a buffer only this process's CPU writes (a CPU-drawn window: the mapper's lock of a buffer whose usage writes
 * often and renders nothing on the GPU). A LINEAR RGB buffer is then read and written through a cached copy that a write map's unmap writes back
 * (its rows, apklayer_gfx_mapping_rows): the driver's mmap of the buffer can be uncached (NVIDIA: 30 MB/s reads), and Surface::lock reads the whole
 * previous frame but its dirty rect. A copy is made at a write map; other buffers and a map with no copy go to apklayer_gfx_map_linear. */
void *apklayer_gfx_map_cpu_drawn(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *buf, bool write,
                                 uint32_t *stride, struct apklayer_gfx_mapping **mapping);
void apklayer_gfx_unmap(struct apklayer_gfx_mapping *mapping);
/* The rows [top, bottom) the CPU writes during this map (the mapper lock's access region): a mapping whose pixels go to the buffer through a
 * copy at the unmap (a tiled buffer's GPU upload, a driver map at another stride) copies only those rows. Call before writing; bottom <= top:
 * the whole buffer (the default). */
void apklayer_gfx_mapping_rows(struct apklayer_gfx_mapping *mapping, uint32_t top, uint32_t bottom);
/* Ends the CPU access of a mapping that is a plain mmap of the buffer (DMA_BUF_IOCTL_SYNC end) and keeps it mapped: 1. 0: not such a
 * mapping (nothing done; unmap it). A kept mapping is used again with apklayer_gfx_mapping_resume and freed with apklayer_gfx_unmap. */
int apklayer_gfx_mapping_suspend(struct apklayer_gfx_mapping *mapping);
/* Starts the CPU access of a suspended mapping again (DMA_BUF_IOCTL_SYNC start, the access it was made with): 0 or -errno (then unmap it). */
int apklayer_gfx_mapping_resume(struct apklayer_gfx_mapping *mapping);

/* One plane of a dmabuf for apklayer_gfx_blit (the fd stays the caller's). */
struct apklayer_gfx_blit_image {
    int fd;
    uint32_t width, height, fourcc, stride, offset;
    uint64_t modifier;
};
struct gbm_device;
/* GPU copy of src over the whole of dst (scaled if the sizes differ), opaque (alpha 1), after the sync_file fences src_fence and dst_fence
 * (-1: none; not closed) on the GPU (blit.c). *done: a sync_file that signals when the copy is done (the caller's), -1 when it is done
 * already. 0, or -errno: -ENOTSUP the GPU cannot read src or write dst, -ENOSYS/-ENODEV no EGL. */
int apklayer_gfx_blit(struct gbm_device *gbm, const struct apklayer_gfx_blit_image *src, int src_fence,
                      const struct apklayer_gfx_blit_image *dst, int dst_fence, int *done);
/* Which part of src goes where in dst (a SurfaceFlinger layer's sourceCrop and displayFrame). */
struct apklayer_gfx_blit_rect {
    float crop[4];     /* left, top, right, bottom in src pixels (fractions kept); inside src */
    int32_t frame[4];  /* left, top, right, bottom in dst pixels; inside dst. The rest of dst is cleared to (0,0,0,0) */
    bool alpha;        /* write src's alpha (a premultiplied layer); false: alpha 1 (opaque) */
};
/* apklayer_gfx_blit of rect->crop of src into rect->frame of dst: bilinear when it scales or the crop is fractional, else nearest
 * (pixel for pixel). rect NULL: the whole of src over the whole of dst, opaque (apklayer_gfx_blit). Same fences and results. */
int apklayer_gfx_blit_region(struct gbm_device *gbm, const struct apklayer_gfx_blit_image *src, int src_fence,
                             const struct apklayer_gfx_blit_rect *rect, const struct apklayer_gfx_blit_image *dst, int dst_fence, int *done);
/* Whether apklayer_gfx_blit can read src (it imports it now and keeps the import). */
bool apklayer_gfx_blit_can_read(struct gbm_device *gbm, const struct apklayer_gfx_blit_image *src);
/* A buffer with every plane: modifiers with metadata planes (AMD DCC, Intel CCS) do not import as plane 0 alone. image names plane 0, the size,
 * format and modifier; planes 1.. in the arrays (fd[0], stride[0], offset[0] are image's). Newer than the calls above: the composer looks for the
 * two below as weak symbols and keeps the one-plane calls where the host library has none. */
struct apklayer_gfx_blit_planes {
    struct apklayer_gfx_blit_image image;
    int num_planes;                               /* 1..APKLAYER_GFX_MAX_PLANES */
    int fd[APKLAYER_GFX_MAX_PLANES];              /* the caller's; may repeat the same dmabuf */
    uint32_t stride[APKLAYER_GFX_MAX_PLANES], offset[APKLAYER_GFX_MAX_PLANES];
};
/* apklayer_gfx_blit_region and apklayer_gfx_blit_can_read of buffers with any number of planes */
int apklayer_gfx_blit_planes_region(struct gbm_device *gbm, const struct apklayer_gfx_blit_planes *src, int src_fence,
                                    const struct apklayer_gfx_blit_rect *rect, const struct apklayer_gfx_blit_planes *dst, int dst_fence, int *done);
bool apklayer_gfx_blit_planes_can_read(struct gbm_device *gbm, const struct apklayer_gfx_blit_planes *src);
/* The allocation behind fd is going away: drop its imports. */
void apklayer_gfx_blit_forget(int fd);

#ifdef __cplusplus
}
#endif
#endif
