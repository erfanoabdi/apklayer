// Window surfaces of apklayer's libEGL (Egl.cpp holds the rest). The host's GBM platform has no pbuffers and cannot render into somebody
// else's buffer, so an Android window is a host window surface on a gbm_surface of the same size, and eglSwapBuffers hands the finished
// gbm buffer itself to the ANativeWindow (EglAttach.cpp), or where that cannot be done copies the frame on the GPU (glBlitFramebuffer between
// two dmabuf EGLImages, a native fence handed to the BufferQueue: no CPU touch) into a buffer dequeued from the ANativeWindow. A resize (the window's default size changing) makes a new surface pair behind the same app-side EGLSurface.
// A pbuffer is the same pair without an Android window.
#define LOG_TAG "apklayer.egl"

#include <drm_fourcc.h>
#include <log/log.h>
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <system/graphics.h>
#include <system/window.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "../FramePace.h"
#include "EglAttach.h"
#include "EglHost.h"

using namespace apklayer::egl;

namespace {

// The app's EGLSurface is the address of its Window: the host surface behind it is replaced when the Android window changes size.
// An EGLImage of one buffer with the texture and framebuffer made of it, kept across swaps (a swap used to import both buffers and build
// and delete two FBOs every frame). The key of a gbm buffer is its dmabuf's inode (the image keeps the dmabuf alive, so it is not reused
// while cached), of an Android buffer its address (held by a reference while cached).
struct CachedImage {
    uint64_t key;
    ANativeWindowBuffer* ref;  // the Android buffer, referenced; null for a gbm buffer
    EGLImage image;
    unsigned tex, fbo, fboStatus;
    uint64_t used;
};
constexpr size_t kCacheMax = 8;

struct Window {
    EGLDisplay dpy;
    EGLConfig cfg;
    ANativeWindow* native;
    void* gbmSurface;
    std::atomic<EGLSurface> host;  // these three are read by other threads without `lock`
    std::atomic<uint32_t> width, height;
    EGLint visual;
    // the swap's cached images: the GL objects belong to cacheCtx's share group
    EGLContext cacheCtx = EGL_NO_CONTEXT;
    std::vector<CachedImage> srcCache, dstCache;
    uint64_t useCount = 0;
    int64_t presentationTime = 0;  // eglPresentationTimeANDROID for the next frame (0 = none)
    WindowAttach* attach = nullptr;  // the zero-copy present (null: every frame is copied)
    bool reportedImportFailure = false;
    frame_pace pace = FRAME_PACE_INIT;  // apklayer patch: ../FramePace.h
    // held for a whole swap, which can wait for the GPU (Mesa: until the frame before is done). One lock for every window kept the app's other threads out
    // for as long as a game filled the GPU: HWUI's eglMakeCurrent never got it, and a SurfaceView was not shown (Vega 8)
    std::mutex lock;
    bool gone = false;  // destroyed while another thread waited for `lock`
};
using WindowRef = std::shared_ptr<Window>;  // whoever uses a window keeps it
constexpr int kAsyncBufferCount = 6;  // the window's buffers (dequeued + undequeued) at swap interval 0: the gbm_surface's four plus copy targets
std::mutex windowsLock;  // the map alone, never held during a call into the driver or the window; taken with or without a Window's lock, not before one
std::map<Window*, WindowRef> windows;

WindowRef windowOf(EGLSurface s) {
    std::lock_guard<std::mutex> lock(windowsLock);
    auto it = windows.find(static_cast<Window*>(s));
    return it == windows.end() ? nullptr : it->second;
}
void addWindow(Window* w) {
    std::lock_guard<std::mutex> lock(windowsLock);
    windows.emplace(w, WindowRef(w));
}
ANativeWindow* nativeOf(EGLSurface s) {  // the Android window of one of our window surfaces, else null
    WindowRef w = windowOf(s);
    return w ? w->native : nullptr;
}
EGLSurface appSurface(EGLSurface host) {  // reverse, for eglGetCurrentSurface
    std::lock_guard<std::mutex> lock(windowsLock);
    for (auto& [w, ref] : windows) if (w->host == host) return w;
    return host;
}

constexpr int kApiEgl = 1;  // NATIVE_WINDOW_API_EGL
constexpr uint64_t kUsageRender = 0x200, kUsageTexture = 0x100;  // GRALLOC_USAGE_HW_RENDER | HW_TEXTURE

// The current context's framebuffer bindings, texture binding and scissor test around our copy.
struct GlState {
    int read = 0, draw = 0, scissor = 0;
    std::optional<int> tex;
    GlState() {
        auto get = gl<void (*)(unsigned, int*)>("glGetIntegerv");
        get(0x8CAA, &read);  // GL_READ_FRAMEBUFFER_BINDING
        get(0x8CA6, &draw);  // GL_DRAW_FRAMEBUFFER_BINDING
        scissor = gl<unsigned char (*)(unsigned)>("glIsEnabled")(0xC11);
        if (scissor) gl<void (*)(unsigned)>("glDisable")(0xC11);
    }
    void saveTextureBinding() {
        // Only importing a new image changes the texture binding.
        if (!tex) gl<void (*)(unsigned, int*)>("glGetIntegerv")(0x8069 /* GL_TEXTURE_BINDING_2D */, &tex.emplace(0));
    }
    ~GlState() {
        gl<void (*)(unsigned, unsigned)>("glBindFramebuffer")(0x8CA8 /* GL_READ_FRAMEBUFFER */, read);
        gl<void (*)(unsigned, unsigned)>("glBindFramebuffer")(0x8CA9 /* GL_DRAW_FRAMEBUFFER */, draw);
        if (tex) gl<void (*)(unsigned, unsigned)>("glBindTexture")(0xDE1 /* GL_TEXTURE_2D */, *tex);
        if (scissor) gl<void (*)(unsigned)>("glEnable")(0xC11);
    }
};

// A framebuffer with the image as its colour attachment; image and texture are the caller's to delete.
unsigned fboForImage(EGLImage image, unsigned* tex) {
    unsigned fbo = 0;
    gl<void (*)(int, unsigned*)>("glGenTextures")(1, tex);
    gl<void (*)(unsigned, unsigned)>("glBindTexture")(0xDE1, *tex);
    gl<void (*)(unsigned, void*)>("glEGLImageTargetTexture2DOES")(0xDE1, image);
    gl<void (*)(int, unsigned*)>("glGenFramebuffers")(1, &fbo);
    gl<void (*)(unsigned, unsigned)>("glBindFramebuffer")(0x8D40, fbo);
    gl<void (*)(unsigned, unsigned, unsigned, unsigned, int)>("glFramebufferTexture2D")(0x8D40, 0x8CE0, 0xDE1, *tex, 0);
    return fbo;
}

void dropCached(EGLDisplay dpy, EGLContext cacheCtx, CachedImage& c) {
    // the GL objects only while their context is current; otherwise they go with their context (or are leaked: a few names)
    if (cacheCtx != EGL_NO_CONTEXT && host<EGLContext (*)()>("eglGetCurrentContext")() == cacheCtx) {
        gl<void (*)(int, unsigned*)>("glDeleteFramebuffers")(1, &c.fbo);
        gl<void (*)(int, unsigned*)>("glDeleteTextures")(1, &c.tex);
    }
    host<PFNEGLDESTROYIMAGEKHRPROC>("eglDestroyImageKHR")(dpy, c.image);
    if (c.ref) c.ref->common.decRef(&c.ref->common);
}

void dropCache(Window& w) {
    for (auto* v : {&w.srcCache, &w.dstCache}) {
        for (CachedImage& c : *v) dropCached(w.dpy, w.cacheCtx, c);
        v->clear();
    }
}

// The cached image and framebuffer for `key`, made by `make` (an EGLImage) when there is none yet. The framebuffer is left bound to GL_FRAMEBUFFER.
template <typename Make>
CachedImage* cachedImage(Window& w, GlState& state, std::vector<CachedImage>& cache, uint64_t key, ANativeWindowBuffer* ref, Make&& make) {
    for (CachedImage& c : cache) if (c.key == key) { c.used = ++w.useCount; return &c; }
    EGLImage image = make();
    if (image == EGL_NO_IMAGE) return nullptr;
    state.saveTextureBinding();
    if (cache.size() >= kCacheMax) {
        auto oldest = cache.begin();
        for (auto it = cache.begin(); it != cache.end(); ++it) if (it->used < oldest->used) oldest = it;
        dropCached(w.dpy, w.cacheCtx, *oldest);
        cache.erase(oldest);
    }
    if (ref) ref->common.incRef(&ref->common);
    CachedImage c = {key, ref, image, 0, 0, 0, ++w.useCount};
    c.fbo = fboForImage(image, &c.tex);
    c.fboStatus = gl<unsigned (*)(unsigned)>("glCheckFramebufferStatus")(0x8D40 /* GL_FRAMEBUFFER */);
    cache.push_back(c);
    return &cache.back();
}

// The frame just swapped into the gbm_surface, attached to the Android window and queued, or copied into a buffer of it.
EGLBoolean presentToWindow(EGLDisplay dpy, Window& w) {
    ANativeWindow* nw = w.native;
    auto release = gbmFn<void (*)(void*, void*)>("gbm_surface_release_buffer");
    void* bo = gbmFn<void* (*)(void*)>("gbm_surface_lock_front_buffer")(w.gbmSurface);
    if (!bo) { ALOGE("gbm_surface_lock_front_buffer failed"); return fail(EGL_BAD_ALLOC); }
    if (w.presentationTime) { native_window_set_buffers_timestamp(nw, w.presentationTime); w.presentationTime = 0; }
    ANativeWindowBuffer* dst = nullptr;
    int fence = -1;
    if (w.attach && !importForcedToFail() && w.attach->present(dpy, w.gbmSurface, bo, w.width, w.height, &dst, &fence)) return EGL_TRUE;
    if (!dst && (nw->dequeueBuffer(nw, &dst, &fence) != 0 || !dst)) {
        ALOGE("dequeueBuffer failed");
        release(w.gbmSurface, bo);
        return fail(EGL_BAD_NATIVE_WINDOW);
    }
    if (fence >= 0) {
        pollfd p = {fence, POLLIN, 0};
        int result;
        do { result = poll(&p, 1, 1000); } while (result < 0 && errno == EINTR);
        if (result != 1 || !(p.revents & POLLIN)) {
            nw->cancelBuffer(nw, dst, fence);
            release(w.gbmSurface, bo);
            return fail(EGL_BAD_ACCESS);
        }
        close(fence);
    }

    EGLContext ctx = host<EGLContext (*)()>("eglGetCurrentContext")();
    if (ctx != w.cacheCtx) { dropCache(w); w.cacheCtx = ctx; }  // other context: other GL objects
    int fd = -1;
    CachedImage *src = nullptr, *out = nullptr;
    std::optional<GlState> saved;  // restored when the function ends (creating a cache entry binds a texture and a framebuffer)
    if (ctx != EGL_NO_CONTEXT && !importForcedToFail()) {
        fd = gbmFn<int (*)(void*)>("gbm_bo_get_fd")(bo);
        struct stat st = {};
        if (fd >= 0 && fstat(fd, &st) == 0) {
            saved.emplace();
            // apklayer patch: every plane of the gbm buffer, as imageFromNativeBuffer (Egl.cpp) does: a modifier with a metadata plane (AMD DCC,
            // Intel CCS) imported as plane 0 alone fails or reads wrong. Plane 0 is fd (the cache key); the others are dup'd for the import only.
            src = cachedImage(w, *saved, w.srcCache, (uint64_t)st.st_ino, nullptr, [&]() -> EGLImage {
                static const EGLint planeFd[] = {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE3_FD_EXT};
                static const EGLint planeOff[] = {EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT};
                static const EGLint planePitch[] = {EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE3_PITCH_EXT};
                static const EGLint modLo[] = {EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT};
                static const EGLint modHi[] = {EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT};
                uint32_t format = gbmFn<uint32_t (*)(void*)>("gbm_bo_get_format")(bo);
                uint64_t modifier = gbmFn<uint64_t (*)(void*)>("gbm_bo_get_modifier")(bo);
                auto count = gbmFn<int (*)(void*)>("gbm_bo_get_plane_count");
                auto fdFor = gbmFn<int (*)(void*, int)>("gbm_bo_get_fd_for_plane");
                auto strideFor = gbmFn<uint32_t (*)(void*, int)>("gbm_bo_get_stride_for_plane");
                int planes = count ? count(bo) : 1;
                if (planes < 1 || planes > 4 || (planes > 1 && (!fdFor || !strideFor))) return EGL_NO_IMAGE;
                std::vector<EGLint> a = {EGL_WIDTH, (EGLint)w.width, EGL_HEIGHT, (EGLint)w.height, EGL_LINUX_DRM_FOURCC_EXT, (EGLint)format};
                std::vector<int> extraFds;
                for (int i = 0; i < planes; i++) {
                    int planeFdValue = i == 0 ? fd : fdFor(bo, i);
                    if (planeFdValue < 0) { for (int f : extraFds) close(f); return EGL_NO_IMAGE; }
                    if (i) extraFds.push_back(planeFdValue);
                    uint32_t stride = i == 0 ? gbmFn<uint32_t (*)(void*)>("gbm_bo_get_stride")(bo) : strideFor(bo, i);
                    a.insert(a.end(), {planeFd[i], planeFdValue, planeOff[i], (EGLint)gbmFn<uint32_t (*)(void*, int)>("gbm_bo_get_offset")(bo, i),
                                       planePitch[i], (EGLint)stride});
                    if (modifier != DRM_FORMAT_MOD_INVALID)
                        a.insert(a.end(), {modLo[i], (EGLint)(modifier & 0xffffffff), modHi[i], (EGLint)(modifier >> 32)});
                }
                a.push_back(EGL_NONE);
                EGLImage image = host<PFNEGLCREATEIMAGEKHRPROC>("eglCreateImageKHR")(dpy, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, a.data());
                for (int f : extraFds) close(f);  // the image holds its own references
                return image;
            });
            if (src) out = cachedImage(w, *saved, w.dstCache, (uint64_t)(uintptr_t)dst, dst, [&]() { return imageFromNativeBuffer(dpy, dst); });
        }
    }
    if (fd >= 0) close(fd);
    constexpr unsigned complete = 0x8CD5;  // GL_FRAMEBUFFER_COMPLETE
    unsigned readStatus = src ? src->fboStatus : 0, drawStatus = out ? out->fboStatus : 0;
    if (readStatus != complete || drawStatus != complete) {
        if (!w.reportedImportFailure) {
            ALOGE("window present %ux%u: DMA-BUF GPU import failed (read 0x%x, draw 0x%x), frame cancelled",
                  w.width.load(), w.height.load(), readStatus, drawStatus);
            w.reportedImportFailure = true;
        }
        nw->cancelBuffer(nw, dst, -1);
        release(w.gbmSurface, bo);
        return fail(EGL_BAD_MATCH);
    }
    w.reportedImportFailure = false;
    gl<void (*)(unsigned, unsigned)>("glBindFramebuffer")(0x8CA8 /* GL_READ_FRAMEBUFFER */, src->fbo);
    gl<void (*)(unsigned, unsigned)>("glBindFramebuffer")(0x8CA9 /* GL_DRAW_FRAMEBUFFER */, out->fbo);
    gl<void (*)(int, int, int, int, int, int, int, int, unsigned, unsigned)>("glBlitFramebuffer")(
            0, 0, w.width, w.height, 0, 0, dst->width, dst->height, 0x4000 /* GL_COLOR_BUFFER_BIT */, 0x2600 /* GL_NEAREST */);
    int outFence = gpuFence(dpy);
    release(w.gbmSurface, bo);
    return nw->queueBuffer(nw, dst, outFence) == 0 ? EGL_TRUE : fail(EGL_BAD_NATIVE_WINDOW);
}

// The Android window's current size: the user's if set, else the consumer's default (what a resize changes).
bool windowSize(ANativeWindow* nw, uint32_t* w, uint32_t* h) {
    int iw = 0, ih = 0;
    nw->query(nw, 6 /* NATIVE_WINDOW_DEFAULT_WIDTH */, &iw);
    nw->query(nw, 7 /* NATIVE_WINDOW_DEFAULT_HEIGHT */, &ih);
    if (iw <= 0 || ih <= 0) { nw->query(nw, 0 /* WIDTH */, &iw); nw->query(nw, 1 /* HEIGHT */, &ih); }
    if (iw <= 0 || ih <= 0) return false;
    *w = iw;
    *h = ih;
    return true;
}

// A gbm_surface of that size and the host's window surface on it. Mesa takes RENDERING alone; NVIDIA's GBM backend refuses that surface
// (EGL_BAD_ALLOC) unless SCANOUT is asked as well, so that is the second try. A 10-bit config without alpha gets the alpha variant's buffer
// first: the present cannot read an XR30/XB30 image back (virgl: an incomplete read framebuffer, RGB10 is not colour-renderable in GLES), and
// Mesa takes an A format for an X config (its GBM config check compares the RGB channels only).
// apklayer patch: on AMD and Intel (Mesa) the surface first gets the explicit tiled modifier the graphics HAL picks for a window of this size
// (apklayer_gfx_window_modifiers, probe-tested there: Mesa allocates the surface's buffers at the first draw, too late to fall back). A plain
// gbm_surface is implicit: iris makes it LINEAR on Arc, Meteor Lake and later, radeonsi tiled but exported as DRM_FORMAT_MOD_INVALID. No modifier,
// no gbm_surface_create_with_modifiers2 (Mesa < 21.3) or a refused surface: the plain calls below, as before. The first call is made by
// eglCreateWindowSurface outside any lock; a resize (under the window's) finds the HAL's list cached and only allocates the probe.
EGLSurface hostSurfaceOnGbm(EGLDisplay dpy, EGLConfig cfg, EGLint visual, uint32_t w, uint32_t h, void** gbmOut) {
    auto create = gbmFn<void* (*)(void*, uint32_t, uint32_t, uint32_t, uint32_t)>("gbm_surface_create");
    auto createWithModifiers = gbmFn<void* (*)(void*, uint32_t, uint32_t, uint32_t, const uint64_t*, unsigned, uint32_t)>("gbm_surface_create_with_modifiers2");
    auto destroy = gbmFn<void (*)(void*)>("gbm_surface_destroy");
    auto platformSurface = host<PFNEGLCREATEPLATFORMWINDOWSURFACEPROC>("eglCreatePlatformWindowSurface");
    std::vector<uint32_t> formats = {(uint32_t)visual};
    if (visual == DRM_FORMAT_XRGB2101010) formats.insert(formats.begin(), DRM_FORMAT_ARGB2101010);
    if (visual == DRM_FORMAT_XBGR2101010) formats.insert(formats.begin(), DRM_FORMAT_ABGR2101010);
    for (uint32_t format : formats) {
        uint64_t modifier = 0;
        if (createWithModifiers && apklayer_gfx_window_modifiers(gfx(), w, h, format, &modifier, 1) == 1) {
            void* gs = createWithModifiers(apklayer_gfx_gbm_device(gfx()), w, h, format, &modifier, 1, (1u << 2) | 1u /* RENDERING | SCANOUT */);
            EGLSurface surface = gs ? platformSurface(dpy, cfg, gs, nullptr) : EGL_NO_SURFACE;
            if (surface != EGL_NO_SURFACE) {
                ALOGI("host window surface %ux%u format 0x%x: modifier 0x%llx", w, h, format, (unsigned long long)modifier);
                *gbmOut = gs;
                return surface;
            }
            if (gs) destroy(gs);
            ALOGW("host window surface %ux%u format 0x%x with modifier 0x%llx refused: implicit layout", w, h, format, (unsigned long long)modifier);
        }
        for (uint32_t usage : {1u << 2 /* GBM_BO_USE_RENDERING */, (1u << 2) | 1u /* | GBM_BO_USE_SCANOUT */}) {
            void* gs = create(apklayer_gfx_gbm_device(gfx()), w, h, format, usage);
            if (!gs) continue;
            EGLSurface surface = platformSurface(dpy, cfg, gs, nullptr);
            if (surface != EGL_NO_SURFACE) { *gbmOut = gs; return surface; }
            destroy(gs);
        }
    }
    ALOGE("host window surface %ux%u format 0x%x failed: 0x%x", w, h, visual, host<EGLint (*)()>("eglGetError")());
    return EGL_NO_SURFACE;
}

// A gbm_surface and a host window surface of the Android window's size, stored in the Window (the old pair is the caller's).
bool attachHostSurface(Window* win) {
    uint32_t w, h;
    if (!windowSize(win->native, &w, &h)) return false;
    void* gs = nullptr;
    EGLSurface surface = hostSurfaceOnGbm(win->dpy, win->cfg, win->visual, w, h, &gs);
    if (surface == EGL_NO_SURFACE) return false;
    win->gbmSurface = gs;
    win->host = surface;
    win->width = w;
    win->height = h;
    return true;
}

// The window changed size: a new surface pair, the context moved over if this surface was current, the old pair destroyed.
void resizeWindow(Window* win) {
    EGLSurface oldHost = win->host;
    void* oldGbm = win->gbmSurface;
    uint32_t oldW = win->width, oldH = win->height;
    EGLDisplay cur = host<EGLDisplay (*)()>("eglGetCurrentDisplay")();
    EGLContext ctx = host<EGLContext (*)()>("eglGetCurrentContext")();
    bool wasDraw = host<EGLSurface (*)(EGLint)>("eglGetCurrentSurface")(EGL_DRAW) == oldHost;
    bool wasRead = host<EGLSurface (*)(EGLint)>("eglGetCurrentSurface")(EGL_READ) == oldHost;
    if (!attachHostSurface(win)) { win->host = oldHost; win->gbmSurface = oldGbm; win->width = oldW; win->height = oldH; return; }
    if (wasDraw || wasRead)
        host<PFNEGLMAKECURRENTPROC>("eglMakeCurrent")(cur, wasDraw ? win->host.load() : host<EGLSurface (*)(EGLint)>("eglGetCurrentSurface")(EGL_DRAW),
                                                      wasRead ? win->host.load() : host<EGLSurface (*)(EGLint)>("eglGetCurrentSurface")(EGL_READ), ctx);
    dropCache(*win);  // the old gbm buffers go with their surface
    if (win->attach) win->attach->surfaceGone(oldGbm);
    host<EGLBoolean (*)(EGLDisplay, EGLSurface)>("eglDestroySurface")(win->dpy, oldHost);
    gbmFn<void (*)(void*)>("gbm_surface_destroy")(oldGbm);
    ALOGI("window %p resized %ux%u -> %ux%u", win, oldW, oldH, win->width.load(), win->height.load());
}

EGLBoolean swapWindow(EGLDisplay dpy, EGLSurface surface, frame_pace* pace) {
    WindowRef ref = windowOf(surface);
    Window* win = ref.get();
    if (!win) return host<EGLBoolean (*)(EGLDisplay, EGLSurface)>("eglSwapBuffers")(dpy, surface);
    std::lock_guard<std::mutex> lock(win->lock);
    if (win->gone) return fail(EGL_BAD_SURFACE);
    if (!win->native) return EGL_TRUE;  // a pbuffer is never presented
    if (win->attach && !importForcedToFail()) win->attach->reclaim(win->gbmSurface);
    if (apklayer::pace::enabled()) frame_pace_swapping(&win->pace);
    EGLBoolean ok = host<EGLBoolean (*)(EGLDisplay, EGLSurface)>("eglSwapBuffers")(dpy, win->host);
    if (!ok) return ok;
    int end = apklayer::pace::enabled() ? gpuFence(dpy) : -1;
    EGLBoolean presented = presentToWindow(dpy, *win);
    if (apklayer::pace::enabled()) {
        apklayer::pace::presented(&win->pace, end);
        if (end >= 0) close(end);
        // the wait is the caller's, without the window's lock: a copy with a fence of its own, as another thread may destroy the window meanwhile
        if (win->pace.on && win->pace.fence >= 0) { *pace = win->pace; pace->fence = dup(win->pace.fence); }
    }
    uint32_t w, h;
    if (windowSize(win->native, &w, &h) && (w != win->width || h != win->height)) resizeWindow(win);
    return presented;
}

// apklayer patch: where the driver submits a frame's first GL work cannot be told, so the wait for the last frame's end (FramePace.h) is at the end of the swap
EGLBoolean pacedSwap(EGLDisplay dpy, EGLSurface surface) {
    frame_pace pace = FRAME_PACE_INIT;
    EGLBoolean ok = swapWindow(dpy, surface, &pace);
    if (!pace.on) return ok;
    frame_pace_wait(&pace);
    if (pace.fence >= 0) close(pace.fence);
    if (WindowRef win = windowOf(surface)) { std::lock_guard<std::mutex> lock(win->lock); win->pace.waited = 1; win->pace.idle = pace.idle; win->pace.slept = pace.slept; }
    return ok;
}

}  // namespace

