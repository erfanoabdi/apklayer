/* apklayer graphics HAL, host side: the modifiers a shared buffer may use (readback.h apklayer_gfx_shared_modifiers).
 * A gralloc buffer goes to every API of every process: EGL, the app's Vulkan (ANGLE's AHardwareBuffer images, Skia's) and the compositor.
 * NVIDIA's GBM gives a buffer the GPU only renders and samples a compressed block-linear kind (0x300000000e08014 for ABGR8888), which its
 * EGL imports but its Vulkan driver does not list (only the uncompressed kinds): a hardware bitmap's vkCreateImage had no modifier to use
 * and HWUI's EGLImage failed (YouTube's thumbnails under ANGLE). The shared list is EGL's NVIDIA block-linear modifiers without the
 * compressed ones (in an ANGLE instance EGL is Linux ANGLE, whose list is already Vulkan's: GBM still picks a compressed kind by itself);
 * on other GPUs there are none, and GBM keeps choosing. */
#include "gfx_private.h"
#include "readback.h"

#include <drm_fourcc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <xf86drm.h>

#define MOD_VENDOR_NVIDIA 0x03ull
/* drm_fourcc.h DRM_FORMAT_MOD_NVIDIA_BLOCK_LINEAR_2D(c, s, g, k, h): bit 4 marks the 2D block-linear layout, c (bits 23-25) its compression */
static bool nvidia_block_linear(uint64_t mod) { return (mod >> 56) == MOD_VENDOR_NVIDIA && (mod & 0x10); }
static bool nvidia_compressed(uint64_t mod) { return nvidia_block_linear(mod) && ((mod >> 23) & 0x7); }

int apklayer_gfx_shared_modifiers(struct gbm_device *gbm, uint32_t fourcc, uint64_t *out, int max)
{
    enum { kMax = 64 };
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { uint32_t fourcc; int count; uint64_t mods[kMax]; } seen[16];  /* one GPU per process (the allocator's) */
    static int nseen;
    pthread_mutex_lock(&lock);
    int found = -1;
    for (int i = 0; i < nseen; i++) if (seen[i].fourcc == fourcc) found = i;
    if (found < 0) {
        uint64_t mods[256];
        unsigned ext[256];
        int n = apklayer_gfx_egl_modifiers(gbm, fourcc, mods, ext, 256), count = 0, compressed = 0;
        uint64_t keep[kMax];
        for (int i = 0; i < n; i++) {
            if (nvidia_compressed(mods[i])) { compressed++; continue; }
            if (ext[i] || !nvidia_block_linear(mods[i]) || count == kMax) continue;  /* tiled, texture-importable: what a GPU buffer wants */
            keep[count++] = mods[i];
        }
        if (count) fprintf(stderr, "apklayer-gfx: fourcc 0x%x: shared buffers use NVIDIA's %d uncompressed block-linear modifiers (%d compressed ones listed, not importable everywhere)\n",
                           fourcc, count, compressed);
        if (nseen < (int)(sizeof seen / sizeof *seen)) {
            found = nseen++;
            seen[found].fourcc = fourcc;
            seen[found].count = count;
            memcpy(seen[found].mods, keep, sizeof(uint64_t) * (size_t)count);
        } else {
            int copied = count < max ? count : max;
            memcpy(out, keep, sizeof(uint64_t) * (size_t)copied);
            pthread_mutex_unlock(&lock);
            return copied;
        }
    }
    int copied = seen[found].count < max ? seen[found].count : max;
    memcpy(out, seen[found].mods, sizeof(uint64_t) * (size_t)copied);
    pthread_mutex_unlock(&lock);
    return copied;
}

