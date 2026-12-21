/* apklayer graphics HAL, host side: the GPU copy of a buffer the CPU cannot map (readback.c). */
#pragma once
#include <stdbool.h>
#include <gbm.h>
#include <stdint.h>
#include <sys/types.h>

/* Release the transfer context and its imports before destroying its GBM device. */
void apklayer_gfx_transfer_close(struct gbm_device *gbm);

/* Copies the single-plane dmabuf fd (width x height, fourcc, stride, offset, modifier) into dst at dst_stride. 0 or -errno. */
int apklayer_gfx_readback(struct gbm_device *gbm, int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride,
                          uint32_t offset, uint64_t modifier, void *dst, uint32_t dst_stride);
/* The other way: src (at src_stride) into the dmabuf, through the GPU. 0 or -errno. */
int apklayer_gfx_upload(struct gbm_device *gbm, int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride,
                        uint32_t offset, uint64_t modifier, const void *src, uint32_t src_stride);
/* Only the rows [top, top + rows) of src (src is the whole buffer's copy) into the dmabuf; rows outside the buffer: all of it. */
int apklayer_gfx_upload_rows(struct gbm_device *gbm, int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride,
                             uint32_t offset, uint64_t modifier, const void *src, uint32_t src_stride, uint32_t top, uint32_t rows);
/* Whether readback/upload move this format (8-bit RGB layouts and RGB565, through RGBA8 without loss). */
bool apklayer_gfx_transfer_supported(uint32_t fourcc);
/* Whether the GPU cannot use a LINEAR buffer of fourcc as GL_TEXTURE_2D, which SurfaceFlinger binds: external-only (NVIDIA) or not listed. */
bool apklayer_gfx_linear_external_only(struct gbm_device *gbm, uint32_t fourcc);
/* The EGL display's modifiers for fourcc and their external-only flags: the count (0 when none are listed), at most max. */
int apklayer_gfx_egl_modifiers(struct gbm_device *gbm, uint32_t fourcc, uint64_t *mods, unsigned *ext, int max);
/* The modifiers a shared (gralloc) buffer of fourcc may use where the GPU's default would not import everywhere: NVIDIA's compressed
 * block-linear kinds, which its Vulkan driver does not list (an AHardwareBuffer that ANGLE imports through Vulkan). The count, 0 when
 * GBM's own choice is fine (no NVIDIA block-linear modifiers listed); at most max (modifiers.c). */
int apklayer_gfx_shared_modifiers(struct gbm_device *gbm, uint32_t fourcc, uint64_t *mods, int max);
/* Mesa: the explicit tiled modifiers EGL imports for fourcc (single-plane, or also with metadata planes: apklayer_gfx_metadata_planes), for a GPU-render buffer; with scanout only those the compositor
 * lists too (APKLAYER_COMPOSITOR_MODIFIERS). The count, 0 when none (the buffer stays LINEAR); at most max (modifiers.c). */
int apklayer_gfx_tiled_modifiers(struct gbm_device *gbm, uint32_t fourcc, bool scanout, uint64_t *mods, int max);
/* The modifiers (sampled, colour attachment) every host Vulkan device of the gbm device's GPU lists for fourcc, and their plane counts (planes may be
 * NULL); -1 when unknown (no Vulkan loader or no device of that GPU: the caller keeps its list); 0 for a format the check does not map; at most max
 * (vkmodifiers.c). */
int apklayer_gfx_vk_modifiers(struct gbm_device *gbm, uint32_t fourcc, uint64_t *mods, int *planes, int max);
/* Whether GPU-render buffers may take tiled modifiers with metadata planes (AMD DCC, Intel CCS): APKLAYER_GFX_DCC (modifiers.c). */
bool apklayer_gfx_metadata_planes(struct gbm_device *gbm);
/* shadow.c: the persistent CPU copy of a tiled buffer this process draws with the CPU, at stride (height rows). A copy made before (or,
 * with create, made now from one readback); NULL when there is none (APKLAYER_GFX_SHADOW=0, no room, the readback failed). token for
 * apklayer_gfx_shadow_put, which ends this use; stale: the copy's pixels did not reach the buffer, drop it. */
void *apklayer_gfx_shadow_get(struct gbm_device *gbm, int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride,
                              uint32_t offset, uint64_t modifier, bool create, void **token);
void apklayer_gfx_shadow_put(void *token, bool stale);
/* The same for a LINEAR buffer (apklayer_gfx_map_cpu_drawn): made from the buffer's own mmap, which it keeps; NULL as above (also when the
 * mmap fails). An unmap of a write map then calls apklayer_gfx_shadow_flush: rows [top, bottom) of the copy into the buffer (bottom <= top:
 * all); 0 or -errno. No-op (0) for a tiled buffer's copy. */
void *apklayer_gfx_shadow_linear(int fd, uint32_t width, uint32_t height, uint32_t fourcc, uint32_t stride, uint32_t offset, bool create,
                                 void **token);
int apklayer_gfx_shadow_flush(void *token, uint32_t top, uint32_t bottom);
/* map.c: DMA_BUF_IOCTL_SYNC start (end false) or end of a CPU read (write false) or read+write access to the dma-buf; 0 or -1 (errno). */
int apklayer_gfx_dmabuf_access(int fd, bool write, bool end);

/* memcpy from a possibly uncached mapping (streaming loads on x86_64) */
void apklayer_gfx_copy_from_mapping(uint8_t *dst, const uint8_t *src, size_t n);
/* Whether the allocation (dma-buf inode) has a copy: readback.c then keeps its import however large. */
bool apklayer_gfx_shadow_owns(dev_t dev, ino_t ino);
/* Drops the copies not in use (the device is closing). */
void apklayer_gfx_shadow_close(void);