int apklayer::egl::gpuFence(EGLDisplay dpy) {
    auto createSync = host<PFNEGLCREATESYNCKHRPROC>("eglCreateSyncKHR");
    auto dupFence = host<PFNEGLDUPNATIVEFENCEFDANDROIDPROC>("eglDupNativeFenceFDANDROID");
    // a software driver (llvmpipe/kms_swrast) has no native fences: asking raises EGL_BAD_ATTRIBUTE, which HWUI then reads as its own error
    static const bool native = [dpy] {  // this shim has one process-wide GBM display
        const char* ext = host<const char* (*)(EGLDisplay, EGLint)>("eglQueryString")(dpy, EGL_EXTENSIONS);
        return ext && strstr(ext, "EGL_ANDROID_native_fence_sync");
    }();
    EGLSyncKHR sync = native && createSync && dupFence ? createSync(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr) : EGL_NO_SYNC_KHR;
    int fd = -1;
    if (sync != EGL_NO_SYNC_KHR) {
        gl<void (*)()>("glFlush")();  // the fence fd exists once the sync is flushed
        fd = dupFence(dpy, sync);
        host<PFNEGLDESTROYSYNCKHRPROC>("eglDestroySyncKHR")(dpy, sync);
    }
    if (fd < 0) gl<void (*)()>("glFinish")();  // no native fence: finish the work here
    return fd;
}