/* Mesa (AMD, Intel): the explicit tiled modifiers a GPU-render buffer of fourcc may use, so that every importer gets the layout by name.
 * gbm_bo_create alone gives an implicit tiled layout exported as DRM_FORMAT_MOD_INVALID, which the Vulkan HAL, the shell and SurfaceFlinger
 * read as LINEAR (Endfield's scrambled tiles, CHANGELOG 2026-11-23); an explicit LINEAR buffer costs the GPU 1.4-3.4x per pass on Vega
 * (mp100: a 3440x1440 composite 0.63 ms LINEAR, 0.19 ms 64KB_D_X). Kept: what EGL lists as texture-importable (SurfaceFlinger's EGL; the
 * Vulkan HAL's drivers too, with the same plane count: vkmodifiers.c), single-plane unless apklayer_gfx_metadata_planes allows DCC/CCS (their
 * metadata planes travel in the gralloc handle; every importer passes them all) and, for a buffer that may reach the compositor (scanout), what the compositor lists
 * (APKLAYER_COMPOSITOR_MODIFIERS: "fourcc:modifier" hex pairs from the shell, cli/gpus.cpp): an explicit modifier it did not list is a
 * fatal protocol error in the shell. 0: none (the caller keeps LINEAR). */
static bool compositor_lists(uint32_t fourcc, uint64_t mod)
{
    const char *env = getenv("APKLAYER_COMPOSITOR_MODIFIERS");
    if (!env) return false;
    for (const char *p = env; *p;) {
        char *end;
        unsigned long long f = strtoull(p, &end, 16);
        if (*end != ':') break;
        unsigned long long m = strtoull(end + 1, &end, 16);
        if (f == fourcc && m == mod) return true;
        while (*end == ' ' || *end == ',') end++;
        if (end == p) break;
        p = end;
    }
    return false;
}

/* AMD DCC is on by default (amdperf3/dcc, mp100's Vega 8: the composer's copy 0.78 -> 0.29 ms at 2560x1440, an app's write+blend 0.31 -> 0.24 ms,
 * sampling 0.70 -> 0.26 ms); Intel CCS only with APKLAYER_GFX_DCC=1 (not checked on an Intel host). APKLAYER_GFX_DCC=0: single-plane modifiers only. */
bool apklayer_gfx_metadata_planes(struct gbm_device *gbm)
{
    const char *dcc = getenv("APKLAYER_GFX_DCC");
    if (dcc) return strcmp(dcc, "0") != 0;
    static int amd = -1;  /* one GPU per process */
    if (amd < 0) {
        drmVersionPtr v = gbm ? drmGetVersion(gbm_device_get_fd(gbm)) : NULL;
        amd = v && v->name && !strcmp(v->name, "amdgpu");
        drmFreeVersion(v);
    }
    return amd == 1;
}

