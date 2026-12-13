/* The GPU copy of buffers the CPU cannot map (bridge/hals/graphics/readback.c, NVIDIA's path for tiled buffers), on this machine's GPU:
 * for each format it moves (RGBA/BGRA/RGBX/BGRX 8888, RGB888, RGB565), a pattern written into a tiled and a LINEAR buffer through the GPU
 * (apklayer_gfx_upload) reads back identical (apklayer_gfx_readback); where the driver maps the LINEAR buffer, its bytes are the
 * pattern's too, so the CPU conversion matches the format's real layout (a swizzle both ways wrong would still round-trip).
 * Then the HAL's own path for a software-rendered window (apklayer_gfx_alloc with the composer's usage, a CPU map written, unmapped, mapped
 * again and read): on a GPU that samples LINEAR only externally (NVIDIA) that buffer is tiled and both maps go through the GPU.
 * Also exercise SurfaceFlinger's CPU-readable render target. Usage: readback-test [render node]. */
#include "../../bridge/hals/graphics/readback.h"
#include "apklayer/graphics.h"

#include <drm_fourcc.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <gbm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

static const struct { uint32_t fourcc; unsigned bpp; int x_byte; const char *name; } formats[] = {
    { DRM_FORMAT_ABGR8888, 4, -1, "ABGR8888 (RGBA_8888)" }, { DRM_FORMAT_XBGR8888, 4, 3, "XBGR8888 (RGBX_8888)" },
    { DRM_FORMAT_ARGB8888, 4, -1, "ARGB8888 (BGRA_8888)" }, { DRM_FORMAT_XRGB8888, 4, 3, "XRGB8888" },
    { DRM_FORMAT_BGR888, 3, -1, "BGR888 (RGB_888)" }, { DRM_FORMAT_RGB565, 2, -1, "RGB565 (RGB_565)" },
};

static int same(const uint8_t *a, uint32_t a_stride, const uint8_t *b, uint32_t b_stride, uint32_t w, uint32_t h, unsigned bpp, int x_byte)
{
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w * bpp; x++) {
            if (x_byte >= 0 && (int)(x % bpp) == x_byte) continue;  /* the X byte is undefined */
            if (a[(size_t)y * a_stride + x] != b[(size_t)y * b_stride + x]) {
                fprintf(stderr, "    differs at pixel %u,%u byte %u: 0x%02x vs 0x%02x\n", x / bpp, y, x % bpp, a[(size_t)y * a_stride + x], b[(size_t)y * b_stride + x]);
                return 0;
            }
        }
    return 1;
}

/* A buffer's rows to or from the CPU (tight rows of w * 4 bytes): the GPU transfer for one plane; the HAL's own map for a tiled modifier with
 * metadata planes (AMD DCC, Intel CCS: APKLAYER_GFX_DCC), which no one-plane import reads right */
static int transfer(struct apklayer_gfx *gfx, const struct apklayer_gfx_buffer *b, uint32_t fourcc, uint8_t *rows, bool write)
{
    struct gbm_device *gbm = apklayer_gfx_gbm_device(gfx);
    if (b->num_planes == 1)
        return write ? apklayer_gfx_upload(gbm, b->fd[0], b->width, b->height, fourcc, b->stride[0], b->offset[0], b->modifier, rows, b->width * 4)
                     : apklayer_gfx_readback(gbm, b->fd[0], b->width, b->height, fourcc, b->stride[0], b->offset[0], b->modifier, rows, b->width * 4);
    uint32_t stride = 0;
    struct apklayer_gfx_mapping *m = NULL;
    uint8_t *p = apklayer_gfx_map(gfx, b, 0, write, &stride, &m);
    if (!p) return -errno;
    for (uint32_t y = 0; y < b->height; y++)
        if (write) memcpy(p + (size_t)y * stride, rows + (size_t)y * b->width * 4, (size_t)b->width * 4);
        else memcpy(rows + (size_t)y * b->width * 4, p + (size_t)y * stride, (size_t)b->width * 4);
    apklayer_gfx_unmap(m);
    return 0;
}