EGLSurface apklayer::egl::hostSurface(EGLSurface s) {  // the host's surface behind one of ours (anything else, EGL_NO_SURFACE included, is the host's already)
    WindowRef w = windowOf(s);
    return w ? w->host.load() : s;
}

extern "C" {

EGLSurface eglCreateWindowSurface(EGLDisplay dpy, EGLConfig cfg, EGLNativeWindowType native, const EGLint* attribs) {
    auto* nw = reinterpret_cast<ANativeWindow*>(native);
    if (nw == nullptr || nw->common.magic != ANDROID_NATIVE_WINDOW_MAGIC) { tError = EGL_BAD_NATIVE_WINDOW; return EGL_NO_SURFACE; }
    // apklayer patch: the host's window surfaces cannot encode sRGB (Mesa's gbm platform answers EGL_BAD_MATCH for EGL_GL_COLORSPACE_SRGB on every
    // config) and the attribute list used to be ignored: a linear surface came back as the sRGB one that was asked for, and an engine in linear colour
    // space (Unity URP) wrote linear values to it unencoded (PGR's dark 3D scenes). The error the host gives, as the app's fallback expects it.
    for (; attribs && *attribs != EGL_NONE; attribs += 2)
        if (attribs[0] == 0x309D /* EGL_GL_COLORSPACE_KHR */ && attribs[1] != 0x308A /* EGL_GL_COLORSPACE_LINEAR_KHR */) { tError = EGL_BAD_MATCH; return EGL_NO_SURFACE; }
    auto* win = new Window{dpy, cfg, nw, nullptr, EGL_NO_SURFACE, 0, 0, 0};
    host<EGLBoolean (*)(EGLDisplay, EGLConfig, EGLint, EGLint*)>("eglGetConfigAttrib")(dpy, cfg, EGL_NATIVE_VISUAL_ID, &win->visual);
    // the Android side: connect as an EGL producer and ask for buffers the GPU renders to and SurfaceFlinger samples. Connected before the
    // size is read: Surface keeps its own copy of the window's default size, refreshed by connect and dequeueBuffer only, so a surface created
    // after a resize (a game's new window in surfaceCreated) read the old size until its first swap
    bool connected = native_window_api_connect(nw, kApiEgl) == 0;
    if (!attachHostSurface(win)) {
        if (connected) native_window_api_disconnect(nw, kApiEgl);
        delete win; tError = EGL_BAD_ALLOC; return EGL_NO_SURFACE;
    }
    // apklayer patch: EGL owns the window until eglDestroySurface. EGL10's
    // SurfaceTexture wrapper drops its temporary sp<Surface> after this call.
    nw->common.incRef(&nw->common);
    native_window_set_usage(nw, kUsageRender | kUsageTexture);
    int format = windowBufferFormat((uint32_t)win->visual);
    if (!format || native_window_set_buffers_format(nw, format) != 0)
        native_window_set_buffers_format(nw, HAL_PIXEL_FORMAT_RGBA_8888);
    win->attach = WindowAttach::create(nw);
    addWindow(win);
    ALOGI("window surface %p: %ux%u, gbm format 0x%x", win, win->width.load(), win->height.load(), win->visual);
    return win;
}

EGLBoolean eglSwapBuffers(EGLDisplay dpy, EGLSurface surface) { return pacedSwap(dpy, surface); }

// The swap interval of the current draw surface is the Android window's (interval 0 = the BufferQueue's async mode: frames are not held back
// for SurfaceFlinger's vsync, as with Android's own libEGL); the host's gbm surface has nothing to throttle.
EGLBoolean eglSwapInterval(EGLDisplay dpy, EGLint interval) {
    WindowRef w = windowOf(appSurface(host<EGLSurface (*)(EGLint)>("eglGetCurrentSurface")(EGL_DRAW)));
    if (!w) return host<EGLBoolean (*)(EGLDisplay, EGLint)>("eglSwapInterval")(dpy, interval);
    if (w->native && w->native->setSwapInterval) w->native->setSwapInterval(w->native, interval < 0 ? 0 : interval);
    // Interval 0 renders faster than SurfaceFlinger releases: all four gbm buffers are out and the swap would wait for a release. With room in
    // the queue for more buffers, that frame is dequeued as a copy target at once (presentToWindow) instead of blocking.
    if (w->native && interval <= 0) native_window_set_buffer_count(w->native, kAsyncBufferCount);
    return EGL_TRUE;
}

EGLBoolean eglPresentationTimeANDROID(EGLDisplay, EGLSurface surface, EGLnsecsANDROID time) {
    WindowRef w = windowOf(surface);
    if (!w) return fail(EGL_BAD_SURFACE);
    std::lock_guard<std::mutex> lock(w->lock);
    w->presentationTime = time;
    return EGL_TRUE;
}

EGLBoolean eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface surface, const EGLint*, EGLint) { return pacedSwap(dpy, surface); }
EGLBoolean eglSwapBuffersWithDamageEXT(EGLDisplay dpy, EGLSurface surface, const EGLint* rects, EGLint n) { return eglSwapBuffersWithDamageKHR(dpy, surface, rects, n); }  // GeckoView asks for the EXT name
// HWUI announces the frame's damage with it before drawing; every swap here presents the whole buffer, so there is nothing to tell the host
// (forwarding failed with EGL_BAD_SURFACE: the handle is ours, not the host's, and HWUI aborts on the failure)
EGLBoolean eglSetDamageRegionKHR(EGLDisplay, EGLSurface, EGLint*, EGLint) { return EGL_TRUE; }