int apklayer_gfx_tiled_modifiers(struct gbm_device *gbm, uint32_t fourcc, bool scanout, uint64_t *out, int max)
{
    enum { kMax = 64 };
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { uint32_t fourcc; int count; uint64_t mods[kMax]; } seen[16];
    static int nseen;
    pthread_mutex_lock(&lock);
    int found = -1;
    for (int i = 0; i < nseen; i++) if (seen[i].fourcc == fourcc) found = i;
    if (found < 0 && nseen < (int)(sizeof seen / sizeof *seen)) {
        uint64_t mods[256];
        unsigned ext[256];
        int n = apklayer_gfx_egl_modifiers(gbm, fourcc, mods, ext, 256), count = 0;
        const bool multi = apklayer_gfx_metadata_planes(gbm);
        for (int i = 0; i < n && count < kMax; i++) {
            if (ext[i] || mods[i] == DRM_FORMAT_MOD_LINEAR || mods[i] == DRM_FORMAT_MOD_INVALID) continue;
            if (!multi) {  /* the plane count of a modifier is the driver's: a small buffer of it alone tells */
                struct gbm_bo *probe = gbm_bo_create_with_modifiers2(gbm, 64, 64, fourcc, &mods[i], 1, GBM_BO_USE_RENDERING);
                int planes = probe ? gbm_bo_get_plane_count(probe) : 0;
                if (probe) gbm_bo_destroy(probe);
                if (planes != 1) continue;
            }
            seen[nseen].mods[count++] = mods[i];
        }
        /* the Vulkan HAL imports them too: only what the host's Vulkan drivers of this GPU list (vkmodifiers.c); APKLAYER_GFX_VK_CHECK=0 skips it */
        const char *vkc = getenv("APKLAYER_GFX_VK_CHECK");
        if (count && !(vkc && !strcmp(vkc, "0"))) {
            uint64_t vk[kMax];
            int vk_planes[kMax];
            int nvk = apklayer_gfx_vk_modifiers(gbm, fourcc, vk, vk_planes, kMax), kept = 0;
            for (int i = 0; nvk >= 0 && i < count; i++) {
                const int gp = gbm_device_get_format_modifier_plane_count(gbm, fourcc, seen[nseen].mods[i]);  /* -1: GBM cannot tell */
                for (int j = 0; j < nvk; j++)
                    if (seen[nseen].mods[i] == vk[j] && (gp < 0 || gp == vk_planes[j])) { seen[nseen].mods[kept++] = seen[nseen].mods[i]; break; }
            }
            if (getenv("APKLAYER_GFX_DEBUG")) fprintf(stderr, "apklayer-gfx: fourcc 0x%x: Vulkan lists %d, %d of %d EGL modifiers kept\n", fourcc, nvk, nvk >= 0 ? kept : count, count);
            if (nvk >= 0) count = kept;
        }
        found = nseen++;
        seen[found].fourcc = fourcc;
        seen[found].count = count;
        if (getenv("APKLAYER_GFX_DEBUG")) fprintf(stderr, "apklayer-gfx: fourcc 0x%x: %d tiled modifiers for GPU-render buffers\n", fourcc, count);
    }
    int copied = 0;
    for (int i = 0; found >= 0 && i < seen[found].count && copied < max; i++)
        if (!scanout || compositor_lists(fourcc, seen[found].mods[i])) out[copied++] = seen[found].mods[i];
    pthread_mutex_unlock(&lock);
    return copied;
}

int apklayer_gfx_window_modifiers(struct apklayer_gfx *gfx, uint32_t width, uint32_t height, uint32_t fourcc, uint64_t *out, int max)
{
    if (!gfx || max < 1 || !(gfx->amd || gfx->intel) || gfx->angle || gfx->other_gpu || getenv("APKLAYER_GFX_LINEAR")) return 0;
    const char *off = getenv("APKLAYER_GFX_WINDOW_MODIFIERS");
    if (off && !strcmp(off, "0")) return 0;
    /* the EGL query of apklayer_gfx_tiled_modifiers runs in the app's process, on the app's own display: APKLAYER_GFX_EGL_RELEASE's eglTerminate would end it */
    const char *release = getenv("APKLAYER_GFX_EGL_RELEASE");
    if (release && *release && strcmp(release, "0")) return 0;
    uint64_t mods[64];
    int n = apklayer_gfx_tiled_modifiers(gfx->gbm, fourcc, true, mods, 64);
    if (n <= 0) return 0;
    struct gbm_bo *probe = gbm_bo_create_with_modifiers2(gfx->gbm, width, height, fourcc, mods, (unsigned)n, GBM_BO_USE_RENDERING | GBM_BO_USE_SCANOUT);
    uint64_t chosen = probe ? gbm_bo_get_modifier(probe) : DRM_FORMAT_MOD_INVALID;
    int planes = probe ? gbm_bo_get_plane_count(probe) : 0;
    if (probe) gbm_bo_destroy(probe);
    bool listed = false;
    for (int i = 0; i < n; i++) listed |= mods[i] == chosen;
    if (getenv("APKLAYER_GFX_DEBUG"))
        fprintf(stderr, "apklayer-gfx: window %ux%u fourcc 0x%x: %d tiled modifiers -> %s 0x%llx (%d planes)\n", width, height, fourcc, n,
                listed && planes == 1 ? "explicit" : "implicit", (unsigned long long)chosen, planes);
    if (!listed || (planes != 1 && !apklayer_gfx_metadata_planes(gfx->gbm))) return 0;
    out[0] = chosen;
    return 1;
}
