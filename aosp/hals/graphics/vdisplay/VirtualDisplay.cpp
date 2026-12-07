// apklayer's virtual display sink (PLAN archive P7.1, "one display per app"): a SurfaceFlinger virtual display whose output surface is a
// BufferQueue this process consumes. SurfaceFlinger composes the app's layer stack on the GPU (RenderEngine, no HWC involved) into
// gralloc buffers; each finished buffer goes to apklayer-shell as a dmabuf through the host display HAL, zero copy, as the
// composer does for the primary display. Resizing the window resizes the virtual display (new default buffer size, new display
// size and projection); SurfaceFlinger and the app follow.
// Where the compositor has no subsurfaces (Lipstick) the shell's navigation bar is a layer of this display: the shell sends its pixels
// (apklayer_display_set_navbar_callback) and they go on top of the app's layer stack at the bottom edge, as SystemUI's bar window does.
// btload --main libapklayer_vdisplay.so <window title> <layer stack> <width> <height>
#define LOG_TAG "apklayer.vdisplay"

#include <gui/BufferItem.h>
#include <gui/BufferItemConsumer.h>
#include <gui/Surface.h>
#include <gui/SurfaceComposerClient.h>
#include <binder/IPCThreadState.h>
#include <binder/IServiceManager.h>
#include <binder/Parcel.h>
#include <binder/ProcessState.h>
#include <log/log.h>
#include <ui/GraphicBuffer.h>
#include <ui/Rect.h>

#include <cstdio>
#include <cstdlib>
#include <climits>
#include <cstring>
#include <ctime>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <map>

#include "apklayer/display.h"
#include "gralloc_handle.h"
#include "../../HostEnvironment.h"

using namespace android;
using namespace apklayer::gralloc;