EGLBoolean eglDestroySurface(EGLDisplay dpy, EGLSurface surface) {
    WindowRef w = windowOf(surface);
    if (!w) return host<EGLBoolean (*)(EGLDisplay, EGLSurface)>("eglDestroySurface")(dpy, surface);
    std::lock_guard<std::mutex> lock(w->lock);  // after a swap of it on another thread; released before w, its last reference perhaps
    if (w->gone) return fail(EGL_BAD_SURFACE);
    w->gone = true;
    {
        std::lock_guard<std::mutex> map(windowsLock);
        windows.erase(w.get());
    }
    if (w->native) native_window_api_disconnect(w->native, kApiEgl);
    delete w->attach;  // after the disconnect freed the queue's buffers
    if (w->native) w->native->common.decRef(&w->native->common);
    dropCache(*w);
    EGLBoolean ok = host<EGLBoolean (*)(EGLDisplay, EGLSurface)>("eglDestroySurface")(dpy, w->host);
    gbmFn<void (*)(void*)>("gbm_surface_destroy")(w->gbmSurface);
    frame_pace_end_all(&w->pace);
    return ok;
}

EGLSurface eglGetCurrentSurface(EGLint which) {
    return appSurface(host<EGLSurface (*)(EGLint)>("eglGetCurrentSurface")(which));
}

