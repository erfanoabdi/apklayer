/* apklayer graphics HAL, host side: CPU access to the buffers (apklayer_gfx_map*, see include/apklayer/graphics.h); split from graphics.c. */
#define _GNU_SOURCE
#include "gfx_private.h"
#include "readback.h"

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

/* CPU access to a whole dma-buf starts (end false) or ends (end true), for reading or also writing (shadow.c's copies of LINEAR buffers) */
int apklayer_gfx_dmabuf_access(int fd, bool write, bool end)
{
    return dma_buf_sync(fd, (end ? DMA_BUF_SYNC_END : DMA_BUF_SYNC_START) | (write ? DMA_BUF_SYNC_RW : DMA_BUF_SYNC_READ));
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
    /* a tiled modifier with metadata planes (AMD DCC, Intel CCS): plane 0 is the picture, read and written through GBM's map of an import of
     * every plane (the driver decompresses into its staging copy); never as plane 0 alone, which would read the compressed bytes */
    const bool metadata = !buf->packed && buf->num_planes > 1 && buf->modifier != DRM_FORMAT_MOD_LINEAR && buf->modifier != DRM_FORMAT_MOD_INVALID;
    if (metadata && plane != 0) { errno = ENOTSUP; return NULL; }
    if (!buf->packed && buf->num_planes > 1 && !metadata) {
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
            /* a discrete GPU's mmap is uncached: a software encoder reading it byte by byte took 0.5 s a 640x360 frame. A read lock gets a copy. */
            if (!write && (m->stage = malloc((size_t)bytes))) {
                apklayer_gfx_copy_from_mapping(m->stage, addr + offset, (size_t)bytes);
                addr = m->stage;
                offset = 0;
            }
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
            if (!buf->packed && (buf->num_planes == 1 || metadata) && buf->modifier != DRM_FORMAT_MOD_INVALID && buf->modifier != DRM_FORMAT_MOD_LINEAR) {
                struct gbm_import_fd_modifier_data md = { .width = fd_data.width, .height = fd_data.height, .format = fd_data.format,
                    .num_fds = (unsigned)buf->num_planes, .modifier = buf->modifier };
                for (int p = 0; p < buf->num_planes; p++) md.fds[p] = buf->fd[p], md.strides[p] = (int)buf->stride[p], md.offsets[p] = (int)buf->offset[p];
                if ((m->bo = gbm_bo_import(gfx->gbm, GBM_BO_IMPORT_FD_MODIFIER, &md, GBM_BO_USE_RENDERING))) offset = 0;
            }
            /* A rendering buffer may refuse linear usage on import; try the usage it was allocated with too (not plane 0 of a buffer with metadata planes). */
            static const uint32_t import_usage[] = { GBM_BO_USE_LINEAR, GBM_BO_USE_RENDERING, GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT, 0 };
            for (size_t u = 0; !metadata && u < sizeof import_usage / sizeof *import_usage && !m->bo; u++)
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

void *apklayer_gfx_map_cpu_drawn(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *buf, bool write,
                                 uint32_t *stride, struct apklayer_gfx_mapping **mapping)
{
    if (buf->fourcc != 0 && !buf->packed && buf->num_planes == 1 && buf->modifier == DRM_FORMAT_MOD_LINEAR && !gfx->shadowed
        && apklayer_gfx_transfer_supported(buf->fourcc)) {
        struct apklayer_gfx_mapping *m = calloc(1, sizeof *m);
        void *addr = m ? apklayer_gfx_shadow_linear(buf->fd[0], buf->width, buf->alloc_height, buf->fourcc, buf->stride[0], buf->offset[0],
                                                    write, &m->shadow) : NULL;
        if (addr) {
            m->stage = addr;  /* the copy: apklayer_gfx_unmap writes the locked rows back (a write map) and keeps it */
            m->write = write;
            *stride = buf->stride[0];
            *mapping = m;
            return addr;
        }
        free(m);
    }
    return apklayer_gfx_map_linear(gfx, buf, write, stride, mapping);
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
    if (m->shadow && m->write && !m->upload_gbm)  /* a LINEAR buffer's copy (apklayer_gfx_map_cpu_drawn): the rows written, through its mmap */
        upload = apklayer_gfx_shadow_flush(m->shadow, m->row_bottom ? m->row_top : 0, m->row_bottom);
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
