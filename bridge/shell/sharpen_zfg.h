/* Frame generation by ZeroFG (apklayer patch; the engine is vendored in zerofg/, Apache-2.0, docs/THIRD_PARTY.md): sharpen.c's framegen hands it the two
 * pictures and the output slot as dmabufs; it runs on a Vulkan device of its own (libvulkan loaded at run time) beside the GLES context and returns a sync
 * fd for the output. sharpen.c falls back to its own motion pass (sharpen_flow.c) where this declines. */
#ifndef APKLAYER_SHARPEN_ZFG_H
#define APKLAYER_SHARPEN_ZFG_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct zfg;
struct zfg_buf { int fd; uint32_t fourcc; int w, h; uint32_t stride, offset; uint64_t modifier; };

/* The engine APKLAYER_FRAMEGEN_ENGINE names: zero (ZeroFG's quality engine), reallyzero (its economy engine), apklayer (ours: no ZeroFG); unset: zero on
 * reallyzero on any GPU (the economy engine beats zero on 5 of 6 1080p60 game recordings and costs less, CHANGELOG 2026-12-09; it is also the one a weak
 * integrated GPU wants). Returns NULL for ours. The device (one that takes the probe buffer, one of the app's) and the engine for w x h pictures of fourcc
 * are made on a thread (the Vulkan instance, the device, the working memory and the pipelines: ~40 ms on an Adreno 732, ~300 ms before the driver has the
 * shaders in its cache): zfg_ready tells. */
struct zfg *zfg_start(const struct zfg_buf *probe, int w, int h, uint32_t fourcc);
/* 1: the engine is ready for w x h of fourcc; 0: not yet (another size is made on the thread too; wait: done here before it returns); -1: no engine
 * (zfg_close it); -2: it failed for now (out of memory, the device lost, a size that cannot be made): zfg_close it, a later zfg_start may work. The other calls here may be made at any time, zfg_draw only after a 1. */
int zfg_ready(struct zfg *z, int w, int h, uint32_t fourcc, int wait);
/* waits until the device is there (its engine may still be in the making): 1 a dedicated GPU, 0 not, -1 no device */
int zfg_device(struct zfg *z);
/* never waits long: an engine whose GPU work hangs is freed by a thread when that ends (zfg_closing: how many are) */
void zfg_close(struct zfg *z);
int zfg_closing(void);
/* a dmabuf is gone (a forgotten app buffer, a freed output slot): its images are dropped (by the fd's inode) */
void zfg_forget(struct zfg *z, int fd);
/* the picture at t (strictly between 0 and 1) between a and b (sequence: increasing frame numbers, 0 unknown) into out, scaled to its size; wait_fd (-1 none,
 * consumed): the GL work that wrote a or b. *fence: a sync fd that signals when out is written (-1: already done). 0, or -1 (nothing recorded). */
/* amt > 0: sharpened on the way (FS_ZCAS's CAS at that weight, in ZeroFG's own command buffer), only for an out that zfg_sharpens takes. */
/* how long (s) the next frame context has been on the GPU (zfg_draw would wait for it on the CPU); 0: it is free. Also over 1 when an older one hangs */
double zfg_busy(struct zfg *z);
/* 1: zfg_draw can write out from a compute shader (storage usage with its modifier), so it can sharpen */
int zfg_sharpens(struct zfg *z, const struct zfg_buf *out);
/* 1: a buffer of this format and modifier, of the pictures' own size, is written by ZeroFG itself (unsharpened): no copy from its own picture */
int zfg_writes(struct zfg *z, uint32_t fourcc, uint64_t modifier);
int zfg_draw(struct zfg *z, const struct zfg_buf *a, const struct zfg_buf *b, uint64_t seqa, uint64_t seqb, float t, const struct zfg_buf *out, float amt, int wait_fd, int *fence);
/* the working memory (the engine's images and buffers, its picture) goes back; zfg_ready makes it again (on its thread). The device and its shaders stay */
void zfg_release(struct zfg *z);
/* the GPU time of a recent picture in us (timestamps), then forgotten; -1 none */
double zfg_gpu_us(struct zfg *z);
const char *zfg_name(struct zfg *z);

#ifdef __cplusplus
}
#endif
#endif