EGLBoolean eglQuerySurface(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint* value) {
    if (WindowRef w = windowOf(surface)) {
        if (attribute == EGL_WIDTH) { *value = w->width; return EGL_TRUE; }
        if (attribute == EGL_HEIGHT) { *value = w->height; return EGL_TRUE; }
        surface = w->host;
    }
    return host<EGLBoolean (*)(EGLDisplay, EGLSurface, EGLint, EGLint*)>("eglQuerySurface")(dpy, surface, attribute, value);
}

EGLBoolean eglSurfaceAttrib(EGLDisplay dpy, EGLSurface surface, EGLint attribute, EGLint value) {
    if (attribute == EGL_TIMESTAMPS_ANDROID) {  // SurfaceFlinger's frame events for this window (no effect on a pbuffer, as the spec says)
        ANativeWindow* nw = nativeOf(surface);
        return !nw || native_window_enable_frame_timestamps(nw, value != 0) == 0 ? EGL_TRUE : fail(EGL_BAD_SURFACE);
    }
    return host<EGLBoolean (*)(EGLDisplay, EGLSurface, EGLint, EGLint)>("eglSurfaceAttrib")(dpy, hostSurface(surface), attribute, value);
}

// EGL_ANDROID_get_frame_timestamps as Android's libEGL does it (egl_platform_entries.cpp): libgui's Surface keeps SurfaceFlinger's frame events.
// The display present time is offered only when SurfaceFlinger trusts the present fences (ours are PRESENT_FENCE_IS_NOT_RELIABLE: it says no).
EGLBoolean eglGetNextFrameIdANDROID(EGLDisplay, EGLSurface surface, EGLuint64KHR* frameId) {
    ANativeWindow* nw = nativeOf(surface);
    if (!nw) return fail(EGL_BAD_SURFACE);
    uint64_t id = 0;
    if (native_window_get_next_frame_id(nw, &id) != 0) return fail(EGL_NOT_INITIALIZED);
    *frameId = id;
    return EGL_TRUE;
}