namespace {

constexpr int kSlots = 8;

const char* hostEnv(const char* name) { return apklayer::hostGetenv(name); }
const bool kReleaseWakeAll = [] { const char* v = hostEnv("APKLAYER_VDISPLAY_RELEASE_WAKE"); return v && !strcmp(v, "all"); }();
// APKLAYER_VDISPLAY_TIMES=1: one stderr line per presented frame with the present thread's stages (CLOCK_MONOTONIC; the shell's t= lines
// use the same clock): where frames that SurfaceFlinger composed on its grid get bunched before the shell (display audit, item C)
// APKLAYER_VDISPLAY_FULL_DAMAGE=1: every frame damages the whole window (the composer's surface damage is not forwarded)
const bool kFullDamage = [] { const char* v = hostEnv("APKLAYER_VDISPLAY_FULL_DAMAGE"); return v && !strcmp(v, "1"); }();
// APKLAYER_VDISPLAY_DUMP=<dir>: every frame shown is written (slow: a check, not for timing) to <dir>/vdisplay-<stack>.rgba (RGBA, rows of width * 4 bytes, the
// size in <dir>/vdisplay-<stack>.size), as the shell gets it: a check of the pixels the window shows (screenshots compose again)
const char* const kDump = hostEnv("APKLAYER_VDISPLAY_DUMP");
const bool kTimes = [] { const char* v = hostEnv("APKLAYER_VDISPLAY_TIMES"); return v && !strcmp(v, "1"); }();
int64_t nowUs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return int64_t(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

class Sink : public ConsumerBase::FrameAvailableListener {
  public:
    ~Sink() override {
        if (mBarPx) munmap(mBarPx, mBarPxSize);
    }

    bool start(const char* title, uint32_t stack, uint32_t w, uint32_t h) {
        mStack = stack;
        mWidth = w;
        mHeight = h;
        // HW_RENDER too: with HAL virtual displays the composer's GPU copy writes the output buffers (and SurfaceFlinger's device frames would
        // otherwise get buffers made for HW_COMPOSER alone, not renderable on NVIDIA, and reallocate them at each switch to RenderEngine)
        auto [consumer, surface] = BufferItemConsumer::create(
            GraphicBuffer::USAGE_HW_COMPOSER | GraphicBuffer::USAGE_HW_TEXTURE | GraphicBuffer::USAGE_HW_RENDER, kSlots - 2);
        mConsumer = consumer;
        mSurface = surface;
        mConsumer->setName(String8("apklayer-vdisplay"));
        mConsumer->setDefaultBufferSize(w, h);
        mConsumer->setDefaultBufferFormat(PIXEL_FORMAT_RGBA_8888);
        mConsumer->setFrameAvailableListener(wp<ConsumerBase::FrameAvailableListener>::fromExisting(this));

        apklayer_display_callbacks cb = {};
        cb.user = this;
        cb.released = &Sink::onReleased;
        mDisplay = apklayer_display_open(title, w, h, &cb);
        if (mDisplay == nullptr) { ALOGE("cannot open the shell window (is apklayer-shell running?)"); return false; }

        enableHalVirtualDisplays();
        // A zero requested rate follows SurfaceFlinger's pacesetter as the active output changes.
        mToken = SurfaceComposerClient::createVirtualDisplay(std::string(title), /*isSecure=*/false);
        if (mToken == nullptr) { ALOGE("createVirtualDisplay failed"); return false; }
        applyDisplay(/*initial=*/true);
        // the display's token under a name, for `apklayer screenshot` (aosp/tools/screenshot.cpp: SurfaceFlinger's own captureDisplay of this display).
        // The entry outlives this process (its death link is SurfaceFlinger's); names are per-launch pids, so a stale one is never looked up
        std::string name = "apklayer.vdisplay." + std::to_string(stack);
        if (defaultServiceManager()->addService(String16(name.c_str()), mToken) != OK) ALOGW("cannot register %s (no screenshots)", name.c_str());
        ALOGI("virtual display \"%s\": layer stack %u, %ux%u", title, stack, w, h);
        // apklayer patch: only now, with the display existing; the shell's first (fitted) configure, if it came
        // meanwhile, is replayed here instead of being dropped (the display then kept the 720x1280 it opened at)
        apklayer_display_set_configure_callback(mDisplay, &Sink::onConfigure, this);
        apklayer_display_set_navbar_callback(mDisplay, &Sink::onNavbar, this);
        std::thread([this] { presentLoop(); }).detach();  // lives as long as the process (main joins the binder pool)
        return true;
    }

  private:
    // SurfaceFlinger composes HAL virtual displays through the composer, which copies a window that is one opaque full-size layer on the
    // GPU instead of RenderEngine's composition (composer/VirtualDisplays.h). Off by default in SurfaceFlinger: its debug transaction 1021
    // turns it on (for every virtual display made afterwards; it runs before this process's createVirtualDisplay on SurfaceFlinger's main
    // thread). APKLAYER_VDS_DEVICE=0: not asked, SurfaceFlinger composes every window with RenderEngine as before.
    static void enableHalVirtualDisplays() {
        const char* v = hostEnv("APKLAYER_VDS_DEVICE");
        if (v && !strcmp(v, "0")) return;
        sp<IBinder> sf = defaultServiceManager()->checkService(String16("SurfaceFlinger"));
        if (sf == nullptr) return;
        Parcel data, reply;
        data.writeInterfaceToken(String16("android.ui.ISurfaceComposer"));
        data.writeInt32(1);
        status_t st = sf->transact(1021, data, &reply);
        if (st != NO_ERROR) ALOGW("SurfaceFlinger refused HAL virtual displays (%d): RenderEngine composes this window", st);
    }

    // The composer's note on an output buffer (gralloc_handle.h vds*): the frame's damage, or that it holds no frame. nullptr: none.
    SharedMetadata* metadataOf(const sp<GraphicBuffer>& gb) {
        auto it = mMeta.find(gb->getId());
        if (it != mMeta.end()) return it->second;
        if (mMeta.size() >= 16) {  // a resize replaced the buffers
            for (auto& [id, m] : mMeta) if (m) unmapMetadata(m);
            mMeta.clear();
        }
        return mMeta[gb->getId()] = mapMetadata(gb->handle);
    }

    void applyDisplay(bool initial = false) {
        SurfaceComposerClient::Transaction t;
        if (initial) {
            t.setDisplaySurface(mToken, mSurface);
            t.setDisplayLayerStack(mToken, ui::LayerStack::fromValue(mStack));
        }
        t.setDisplaySize(mToken, mWidth, mHeight);
        // apklayer patch: a turned app (a phone showing an orientation it is not held in) is composed rotated into the window's shape, as a
        // phone's display rotates (WindowManager's setDisplayProjection): the layer stack has the app's (swapped) size
        // a turned stack shows the bar's strip too, on the side that is the panel's bottom: after the app (90, app x = panel y) or before it (270,
        // the stack's rectangle starts a bar's thickness left of 0); the app has the stack less the bar
        int32_t bar = mBarShown ? mBarH : 0, left = mTurn == 270 ? -bar : 0;
        Rect stack = mTurn ? Rect(left, 0, left + static_cast<int32_t>(mHeight), static_cast<int32_t>(mWidth)) : Rect(mWidth, mHeight);
        Rect frame = mTurn ? Rect(mHeight, mWidth) : Rect(mWidth, mHeight);
        t.setDisplayProjection(mToken, mTurn == 90 ? ui::ROTATION_90 : mTurn == 270 ? ui::ROTATION_270 : ui::ROTATION_0, stack, frame);
        if (mBar != nullptr) {
            if (mBarShown && mBarGb != nullptr && mBarBufferTurn != mTurn) {
                if (auto gb = buildBar(); gb != nullptr) {
                    mBarGb = gb;
                    mBarBufferTurn = mTurn;
                    t.setBuffer(mBar, gb);
                }
            }
            placeBar(t);
        }
        // Resizing runs on the socket reader, which also handles Wayland buffer releases.
        t.apply(/*synchronous=*/initial);
    }

    // where the bar's layer sits in the layer stack: the bottom edge, or turned the side of the panel's bottom
    void placeBar(SurfaceComposerClient::Transaction& t) {
        float x = 0, y = static_cast<float>(mHeight) - mBarH;
        if (mTurn == 90) { x = static_cast<float>(mHeight) - mBarH; y = 0; }
        else if (mTurn == 270) { x = -static_cast<float>(mBarH); y = 0; }
        t.setPosition(mBar, x, y);
    }

    // the bar's pixels (kept as the shell sent them: the panel's frame) as a buffer of the stack's frame: turned 90 the stack is turned clockwise
    // onto the panel, so the strip is turned back counter-clockwise (R(x, y) = B(W - 1 - y, x)); 270 the other way (R(x, y) = B(y, h - 1 - x))
    sp<GraphicBuffer> buildBar() {
        int32_t w = mBarImgW, h = mBarH, rw = mTurn ? h : w, rh = mTurn ? w : h;
        auto gb = sp<GraphicBuffer>::make(rw, rh, PIXEL_FORMAT_RGBA_8888, 1,
                                          GraphicBuffer::USAGE_SW_WRITE_OFTEN | GraphicBuffer::USAGE_HW_TEXTURE | GraphicBuffer::USAGE_HW_COMPOSER,
                                          "apklayer-navbar");
        void* dst = nullptr;
        if (gb->initCheck() != OK || gb->lock(GraphicBuffer::USAGE_SW_WRITE_OFTEN, &dst) != OK) {
            ALOGE("navigation bar: no %dx%d buffer", rw, rh);
            return nullptr;
        }
        for (int32_t y = 0; y < rh; y++) {  // XRGB8888 (bytes B G R X) -> RGBA_8888 (R G B A), opaque
            uint8_t* d = static_cast<uint8_t*>(dst) + static_cast<size_t>(y) * gb->getStride() * 4;
            for (int32_t x = 0; x < rw; x++, d += 4) {
                int32_t bx = x, by = y;
                if (mTurn == 90) { bx = w - 1 - y; by = x; }
                else if (mTurn == 270) { bx = y; by = h - 1 - x; }
                const uint8_t* s = static_cast<const uint8_t*>(mBarPx) + (static_cast<size_t>(by) * w + bx) * 4;
                d[0] = s[2]; d[1] = s[1]; d[2] = s[0]; d[3] = 0xff;
            }
        }
        gb->unlock();
        return gb;
    }

    // Keep the shell's navigation-bar memfd mapped so rebuilding the overlay can read it directly.
    static void onNavbar(void* user, int fd, int32_t w, int32_t h) {
        auto* self = static_cast<Sink*>(user);
        std::lock_guard<std::mutex> lock(self->mLock);
        SurfaceComposerClient::Transaction t;
        if (fd < 0 || w <= 0 || h <= 0) {
            if (fd >= 0) close(fd);
            if (self->mBar != nullptr) t.hide(self->mBar).apply();
            if (self->mBarShown) { self->mBarShown = false; if (self->mTurn == 270) self->applyDisplay(); }
            return;
        }
        uint64_t len = static_cast<uint64_t>(w) * h * 4;
        struct stat st;
        if (len > SIZE_MAX || fstat(fd, &st) != 0 || st.st_size < 0 || static_cast<uint64_t>(st.st_size) < len) {
            close(fd);
            return;
        }
        void* px = mmap(nullptr, static_cast<size_t>(len), PROT_READ, MAP_SHARED, fd, 0);
        close(fd);
        if (px == MAP_FAILED) return;
        if (self->mBarPx) munmap(self->mBarPx, self->mBarPxSize);
        self->mBarPx = px;
        self->mBarPxSize = static_cast<size_t>(len);
        bool turnedShape = self->mBarShown != true || self->mBarImgW != w || self->mBarH != h;
        self->mBarImgW = w;
        self->mBarH = h;
        self->mBarShown = true;
        self->mBarBufferTurn = -1;  // a failed allocation leaves the previous overlay in use
        auto gb = self->buildBar();
        if (gb == nullptr) return;
        self->mBarGb = gb;
        self->mBarBufferTurn = self->mTurn;
        if (self->mBar == nullptr) {
            self->mBar = SurfaceComposerClient::getDefault()->createSurface(String8("apklayer-navbar"), w, h, PIXEL_FORMAT_RGBA_8888,
                                                                            ISurfaceComposerClient::eFXSurfaceBufferState);
            if (self->mBar == nullptr) { ALOGE("navigation bar: createSurface failed"); return; }
            t.setLayerStack(self->mBar, ui::LayerStack::fromValue(self->mStack));
            t.setLayer(self->mBar, INT_MAX);  // over every window of the app
            t.setFlags(self->mBar, layer_state_t::eLayerOpaque, layer_state_t::eLayerOpaque);
            ALOGI("navigation bar layer %dx%d", w, h);
        }
        self->placeBar(t);
        t.setBuffer(self->mBar, gb);
        if (self->mFramed) t.show(self->mBar);
        else t.hide(self->mBar);  // shown with the app's first frame (presentLoop): the shell's splash stays until then
        t.apply();
        if (self->mTurn == 270 && turnedShape) self->applyDisplay();  // the stack's rectangle follows the bar's thickness
    }

    // a finished frame of the virtual display: SurfaceFlinger's queueBuffer (a binder call into this process) only wakes the present thread,
    // which waits for the composition's fence and hands the frame over; the fence wait no longer holds SurfaceFlinger's composition up
    void onFrameAvailable(const BufferItem&) override {
        std::lock_guard<std::mutex> lock(mQueueLock);
        mQueued++;
        if (kTimes) mQueuedUs = nowUs();
        mQueueCv.notify_one();
    }

    void presentLoop() {
        for (;;) {
            int64_t queuedUs = 0, wokeUs = 0;
            {
                std::unique_lock<std::mutex> lock(mQueueLock);
                mQueueCv.wait(lock, [this] { return mQueued > 0; });
                mQueued--;
                if (kTimes) { queuedUs = mQueuedUs; wokeUs = nowUs(); }
            }
            BufferItem item;
            status_t acquired;
            {
                std::lock_guard<std::mutex> lock(mLock);
                // The default also waits for the fence. Do that once, outside the release callback's lock.
                acquired = mConsumer->acquireBuffer(&item, 0, /*waitForFence=*/false);
            }
            if (acquired == INVALID_OPERATION && mAcquireRetries < 200) {
                // apklayer patch: "max acquired buffer count reached" (the shell has not given enough frames back yet, e.g. during a start-up burst). The frame
                // stays queued, and nothing else would wake this loop for it when the app goes idle after the burst: the last frame was never shown (a window
                // frozen on an older picture; AIDA64 with the neural filter under load). Put the wake-up back and wait for a release (onReleased) or 25 ms.
                mAcquireRetries++;
                std::unique_lock<std::mutex> lock(mQueueLock);
                mQueued++;
                uint64_t gen = mReleaseGen;
                mQueueCv.wait_for(lock, std::chrono::milliseconds(25), [&] { return mReleaseGen != gen; });
                continue;
            }
            mAcquireRetries = 0;
            if (acquired != OK) continue;
            {
                std::lock_guard<std::mutex> lock(mLock);
                // Return pre-resize frames with their acquire fence so the producer can reuse them
                // when ready. There is no need to wait on the GPU for a frame we won't display.
                const auto& buffer = item.mGraphicBuffer;
                if (buffer == nullptr || buffer->getWidth() != mWidth || buffer->getHeight() != mHeight) {
                    mConsumer->releaseBuffer(item, item.mFence);
                    continue;
                }
            }
            const int64_t acquiredUs = kTimes ? nowUs() : 0;
            status_t fenceStatus = item.mFence != nullptr ? item.mFence->waitForever("apklayer-vdisplay") : OK;
            const int64_t fencedUs = kTimes ? nowUs() : 0;
            std::lock_guard<std::mutex> lock(mLock);
            if (fenceStatus != OK) {
                mConsumer->releaseBuffer(item, item.mFence);
                continue;
            }
            present(item);
            if (kTimes) {  // queued: SurfaceFlinger's last queueBuffer (onFrameAvailable); the others in us after it
                const int64_t presentedUs = nowUs();
                fprintf(stderr, "[vdisplay] t=%lld.%06lld frame %llu queued +0 woke +%lld acquired +%lld fenced +%lld presented +%lld\n",
                        static_cast<long long>(queuedUs / 1000000 % 1000), static_cast<long long>(queuedUs % 1000000),
                        static_cast<unsigned long long>(item.mFrameNumber), static_cast<long long>(wokeUs - queuedUs),
                        static_cast<long long>(acquiredUs - queuedUs), static_cast<long long>(fencedUs - queuedUs),
                        static_cast<long long>(presentedUs - queuedUs));
            }
            if (!mFramed) {  // the app's first frame (no other layer is shown before it): the bar joins from the next one
                mFramed = true;
                if (mBar != nullptr) SurfaceComposerClient::Transaction().show(mBar).apply();
            }
        }
    }

    void present(BufferItem& item) {  // mLock held
        HandleData d;
        if (item.mGraphicBuffer == nullptr) { mConsumer->releaseBuffer(item); return; }
        if (!decode(item.mGraphicBuffer->handle, &d)) return presentDevice(item);
        // An old-size frame can arrive after configure. Never let it change the
        // shell's geometry back to the size we just left.
        if (d.width != mWidth || d.height != mHeight) {
            mConsumer->releaseBuffer(item);
            return;
        }
        int32_t damage[4] = {0, 0, 0, 0};
        if (SharedMetadata* m = metadataOf(item.mGraphicBuffer); m && m->vdsSeq) {
            const uint32_t seq = m->vdsSeq, flags = m->vdsFlags;
            if (flags & kVdsSkip) { mConsumer->releaseBuffer(item); return; }
            // the composer's damage is against the frame before: only when vdisplay showed that one (no frame dropped in between)
            if ((flags & kVdsDamage) && seq == mLastSeq + 1 && !kFullDamage) memcpy(damage, m->vdsDamage, sizeof damage);
            mLastSeq = seq;
        }
        int slot = slotFor(d.id);
        if (slot < 0) { mConsumer->releaseBuffer(item); mLastSeq = 0; return; }  // every slot is still on screen: drop this frame
        const native_handle_t* h = item.mGraphicBuffer->handle;
        apklayer_gfx_buffer b = {};
        b.width = d.width;
        b.height = d.height;
        b.fourcc = d.fourcc;
        b.modifier = d.modifier;
        b.num_planes = d.numPlanes;
        b.packed = d.packed;
        b.alloc_fourcc = d.allocFourcc;
        b.alloc_width = d.allocWidth;
        b.alloc_height = d.allocHeight;
        for (int i = 0; i < APKLAYER_GFX_MAX_PLANES; i++) b.fd[i] = i < static_cast<int>(d.numPlanes) ? h->data[i] : -1;
        for (uint32_t i = 0; i < d.numPlanes; i++) { b.stride[i] = d.stride[i]; b.offset[i] = d.offset[i]; }
        if (apklayer_display_present(mDisplay, slot, &b, damage) != 0) { mConsumer->releaseBuffer(item); mLastSeq = 0; return; }
        if (kDump) dump(item.mGraphicBuffer);
        if (mHeld[slot].mGraphicBuffer != nullptr) mConsumer->releaseBuffer(mHeld[slot]);  // the one it replaces on that slot
        mHeld[slot] = item;
        mBusy[slot] = true;
    }

    void dump(const sp<GraphicBuffer>& gb) {
        void* px = nullptr;
        if (gb->lock(GraphicBuffer::USAGE_SW_READ_OFTEN, &px) != OK) return;
        const std::string base = std::string(kDump) + "/vdisplay-" + std::to_string(mStack);
        if (FILE* f = fopen((base + ".tmp").c_str(), "wb")) {
            for (uint32_t y = 0; y < gb->getHeight(); y++) fwrite(static_cast<uint8_t*>(px) + static_cast<size_t>(y) * gb->getStride() * 4, 4, gb->getWidth(), f);
            fclose(f);
            rename((base + ".tmp").c_str(), (base + ".rgba").c_str());
            if (FILE* s = fopen((base + ".size").c_str(), "w")) { fprintf(s, "%u %u\n", gb->getWidth(), gb->getHeight()); fclose(s); }
        }
        gb->unlock();
    }

    // A buffer of the device's own gralloc (a Halium device, docs/HALIUM.md: graphics provider "device"): its native_handle goes to the
    // shell as it is, which hands it to the compositor through android_wlegl.
    void presentDevice(BufferItem& item) {
        const sp<GraphicBuffer>& gb = item.mGraphicBuffer;
        if (gb->getWidth() != mWidth || gb->getHeight() != mHeight) { mConsumer->releaseBuffer(item); return; }
        int slot = slotFor(gb->getId());
        if (slot < 0) { mConsumer->releaseBuffer(item); return; }
        const native_handle_t* h = gb->handle;
        apklayer_native_buffer nb{gb->getWidth(), gb->getHeight(), gb->getStride(), static_cast<uint32_t>(gb->getPixelFormat()),
                                  gb->getUsage(), h->numFds, h->data, h->numInts, h->data + h->numFds};
        int32_t damage[4] = {0, 0, 0, 0};
        if (apklayer_display_present_native(mDisplay, slot, &nb, damage) != 0) { mConsumer->releaseBuffer(item); return; }
        if (mHeld[slot].mGraphicBuffer != nullptr) mConsumer->releaseBuffer(mHeld[slot]);
        mHeld[slot] = item;
        mBusy[slot] = true;
    }

    // Keep released Wayland imports available for the next use of the same Android buffer.
    // Use every slot before replacing the oldest released import.
    int slotFor(uint64_t id) {
        int unused = -1, oldest = -1;
        for (int s = 0; s < kSlots; s++) {
            if (!mUsed[s]) {
                if (unused < 0) unused = s;
            } else if (mIdOf[s] == id) {
                mLastUsed[s] = ++mSlotClock;
                return s;
            } else if (!mBusy[s] && (oldest < 0 || mLastUsed[s] < mLastUsed[oldest])) {
                oldest = s;
            }
        }
        int slot = unused >= 0 ? unused : oldest;
        if (slot < 0) return -1;
        if (mUsed[slot]) apklayer_display_invalidate_slot(mDisplay, slot);
        mUsed[slot] = true;
        mIdOf[slot] = id;
        mLastUsed[slot] = ++mSlotClock;
        return slot;
    }

    static void onReleased(void* user, int slot) {
        auto* self = static_cast<Sink*>(user);
        std::lock_guard<std::mutex> lock(self->mLock);
        if (slot < 0 || slot >= kSlots) return;
        // apklayer patch: wl_buffer.release ends the consumer's ownership too.
        // Keeping old buffers acquired until their slot is replaced prevents the
        // producer from recycling them, especially when a resize reallocates them.
        if (self->mHeld[slot].mGraphicBuffer != nullptr) {
            self->mConsumer->releaseBuffer(self->mHeld[slot]);
            self->mHeld[slot] = BufferItem();
        }
        self->mBusy[slot] = false;
        {
            std::lock_guard<std::mutex> ql(self->mQueueLock);
            self->mReleaseGen++;
            // apklayer patch: only the acquire-retry wait (mQueued put back) needs a release; an idle present thread waits for a frame, and
            // waking it at every wl_buffer.release cost one futex wake and one context switch per frame for nothing.
            // APKLAYER_VDISPLAY_RELEASE_WAKE=all: every release wakes it (as before)
            if (self->mQueued > 0 || kReleaseWakeAll) self->mQueueCv.notify_one();
        }
    }

    // the window changed size or turn: the display follows
    static void onConfigure(void* user, int32_t width, int32_t height, int32_t scalePercent, int32_t turn) {
        auto* self = static_cast<Sink*>(user);
        uint32_t w = static_cast<uint32_t>(width * scalePercent / 100), h = static_cast<uint32_t>(height * scalePercent / 100);
        std::lock_guard<std::mutex> lock(self->mLock);
        if (w == 0 || h == 0 || (w == self->mWidth && h == self->mHeight && turn == self->mTurn) || self->mToken == nullptr) return;
        ALOGI("window resized: virtual display %ux%u -> %ux%u, turned %d", self->mWidth, self->mHeight, w, h, turn);
        self->mWidth = w;
        self->mHeight = h;
        self->mTurn = turn;
        self->mConsumer->setDefaultBufferSize(w, h);
        self->applyDisplay();
    }

    sp<BufferItemConsumer> mConsumer;
    sp<Surface> mSurface;
    sp<IBinder> mToken;
    sp<SurfaceControl> mBar;  // the navigation bar's layer, once the shell sent one
    sp<GraphicBuffer> mBarGb;
    void* mBarPx = nullptr;  // read-only mapping of the original XRGB8888 pixels
    size_t mBarPxSize = 0;
    int32_t mBarBufferTurn = 0;
    int32_t mBarH = 0, mBarImgW = 0;
    bool mBarShown = false;
    bool mFramed = false;  // the display presented a frame: until then the bar stays hidden, or its layer alone makes the first frame (no splash)
    apklayer_display* mDisplay = nullptr;
    std::mutex mLock;
    std::mutex mQueueLock;  // frames SurfaceFlinger queued that the present thread has not acquired yet
    std::condition_variable mQueueCv;
    int mQueued = 0;
    int64_t mQueuedUs = 0;     // APKLAYER_VDISPLAY_TIMES: when SurfaceFlinger last queued a frame
    uint64_t mReleaseGen = 0;  // bumped by onReleased: the present loop retries a refused acquire after it
    int mAcquireRetries = 0;
    uint32_t mStack = 0, mWidth = 0, mHeight = 0;
    int32_t mTurn = 0;  // degrees the app's layer stack is turned in the window (onConfigure)
    BufferItem mHeld[kSlots];
    std::map<uint64_t, SharedMetadata*> mMeta;  // output buffers' metadata pages, by buffer id
    uint32_t mLastSeq = 0;                       // the composer's frame number of the last frame shown
    bool mUsed[kSlots] = {}, mBusy[kSlots] = {};
    uint64_t mIdOf[kSlots] = {};
    uint64_t mLastUsed[kSlots] = {}, mSlotClock = 0;
};

}  // namespace

extern "C" int main(int argc, char** argv) {
    if (argc < 5) { fprintf(stderr, "usage: vdisplay <window title> <layer stack> <width> <height>\n"); return 2; }
    ProcessState::self()->startThreadPool();
    sp<Sink> sink = sp<Sink>::make();
    if (!sink->start(argv[1], static_cast<uint32_t>(atoi(argv[2])), static_cast<uint32_t>(atoi(argv[3])), static_cast<uint32_t>(atoi(argv[4])))) return 1;
    IPCThreadState::self()->joinThreadPool();
    return 0;
}