/* the composer's view of a buffer: every plane */
static struct apklayer_gfx_blit_planes planes_of(const struct apklayer_gfx_buffer *b, uint32_t fourcc)
{
    struct apklayer_gfx_blit_planes p = { { b->fd[0], b->width, b->height, fourcc, b->stride[0], b->offset[0], b->modifier }, b->num_planes, { 0 }, { 0 }, { 0 } };
    for (int i = 0; i < b->num_planes; i++) p.fd[i] = b->fd[i], p.stride[i] = b->stride[i], p.offset[i] = b->offset[i];
    return p;
}

int main(int argc, char **argv)
{
    const char *node = argc > 1 ? argv[1] : "/dev/dri/renderD128";
    int dev = open(node, O_RDWR | O_CLOEXEC);
    struct gbm_device *gbm = dev >= 0 ? gbm_create_device(dev) : NULL;
    if (!gbm) { printf("FAIL  %s opens as a GBM device\n", node); return 1; }
    /* virtio-gpu (virgl): the host GPU's copy is only reached through GBM's transfers, a raw map right after another context's GPU write is not
     * coherent, and glTexSubImage2D(BGRA) into an XRGB8888 image is GL_INVALID_OPERATION: capabilities the driver lacks, not failures (the HAL
     * maps such buffers through GBM: the window buffer checks below) */
    drmVersionPtr version = drmGetVersion(dev);
    int virtio = version && version->name && !strcmp(version->name, "virtio_gpu");
    drmFreeVersion(version);
    const uint32_t w = 67, h = 33;  /* odd sizes: row padding and strides other than width * bpp */
    int failures = 0, passes = 0;
    for (size_t f = 0; f < sizeof formats / sizeof *formats; f++) {
        unsigned bpp = formats[f].bpp;
        uint32_t src_stride = w * bpp + 8;
        uint8_t *src = malloc((size_t)src_stride * h), *dst = malloc((size_t)src_stride * h);
        for (size_t i = 0; i < (size_t)src_stride * h; i++) src[i] = (uint8_t)(i * 131 + 7 + i / src_stride * 17);
        for (int linear = 0; linear < 2; linear++) {
            uint32_t flags = GBM_BO_USE_RENDERING | (linear ? GBM_BO_USE_LINEAR : 0);
            struct gbm_bo *bo = gbm_device_is_format_supported(gbm, formats[f].fourcc, flags) ? gbm_bo_create(gbm, w, h, formats[f].fourcc, flags) : NULL;
            if (!bo) { printf("SKIP  %s %s: the device does not allocate it\n", formats[f].name, linear ? "LINEAR" : "tiled"); continue; }
            int fd = gbm_bo_get_fd(bo);
            uint32_t stride = gbm_bo_get_stride(bo), offset = gbm_bo_get_offset(bo, 0);
            uint64_t mod = gbm_bo_get_modifier(bo);
            memset(dst, 0, (size_t)src_stride * h);
            int up = apklayer_gfx_upload(gbm, fd, w, h, formats[f].fourcc, stride, offset, mod, src, src_stride);
            int rd = up ? up : apklayer_gfx_readback(gbm, fd, w, h, formats[f].fourcc, stride, offset, mod, dst, src_stride);
            if (virtio && up == -EIO && formats[f].fourcc == DRM_FORMAT_XRGB8888) {
                printf("SKIP  %s %s: virgl cannot upload BGRA into an XRGB8888 image\n", formats[f].name, linear ? "LINEAR" : "tiled");
                close(fd); gbm_bo_destroy(bo);
                continue;
            }
            int ok = !up && !rd && same(src, src_stride, dst, src_stride, w, h, bpp, formats[f].x_byte);
            printf("%s  %s %s (modifier 0x%llx): upload %d, readback %d, round trip %s\n", ok ? "PASS" : "FAIL", formats[f].name,
                   linear ? "LINEAR" : "tiled", (unsigned long long)mod, up, rd, ok ? "identical" : "differs");
            ok ? passes++ : failures++;
            if (linear && !up) {
                uint32_t map_stride = 0;
                void *map_data = NULL;
                uint8_t *p = gbm_bo_map(bo, 0, 0, w, h, GBM_BO_TRANSFER_READ, &map_stride, &map_data);
                if (!p) printf("SKIP  %s LINEAR bytes: the driver does not map it\n", formats[f].name);
                else {
                    int raw = same(src, src_stride, p, map_stride, w, h, bpp, formats[f].x_byte);
                    if (!raw && virtio) printf("SKIP  %s LINEAR bytes: virtio-gpu's map is not coherent with another context's GPU write\n", formats[f].name);
                    else {
                        printf("%s  %s LINEAR bytes as the GPU wrote them match the CPU layout\n", raw ? "PASS" : "FAIL", formats[f].name);
                        raw ? passes++ : failures++;
                    }
                    gbm_bo_unmap(bo, map_data);
                }
            }
            close(fd);
            gbm_bo_destroy(bo);
        }
        free(src);
        free(dst);
    }
    struct apklayer_gfx *gfx = apklayer_gfx_open(node);
    if (!gfx) { printf("FAIL  %s opens as the graphics HAL\n", node); failures++; }
    /* a window (Surface.lockCanvas) and a CPU-written texture (an AHardwareBuffer the app locks, then wraps as a HARDWARE bitmap: YouTube's
     * thumbnails): both tiled where the GPU samples LINEAR only as an external texture */
    for (int u = 0; gfx && u < 2; u++) {
    const char *kind = u ? "texture" : "window";
    const uint32_t window = APKLAYER_GFX_SAMPLE | (u ? 0 : APKLAYER_GFX_SCANOUT) | APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE;
    for (size_t f = 0; gfx && f < sizeof formats / sizeof *formats; f++) {
        struct apklayer_gfx_buffer b;
        if (!apklayer_gfx_supports(gfx, formats[f].fourcc, window) || apklayer_gfx_alloc(gfx, w, h, formats[f].fourcc, window, &b)) {
            printf("SKIP  %s %s buffer: not allocated\n", formats[f].name, kind);
            continue;
        }
        unsigned bpp = formats[f].bpp;
        uint32_t stride = 0;
        struct apklayer_gfx_mapping *m = NULL;
        uint8_t *p = apklayer_gfx_map(gfx, &b, 0, true, &stride, &m);
        uint8_t *pattern = malloc((size_t)w * bpp * h);
        for (size_t i = 0; i < (size_t)w * bpp * h; i++) pattern[i] = (uint8_t)(i * 29 + 3);
        int ok = p != NULL;
        if (p) {
            for (uint32_t y = 0; y < h; y++) memcpy(p + (size_t)y * stride, pattern + (size_t)y * w * bpp, (size_t)w * bpp);
            apklayer_gfx_unmap(m);
            p = apklayer_gfx_map(gfx, &b, 0, false, &stride, &m);
            ok = p && same(pattern, w * bpp, p, stride, w, h, bpp, formats[f].x_byte);
            if (p) apklayer_gfx_unmap(m);
            /* a tiled window keeps a CPU copy between locks (shadow.c): the second frame goes through it, and both frames must be in the
             * buffer itself, as the GPU reads it (what SurfaceFlinger samples), not only in the copy */
            uint8_t *gpu = malloc((size_t)b.stride[0] * h);
            for (int frame = 0; ok && b.modifier != DRM_FORMAT_MOD_LINEAR && frame < 3; frame++) {
                if (frame == 2) {  /* a lock of some rows only (the mapper's lock region): only they go back to the buffer, the rest stays */
                    uint32_t top = h / 3, bottom = h / 3 + h / 4;
                    for (size_t i = (size_t)top * w * bpp; i < (size_t)bottom * w * bpp; i++) pattern[i] = (uint8_t)(i * 7 + 55);
                    ok = (p = apklayer_gfx_map(gfx, &b, 0, true, &stride, &m)) != NULL;
                    if (p) {
                        apklayer_gfx_mapping_rows(m, top, bottom);
                        for (uint32_t y = top; y < bottom; y++) memcpy(p + (size_t)y * stride, pattern + (size_t)y * w * bpp, (size_t)w * bpp);
                        apklayer_gfx_unmap(m);
                    }
                } else if (frame) {
                    for (size_t i = 0; i < (size_t)w * bpp * h; i++) pattern[i] = (uint8_t)(i * 13 + 101);
                    ok = (p = apklayer_gfx_map(gfx, &b, 0, true, &stride, &m)) != NULL;
                    if (p) { for (uint32_t y = 0; y < h; y++) memcpy(p + (size_t)y * stride, pattern + (size_t)y * w * bpp, (size_t)w * bpp); apklayer_gfx_unmap(m); }
                }
                ok = ok && gpu && !apklayer_gfx_readback(apklayer_gfx_gbm_device(gfx), b.fd[0], w, h, formats[f].fourcc, b.stride[0], b.offset[0],
                                                         b.modifier, gpu, b.stride[0])
                     && same(pattern, w * bpp, gpu, b.stride[0], w, h, bpp, formats[f].x_byte);
                if (!ok) printf("      %s frame %d: the GPU's view of the buffer differs\n", formats[f].name, frame + 1);
            }
            free(gpu);
        }
        printf("%s  %s %s buffer (modifier 0x%llx%s): CPU write, then CPU read %s\n", ok ? "PASS" : "FAIL", formats[f].name, kind,
               (unsigned long long)b.modifier, b.modifier == DRM_FORMAT_MOD_LINEAR ? ", LINEAR" : ", tiled: whole frames and a rows-only lock", ok ? "identical" : "differs");
        ok ? passes++ : failures++;
        free(pattern);
        apklayer_gfx_buffer_close(&b);
    }
    }
    /* a plain mapping kept between locks (the mapper's per-buffer cache): suspended, resumed, written, read again through a new map.
     * CPU usage only: a CPU-written texture is tiled where the GPU samples LINEAR only as an external texture (graphics.c alloc_flags) */
    struct apklayer_gfx_buffer lin;
    if (gfx && !apklayer_gfx_alloc(gfx, w, h, DRM_FORMAT_ABGR8888, APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE, &lin)) {
        uint32_t stride = 0;
        struct apklayer_gfx_mapping *m = NULL, *m2 = NULL;
        uint8_t *p = apklayer_gfx_map_linear(gfx, &lin, true, &stride, &m);
        int kept = p && apklayer_gfx_mapping_suspend(m) == 1;
        int ok = p != NULL;
        if (kept) {
            ok = apklayer_gfx_mapping_resume(m) == 0;
            for (uint32_t y = 0; ok && y < h; y++) memset(p + (size_t)y * stride, (int)(y & 0xff), (size_t)w * 4);
            ok = ok && apklayer_gfx_mapping_suspend(m) == 1;
        }
        if (m) apklayer_gfx_unmap(m);
        uint8_t *q = ok && kept ? apklayer_gfx_map_linear(gfx, &lin, false, &stride, &m2) : NULL;
        for (uint32_t y = 0; q && ok && y < h; y++) for (uint32_t x = 0; x < w * 4; x++) if (q[(size_t)y * stride + x] != (uint8_t)y) { ok = 0; break; }
        if (m2) apklayer_gfx_unmap(m2);
        printf("%s  LINEAR CPU buffer (modifier 0x%llx): %s\n", !kept ? "SKIP" : ok ? "PASS" : "FAIL", (unsigned long long)lin.modifier,
               !kept ? "its mapping is not a plain mmap (not kept)" : "a mapping kept between locks (suspend/resume) writes the buffer");
        if (kept) ok ? passes++ : failures++;
        apklayer_gfx_buffer_close(&lin);
    }
    const uint32_t capture = APKLAYER_GFX_RENDER | APKLAYER_GFX_SAMPLE | APKLAYER_GFX_SCANOUT |
                             APKLAYER_GFX_CPU_READ | APKLAYER_GFX_CPU_WRITE;
    if (gfx && apklayer_gfx_supports(gfx, DRM_FORMAT_ABGR8888, capture)) {
        struct apklayer_gfx_buffer b;
        int result = apklayer_gfx_alloc(gfx, w, h, DRM_FORMAT_ABGR8888, capture, &b);
        printf("%s  RGBA screenshot buffer: allocation returned %d\n", result ? "FAIL" : "PASS", result);
        if (result) failures++;
        else { passes++; apklayer_gfx_buffer_close(&b); }
    }
    /* the composer's copy of an app's buffer into a virtual display's output (blit.c): RGBX and RGBA (opaque) app buffers, tiled render
     * targets as SurfaceFlinger allocates them, through the GPU only (fences: none in, a sync_file out), read back pixel for pixel */
    for (int f = 0; gfx && f < 2; f++) {
        uint32_t fourcc = f ? DRM_FORMAT_ABGR8888 : DRM_FORMAT_XBGR8888;
        struct apklayer_gfx_buffer in, out;
        if (apklayer_gfx_alloc(gfx, w, h, fourcc, APKLAYER_GFX_RENDER | APKLAYER_GFX_SAMPLE, &in)) continue;
        if (apklayer_gfx_alloc(gfx, w, h, DRM_FORMAT_ABGR8888, APKLAYER_GFX_RENDER | APKLAYER_GFX_SAMPLE, &out)) { apklayer_gfx_buffer_close(&in); continue; }
        uint8_t *pat = malloc((size_t)w * 4 * h), *got = calloc((size_t)w * 4, h);
        for (size_t i = 0; i < (size_t)w * 4 * h; i++) pat[i] = (uint8_t)(i * 29 + 3);
        struct apklayer_gfx_blit_image s = { in.fd[0], w, h, fourcc, in.stride[0], in.offset[0], in.modifier };
        struct apklayer_gfx_blit_image d = { out.fd[0], w, h, DRM_FORMAT_ABGR8888, out.stride[0], out.offset[0], out.modifier };
        const struct apklayer_gfx_blit_planes sp = planes_of(&in, fourcc), dp = planes_of(&out, DRM_FORMAT_ABGR8888);
        int done = -1;
        int r = transfer(gfx, &in, fourcc, pat, true);
        /* one-plane buffers through the old call (an older composer's), buffers with metadata planes through the planes call */
        if (!r) r = in.num_planes == 1 && out.num_planes == 1 ? apklayer_gfx_blit(gbm, &s, -1, &d, -1, &done)
                                                             : apklayer_gfx_blit_planes_region(gbm, &sp, -1, NULL, &dp, -1, &done);
        if (done >= 0) { struct pollfd p = { done, POLLIN, 0 }; poll(&p, 1, 2000); close(done); }
        if (!r) r = transfer(gfx, &out, DRM_FORMAT_ABGR8888, got, false);
        for (size_t i = 3; i < (size_t)w * 4 * h; i += 4) pat[i] = 0xff;  /* opaque */
        int ok = !r && same(pat, w * 4, got, w * 4, w, h, 4, -1);
        printf("%s  composer copy of a %s buffer (modifier 0x%llx -> 0x%llx, %d/%d planes, fence %s): %d\n", ok ? "PASS" : "FAIL",
               f ? "RGBA" : "RGBX", (unsigned long long)in.modifier, (unsigned long long)out.modifier, in.num_planes, out.num_planes,
               done >= 0 ? "sync_file" : "none", r);
        ok ? passes++ : failures++;
        apklayer_gfx_blit_forget(in.fd[0]);
        apklayer_gfx_blit_forget(out.fd[0]);
        free(pat); free(got);
        apklayer_gfx_buffer_close(&in);
        apklayer_gfx_buffer_close(&out);
    }
    /* the composer's copy of a cropped layer into part of the output (apklayer_gfx_blit_region): 1:1 at an offset, premultiplied alpha
     * kept, pixel for pixel; then scaled (bilinear, a fractional crop) from a one-colour buffer, opaque. Outside the frame: (0,0,0,0). */
    for (int scaled = 0; gfx && scaled < 2; scaled++) {
        struct apklayer_gfx_buffer in, out;
        if (apklayer_gfx_alloc(gfx, w, h, DRM_FORMAT_ABGR8888, APKLAYER_GFX_RENDER | APKLAYER_GFX_SAMPLE, &in)) continue;
        if (apklayer_gfx_alloc(gfx, w, h, DRM_FORMAT_ABGR8888, APKLAYER_GFX_RENDER | APKLAYER_GFX_SAMPLE, &out)) { apklayer_gfx_buffer_close(&in); continue; }
        uint8_t *pat = malloc((size_t)w * 4 * h), *got = calloc((size_t)w * 4, h);
        static const uint8_t one[4] = { 0x40, 0x80, 0xc0, 0x60 };
        for (size_t i = 0; i < (size_t)w * 4 * h; i++) pat[i] = scaled ? one[i % 4] : (uint8_t)(i * 29 + 3);
        struct apklayer_gfx_blit_image s = { in.fd[0], w, h, DRM_FORMAT_ABGR8888, in.stride[0], in.offset[0], in.modifier };
        struct apklayer_gfx_blit_image d = { out.fd[0], w, h, DRM_FORMAT_ABGR8888, out.stride[0], out.offset[0], out.modifier };
        const struct apklayer_gfx_blit_planes sp = planes_of(&in, DRM_FORMAT_ABGR8888), dp = planes_of(&out, DRM_FORMAT_ABGR8888);
        const struct apklayer_gfx_blit_rect rect = scaled ? (struct apklayer_gfx_blit_rect){ { 0.5f, 0.5f, 20.5f, 10.5f }, { 2, 3, 60, 30 }, false }
                                                          : (struct apklayer_gfx_blit_rect){ { 5.f, 3.f, 45.f, 23.f }, { 10, 4, 50, 24 }, true };
        int done = -1;
        int r = transfer(gfx, &in, DRM_FORMAT_ABGR8888, pat, true);
        if (!r) r = in.num_planes == 1 && out.num_planes == 1 ? apklayer_gfx_blit_region(gbm, &s, -1, &rect, &d, -1, &done)
                                                             : apklayer_gfx_blit_planes_region(gbm, &sp, -1, &rect, &dp, -1, &done);
        if (done >= 0) { struct pollfd p = { done, POLLIN, 0 }; poll(&p, 1, 2000); close(done); }
        if (!r) r = transfer(gfx, &out, DRM_FORMAT_ABGR8888, got, false);
        int ok = !r;
        for (uint32_t y = 0; ok && y < h; y++)
            for (uint32_t x = 0; ok && x < w; x++) {
                const bool in_frame = (int32_t)x >= rect.frame[0] && (int32_t)x < rect.frame[2] && (int32_t)y >= rect.frame[1] && (int32_t)y < rect.frame[3];
                const uint8_t *g = got + ((size_t)y * w + x) * 4;
                uint8_t want[4] = { 0, 0, 0, 0 };
                if (in_frame && scaled) memcpy(want, one, 3), want[3] = 0xff;
                else if (in_frame) memcpy(want, pat + ((size_t)(y - rect.frame[1] + 3) * w + (x - rect.frame[0] + 5)) * 4, 4);
                if (memcmp(g, want, 4)) {
                    fprintf(stderr, "    differs at pixel %u,%u: %02x%02x%02x%02x vs %02x%02x%02x%02x\n", x, y, g[0], g[1], g[2], g[3], want[0], want[1], want[2], want[3]);
                    ok = 0;
                }
            }
        printf("%s  composer copy of a cropped layer into part of the output, %s (modifier 0x%llx -> 0x%llx, %d/%d planes): %d\n", ok ? "PASS" : "FAIL",
               scaled ? "scaled, opaque" : "1:1 at an offset, alpha kept", (unsigned long long)in.modifier, (unsigned long long)out.modifier,
               in.num_planes, out.num_planes, r);
        ok ? passes++ : failures++;
        apklayer_gfx_blit_forget(in.fd[0]);
        apklayer_gfx_blit_forget(out.fd[0]);
        free(pat); free(got);
        apklayer_gfx_buffer_close(&in);
        apklayer_gfx_buffer_close(&out);
    }
    if (gfx) apklayer_gfx_close(gfx);
    printf("%d passed, %d failed\n", passes, failures);
    gbm_device_destroy(gbm);
    close(dev);
    return failures || !passes;
}