EGLBoolean eglGetCompositorTimingANDROID(EGLDisplay, EGLSurface surface, EGLint n, const EGLint* names, EGLnsecsANDROID* values) {
    ANativeWindow* nw = nativeOf(surface);
    if (!nw) return fail(EGL_BAD_SURFACE);
    int64_t *deadline = nullptr, *interval = nullptr, *latency = nullptr;
    for (EGLint i = 0; i < n; i++) {
        switch (names[i]) {
            case EGL_COMPOSITE_DEADLINE_ANDROID: deadline = &values[i]; break;
            case EGL_COMPOSITE_INTERVAL_ANDROID: interval = &values[i]; break;
            case EGL_COMPOSITE_TO_PRESENT_LATENCY_ANDROID: latency = &values[i]; break;
            default: return fail(EGL_BAD_PARAMETER);
        }
    }
    int ret = native_window_get_compositor_timing(nw, deadline, interval, latency);
    return ret == 0 ? EGL_TRUE : fail(ret == -ENOSYS ? EGL_BAD_SURFACE : EGL_NOT_INITIALIZED);
}

EGLBoolean eglGetCompositorTimingSupportedANDROID(EGLDisplay, EGLSurface surface, EGLint name) {
    if (!nativeOf(surface)) return fail(EGL_BAD_SURFACE);
    return name == EGL_COMPOSITE_DEADLINE_ANDROID || name == EGL_COMPOSITE_INTERVAL_ANDROID || name == EGL_COMPOSITE_TO_PRESENT_LATENCY_ANDROID;
}

EGLBoolean eglGetFrameTimestampsANDROID(EGLDisplay, EGLSurface surface, EGLuint64KHR frameId, EGLint n, const EGLint* names, EGLnsecsANDROID* values) {
    ANativeWindow* nw = nativeOf(surface);
    if (!nw) return fail(EGL_BAD_SURFACE);
    int64_t *requested = nullptr, *acquire = nullptr, *latch = nullptr, *firstRefresh = nullptr, *lastRefresh = nullptr, *gpuDone = nullptr,
            *present = nullptr, *dequeueReady = nullptr, *release = nullptr;
    for (EGLint i = 0; i < n; i++) {
        switch (names[i]) {
            case EGL_REQUESTED_PRESENT_TIME_ANDROID: requested = &values[i]; break;
            case EGL_RENDERING_COMPLETE_TIME_ANDROID: acquire = &values[i]; break;
            case EGL_COMPOSITION_LATCH_TIME_ANDROID: latch = &values[i]; break;
            case EGL_FIRST_COMPOSITION_START_TIME_ANDROID: firstRefresh = &values[i]; break;
            case EGL_LAST_COMPOSITION_START_TIME_ANDROID: lastRefresh = &values[i]; break;
            case EGL_FIRST_COMPOSITION_GPU_FINISHED_TIME_ANDROID: gpuDone = &values[i]; break;
            case EGL_DISPLAY_PRESENT_TIME_ANDROID: present = &values[i]; break;
            case EGL_DEQUEUE_READY_TIME_ANDROID: dequeueReady = &values[i]; break;
            case EGL_READS_DONE_TIME_ANDROID: release = &values[i]; break;
            default: return fail(EGL_BAD_PARAMETER);
        }
    }
    int ret = native_window_get_frame_timestamps(nw, frameId, requested, acquire, latch, firstRefresh, lastRefresh, gpuDone, present,
                                                 dequeueReady, release);
    switch (ret) {
        case 0: return EGL_TRUE;
        case -ENOENT: return fail(EGL_BAD_ACCESS);  // not (or no longer) in the history
        case -ENOSYS: return fail(EGL_BAD_SURFACE);
        case -EINVAL: return fail(EGL_BAD_PARAMETER);
        default: return fail(EGL_NOT_INITIALIZED);
    }
}

EGLBoolean eglGetFrameTimestampSupportedANDROID(EGLDisplay, EGLSurface surface, EGLint name) {
    ANativeWindow* nw = nativeOf(surface);
    if (!nw) return fail(EGL_BAD_SURFACE);
    switch (name) {
        case EGL_COMPOSITE_DEADLINE_ANDROID: case EGL_COMPOSITE_INTERVAL_ANDROID: case EGL_COMPOSITE_TO_PRESENT_LATENCY_ANDROID:
        case EGL_REQUESTED_PRESENT_TIME_ANDROID: case EGL_RENDERING_COMPLETE_TIME_ANDROID: case EGL_COMPOSITION_LATCH_TIME_ANDROID:
        case EGL_FIRST_COMPOSITION_START_TIME_ANDROID: case EGL_LAST_COMPOSITION_START_TIME_ANDROID:
        case EGL_FIRST_COMPOSITION_GPU_FINISHED_TIME_ANDROID: case EGL_DEQUEUE_READY_TIME_ANDROID: case EGL_READS_DONE_TIME_ANDROID:
            return EGL_TRUE;
        case EGL_DISPLAY_PRESENT_TIME_ANDROID: {
            int value = 0;
            nw->query(nw, NATIVE_WINDOW_FRAME_TIMESTAMPS_SUPPORTS_PRESENT, &value);
            return value != 0;
        }
        default: return EGL_FALSE;
    }
}

EGLSurface eglCreatePbufferSurface(EGLDisplay dpy, EGLConfig cfg, const EGLint* attribs) {
    uint32_t w = 1, h = 1;
    for (; attribs && *attribs != EGL_NONE; attribs += 2) {
        if (attribs[0] == EGL_WIDTH) w = attribs[1];
        if (attribs[0] == EGL_HEIGHT) h = attribs[1];
    }
    auto* win = new Window{dpy, cfg, nullptr, nullptr, EGL_NO_SURFACE, 0, 0, 0};
    host<EGLBoolean (*)(EGLDisplay, EGLConfig, EGLint, EGLint*)>("eglGetConfigAttrib")(dpy, cfg, EGL_NATIVE_VISUAL_ID, &win->visual);
    void* gs = nullptr;
    EGLSurface surface = hostSurfaceOnGbm(dpy, cfg, win->visual, w, h, &gs);
    if (surface == EGL_NO_SURFACE) {
        delete win;
        tError = EGL_BAD_ALLOC;
        return EGL_NO_SURFACE;
    }
    win->gbmSurface = gs; win->host = surface; win->width = w; win->height = h;
    addWindow(win);
    return win;
}

EGLSurface eglCreatePlatformWindowSurface(EGLDisplay d, EGLConfig c, void* w, const EGLAttrib*) {
    return eglCreateWindowSurface(d, c, reinterpret_cast<EGLNativeWindowType>(w), nullptr);
}

}  // extern "C"
