// android.hardware.graphics.composer3 for apklayer: a HWC with ONE physical display (headless) and the apps' windows as virtual displays
// (VirtualDisplays.h: a window that is one opaque full-size layer is a GPU copy of it, no RenderEngine). Every layer of the primary is
// client composition: SurfaceFlinger composites on the GPU (RenderEngine), the finished client-target buffer is a dmabuf that
// goes to the compositor through the host display HAL (bridge/hals/graphics/display.h), zero copy. Vsync is a timeline phase-locked
// to the compositor's real frame callbacks (VsyncTimeline.h); it pauses while SurfaceFlinger presents nothing.
#define LOG_TAG "apklayer.composer"

#include "../../HostEnvironment.h"
#include <cerrno>
#include <cstring>
#include <aidl/android/hardware/graphics/composer3/BnComposer.h>
#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <android-base/logging.h>
#include <android/binder_manager.h>
#include <android/binder_process.h>
#include <log/log.h>
#include <poll.h>
#include <sys/eventfd.h>

#include <atomic>
#include <map>
#include <mutex>
#include <vector>

#include "apklayer/display.h"
#include "PresentFence.h"
#include "RefreshHotplug.h"
#include "VirtualDisplays.h"
#include "VsyncTimeline.h"
#include "gralloc_handle.h"

using namespace aidl::android::hardware::graphics::composer3;
using aidl::android::hardware::graphics::common::Dataspace;
using aidl::android::hardware::graphics::common::PixelFormat;
using ::ndk::ScopedAStatus;
using ::ndk::ScopedFileDescriptor;
using namespace apklayer::gralloc;

namespace {

constexpr int64_t kDisplay = 0;
constexpr int kMaxSlots = 8;

ScopedAStatus error(int32_t e) { return ScopedAStatus::fromServiceSpecificError(e); }
constexpr int32_t kBadDisplay = IComposerClient::EX_BAD_DISPLAY, kBadLayer = IComposerClient::EX_BAD_LAYER,
                  kUnsupported = IComposerClient::EX_UNSUPPORTED, kBadConfig = IComposerClient::EX_BAD_CONFIG;

int envInt(const char* name, int fallback) {
    const char* v = apklayer::hostGetenv(name);
    return v ? atoi(v) : fallback;
}

class Client : public BnComposerClient {
  public:
    Client() {
        mWidth = envInt("APKLAYER_DISPLAY_WIDTH", 720);
        mHeight = envInt("APKLAYER_DISPLAY_HEIGHT", 1280);
        mDpi = envInt("APKLAYER_DISPLAY_DPI", 320);
        apklayer_display_callbacks cb = {this, &Client::onVsyncStatic, &Client::onRefreshStatic, &Client::onReleasedStatic};
        mVds.mFences = [this] { return mFences.presented(); };
        mDisplay = apklayer_display_open_headless("apklayer", &cb);
        LOG_ALWAYS_FATAL_IF(mDisplay == nullptr, "cannot open the display (is apklayer-shell running?)");
        mPeriodNs = mRefreshMhz ? 1000000000000LL / mRefreshMhz : 16666667;
        mTimeline = std::make_unique<apklayer::composer::VsyncTimeline>(
            mPeriodNs, [this](int64_t ts, int64_t period, bool settling) { onTick(ts, period, settling); },
            [this] { apklayer_display_request_vsync(mDisplay); });
    }
    ~Client() override { mTimeline.reset(); apklayer_display_close(mDisplay); }

    // ---- display description ----
    ScopedAStatus getActiveConfig(int64_t d, int32_t* out) override { if (d != kDisplay) return error(kBadDisplay); *out = 0; return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayConfigs(int64_t d, std::vector<int32_t>* out) override { if (d != kDisplay) return error(kBadDisplay); *out = {0}; return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayAttribute(int64_t d, int32_t config, DisplayAttribute attr, int32_t* out) override {
        if (d != kDisplay) return error(kBadDisplay);
        if (config != 0) return error(kBadConfig);
        switch (attr) {
            case DisplayAttribute::WIDTH: *out = mWidth; break;
            case DisplayAttribute::HEIGHT: *out = mHeight; break;
            case DisplayAttribute::VSYNC_PERIOD: *out = configPeriod(); break;
            case DisplayAttribute::DPI_X: case DisplayAttribute::DPI_Y: *out = mDpi * 1000; break;
            case DisplayAttribute::CONFIG_GROUP: *out = 0; break;
            default: return error(kUnsupported);
        }
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayConfigurations(int64_t d, int32_t, std::vector<DisplayConfiguration>* out) override {
        if (d != kDisplay) return error(kBadDisplay);
        DisplayConfiguration c;
        c.configId = 0;
        c.width = mWidth;
        c.height = mHeight;
        c.dpi = DisplayConfiguration::Dpi{static_cast<float>(mDpi), static_cast<float>(mDpi)};
        c.configGroup = 0;
        c.vsyncPeriod = configPeriod();
        out->push_back(c);
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayVsyncPeriod(int64_t d, int32_t* out) override { if (d != kDisplay) return error(kBadDisplay); *out = static_cast<int32_t>(mPeriodNs); return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayName(int64_t, std::string* out) override { *out = "apklayer"; return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayConnectionType(int64_t, DisplayConnectionType* out) override { *out = DisplayConnectionType::INTERNAL; return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayIdentificationData(int64_t, DisplayIdentification* out) override { out->port = 0; return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayCapabilities(int64_t, std::vector<DisplayCapability>* out) override { out->clear(); return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayPhysicalOrientation(int64_t, aidl::android::hardware::graphics::common::Transform* out) override {
        *out = aidl::android::hardware::graphics::common::Transform::NONE;
        return ScopedAStatus::ok();
    }
    ScopedAStatus getColorModes(int64_t, std::vector<ColorMode>* out) override { *out = {ColorMode::NATIVE}; return ScopedAStatus::ok(); }
    ScopedAStatus getRenderIntents(int64_t, ColorMode, std::vector<RenderIntent>* out) override { *out = {RenderIntent::COLORIMETRIC}; return ScopedAStatus::ok(); }
    ScopedAStatus setColorMode(int64_t, ColorMode, RenderIntent) override { return ScopedAStatus::ok(); }
    ScopedAStatus getSupportedContentTypes(int64_t, std::vector<ContentType>* out) override { out->clear(); return ScopedAStatus::ok(); }
    ScopedAStatus setContentType(int64_t, ContentType) override { return ScopedAStatus::ok(); }
    ScopedAStatus getHdrCapabilities(int64_t, HdrCapabilities* out) override { *out = {}; return ScopedAStatus::ok(); }
    ScopedAStatus getOverlaySupport(OverlayProperties* out) override { *out = {}; return ScopedAStatus::ok(); }
    ScopedAStatus getDataspaceSaturationMatrix(Dataspace, std::vector<float>* out) override {
        *out = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        return ScopedAStatus::ok();
    }
    ScopedAStatus getDisplayDecorationSupport(int64_t, std::optional<aidl::android::hardware::graphics::common::DisplayDecorationSupport>* out) override {
        out->reset();
        return ScopedAStatus::ok();
    }
    ScopedAStatus getPerFrameMetadataKeys(int64_t, std::vector<PerFrameMetadataKey>* out) override { out->clear(); return ScopedAStatus::ok(); }
    ScopedAStatus getDisplayedContentSample(int64_t, int64_t, int64_t, DisplayContentSample*) override { return error(kUnsupported); }
    ScopedAStatus getDisplayedContentSamplingAttributes(int64_t, DisplayContentSamplingAttributes*) override { return error(kUnsupported); }
    ScopedAStatus setDisplayedContentSamplingEnabled(int64_t, bool, FormatColorComponent, int64_t) override { return error(kUnsupported); }
    ScopedAStatus getReadbackBufferAttributes(int64_t, ReadbackBufferAttributes*) override { return error(kUnsupported); }
    ScopedAStatus getReadbackBufferFence(int64_t, ScopedFileDescriptor*) override { return error(kUnsupported); }
    ScopedAStatus setReadbackBuffer(int64_t, const aidl::android::hardware::common::NativeHandle&, const ScopedFileDescriptor&) override { return error(kUnsupported); }

    // ---- configuration and state ----
    ScopedAStatus setActiveConfig(int64_t, int32_t config) override { return config == 0 ? ScopedAStatus::ok() : error(kBadConfig); }
    ScopedAStatus setActiveConfigWithConstraints(int64_t, int32_t, const VsyncPeriodChangeConstraints&, VsyncPeriodChangeTimeline*) override { return error(kUnsupported); }
    ScopedAStatus setBootDisplayConfig(int64_t, int32_t) override { return error(kUnsupported); }
    ScopedAStatus clearBootDisplayConfig(int64_t) override { return error(kUnsupported); }
    ScopedAStatus getPreferredBootDisplayConfig(int64_t, int32_t* out) override { *out = 0; return ScopedAStatus::ok(); }
    ScopedAStatus setAutoLowLatencyMode(int64_t, bool) override { return error(kUnsupported); }
    ScopedAStatus setPowerMode(int64_t d, PowerMode) override { return known(d) ? ScopedAStatus::ok() : error(kBadDisplay); }
    ScopedAStatus setIdleTimerEnabled(int64_t, int32_t) override { return error(kUnsupported); }
    ScopedAStatus setRefreshRateChangedCallbackDebugEnabled(int64_t, bool) override { return error(kUnsupported); }
    ScopedAStatus setClientTargetSlotCount(int64_t d, int32_t) override { return known(d) ? ScopedAStatus::ok() : error(kBadDisplay); }
    // the apps' windows (VirtualDisplays.h)
    ScopedAStatus getMaxVirtualDisplayCount(int32_t* out) override { *out = mVds.maxCount(); return ScopedAStatus::ok(); }
    ScopedAStatus createVirtualDisplay(int32_t w, int32_t h, PixelFormat, int32_t, VirtualDisplay* out) override {
        std::lock_guard<std::mutex> l(mLock);
        const int64_t id = mVds.create(w, h);
        if (id < 0) return error(IComposerClient::EX_NO_RESOURCES);
        out->display = id;
        out->format = PixelFormat::RGBA_8888;
        return ScopedAStatus::ok();
    }
    ScopedAStatus destroyVirtualDisplay(int64_t d) override {
        std::lock_guard<std::mutex> l(mLock);
        return mVds.destroy(d) ? ScopedAStatus::ok() : error(kBadDisplay);
    }
    ScopedAStatus getHdrConversionCapabilities(std::vector<aidl::android::hardware::graphics::common::HdrConversionCapability>* out) override { out->clear(); return ScopedAStatus::ok(); }
    ScopedAStatus setHdrConversionStrategy(const aidl::android::hardware::graphics::common::HdrConversionStrategy&, aidl::android::hardware::graphics::common::Hdr*) override { return error(kUnsupported); }
    ScopedAStatus notifyExpectedPresent(int64_t, const ClockMonotonicTimestamp&, int32_t) override { return ScopedAStatus::ok(); }
    ScopedAStatus getMaxLayerPictureProfiles(int64_t, int32_t* out) override { *out = 0; return ScopedAStatus::ok(); }
    ScopedAStatus startHdcpNegotiation(int64_t, const aidl::android::hardware::drm::HdcpLevels&) override { return error(kUnsupported); }
    ScopedAStatus getLuts(int64_t, const std::vector<Buffer>&, std::vector<Luts>*) override { return error(kUnsupported); }
    ScopedAStatus getDisplayKnownVsyncSample(int64_t d, VsyncSample* out) override {
        if (d != kDisplay) return error(kBadDisplay);
        mTimeline->lastVsync(&out->timestampNs, &out->vsyncPeriodNs);
        return ScopedAStatus::ok();
    }

    ScopedAStatus registerCallback(const std::shared_ptr<IComposerCallback>& callback) override {
        {
            std::lock_guard<std::mutex> l(mCallbackLock);
            mCallback = callback;
        }
        callback->onHotplugEvent(kDisplay, aidl::android::hardware::graphics::common::DisplayHotplugEvent::CONNECTED);
        return ScopedAStatus::ok();
    }

    ScopedAStatus setVsyncEnabled(int64_t d, bool enabled) override {
        if (d != kDisplay) return error(kBadDisplay);
        mVsyncEnabled = enabled;
        mTimeline->setEnabled(enabled);
        return ScopedAStatus::ok();
    }

    // ---- layers: all client composition, so only their lifetime and composition types matter ----
    ScopedAStatus createLayer(int64_t d, int32_t, int64_t* out) override {
        std::lock_guard<std::mutex> l(mLock);
        if (d != kDisplay) return mVds.createLayer(d, *out = ++mNextLayer) ? ScopedAStatus::ok() : error(kBadDisplay);
        *out = ++mNextLayer;
        mLayers[*out] = Composition::INVALID;
        return ScopedAStatus::ok();
    }
    ScopedAStatus destroyLayer(int64_t d, int64_t layer) override {
        std::lock_guard<std::mutex> l(mLock);
        if (d != kDisplay) return mVds.has(d) ? (mVds.destroyLayer(d, layer) ? ScopedAStatus::ok() : error(kBadLayer)) : error(kBadDisplay);
        return mLayers.erase(layer) ? ScopedAStatus::ok() : error(kBadLayer);
    }

    ScopedAStatus executeCommands(const std::vector<DisplayCommand>& commands, std::vector<CommandResultPayload>* out) override {
        mTimeline->activity();  // the vsync timeline pauses without it (VsyncTimeline.h)
        for (size_t i = 0; i < commands.size(); i++) execute(commands[i], static_cast<int32_t>(i), out);
        return ScopedAStatus::ok();
    }

  private:
    bool known(int64_t d) {
        std::lock_guard<std::mutex> l(mLock);
        return d == kDisplay || mVds.has(d);
    }

    // the period of the one display config, as SurfaceFlinger reads it (it keeps it until the next hotplug)
    int32_t configPeriod() {
        const int64_t period = mPeriodNs;
        mSfPeriodNs = period;
        return static_cast<int32_t>(period);
    }

    void execute(const DisplayCommand& c, int32_t index, std::vector<CommandResultPayload>* out) {
        auto fail = [&](int32_t code) {
            CommandError e;
            e.commandIndex = index;
            e.errorCode = code;
            out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::error>(e));
        };
        std::lock_guard<std::mutex> l(mLock);
        if (c.display != kDisplay) return mVds.has(c.display) ? mVds.execute(c, out, fail) : fail(kBadDisplay);

        for (const LayerCommand& lc : c.layers) {
            if (lc.layerLifecycleBatchCommandType == LayerLifecycleBatchCommandType::CREATE) mLayers.emplace(lc.layer, Composition::INVALID);
            if (lc.layerLifecycleBatchCommandType == LayerLifecycleBatchCommandType::DESTROY) { mLayers.erase(lc.layer); continue; }
            auto it = mLayers.find(lc.layer);
            if (it == mLayers.end()) return fail(kBadLayer);
            if (lc.composition) it->second = lc.composition->composition;
        }
        if (c.clientTarget) {
            const Buffer& b = c.clientTarget->buffer;
            if (b.slot < 0 || b.slot >= kMaxSlots) return fail(IComposerClient::EX_BAD_PARAMETER);
            if (b.handle) {  // a new buffer for the slot
                mClientTargets[b.slot].reset(::android::makeFromAidl(*b.handle));
                apklayer_display_invalidate_slot(mDisplay, b.slot);
            }
            mClientSlot = b.slot;
            mClientDamage = c.clientTarget->damage;
            if (mClientFence >= 0) close(mClientFence);  // a target set again before a present
            mClientFence = dup(b.fence.get());
        }
        if (c.validateDisplay || c.presentOrValidateDisplay) validate(out);
        if (c.acceptDisplayChanges) {}  // everything is client composition already
        if (c.presentDisplay) present(out, fail);
    }

    // SurfaceFlinger asked for device/sideband/etc: composite all of it on the GPU instead.
    void validate(std::vector<CommandResultPayload>* out) {
        ChangedCompositionTypes changed;
        changed.display = kDisplay;
        for (auto& [id, type] : mLayers) {
            if (type == Composition::CLIENT) continue;
            changed.layers.push_back({id, Composition::CLIENT});
            type = Composition::CLIENT;
        }
        if (!changed.layers.empty()) out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::changedCompositionTypes>(changed));
        ClientTargetPropertyWithBrightness p;
        p.display = kDisplay;
        p.clientTargetProperty.pixelFormat = PixelFormat::RGBA_8888;
        p.clientTargetProperty.dataspace = Dataspace::UNKNOWN;
        p.brightness = 1.f;
        out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::clientTargetProperty>(p));
    }

    // PresentFence.fence is not nullable in the AIDL: an empty one made every command result fail to parse in SurfaceFlinger
    // ("executeCommands failed UNEXPECTED_NULL", "Invalid present fence" each frame), so it never saw the release fences of the
    // frame. The frame counts as shown when the compositor takes it: a sync_file signaled at that moment (PresentFence.h).
    ScopedFileDescriptor presentedFence() { return ScopedFileDescriptor(mFences.presented()); }

    template <typename Fail>
    void present(std::vector<CommandResultPayload>* out, Fail&& fail) {
        HandleData d;
        native_handle_t* h = mClientSlot >= 0 ? mClientTargets[mClientSlot].get() : nullptr;
        if (h == nullptr || !decode(h, &d)) {
            // SurfaceFlinger composed nothing this frame (no layer is visible): there is nothing new to show, which is not an error
            ALOGV("presentDisplay: no client target (slot %d): nothing to show", mClientSlot);
            PresentFence pf;
            pf.display = kDisplay;
            pf.fence = presentedFence();
            out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::presentFence>(std::move(pf)));
            ReleaseFences rf;
            rf.display = kDisplay;
            out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::releaseFences>(std::move(rf)));
            return;
        }
        // The display is headless (apklayer_display_open_headless: nothing shows the primary's buffer): no CPU wait for the composition's GPU
        // fence here. It held SurfaceFlinger's main thread (executeCommands is synchronous) for the whole GPU composition, up to 1 s, each frame
        // that composed anything onto the primary. APKLAYER_COMPOSER_CLIENT_FENCE_WAIT=1: wait as before.
        if (mClientFence >= 0) {
            if (mClientFenceWait) {
                pollfd p = {mClientFence, POLLIN, 0};
                poll(&p, 1, 1000);
            }
            close(mClientFence);
            mClientFence = -1;
        }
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
        for (int i = 0; i < kMaxPlanes; i++) b.fd[i] = i < static_cast<int>(d.numPlanes) ? h->data[i] : -1;
        for (uint32_t i = 0; i < d.numPlanes; i++) { b.stride[i] = d.stride[i]; b.offset[i] = d.offset[i]; }
        int32_t damage[4] = {0, 0, 0, 0};
        if (!mClientDamage.empty()) {
            const auto& r = mClientDamage[0];
            damage[0] = r.left; damage[1] = r.top; damage[2] = r.right - r.left; damage[3] = r.bottom - r.top;
        }
        if (apklayer_display_present(mDisplay, mClientSlot, &b, damage) != 0) return fail(IComposerClient::EX_NO_RESOURCES);
        PresentFence pf;
        pf.display = kDisplay;
        pf.fence = presentedFence();
        out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::presentFence>(std::move(pf)));
        ReleaseFences rf;
        rf.display = kDisplay;
        out->push_back(CommandResultPayload::make<CommandResultPayload::Tag::releaseFences>(std::move(rf)));
    }

    // ---- the display's callbacks (the host display HAL's reader thread) ----
    static void onVsyncStatic(void* u, int64_t ts) { static_cast<Client*>(u)->onVsync(ts); }
    static void onRefreshStatic(void* u, uint32_t mhz) {
        auto* self = static_cast<Client*>(u);
        self->mRefreshMhz = mhz;
        if (mhz) {
            self->mPeriodNs = 1000000000000LL / mhz;
            if (self->mTimeline) self->mTimeline->setPeriod(self->mPeriodNs);
        }
    }
    static void onReleasedStatic(void*, int) {}

    // a real frame of the compositor (the shell's frame callback): only the grid's phase
    void onVsync(int64_t ts) { mTimeline->addSample(ts); }

    // a vsync of the timeline, for SurfaceFlinger
    // Not under mLock: that one is held for a whole executeCommands, so a tick could wait behind SurfaceFlinger's validate/present.
    // APKLAYER_COMPOSER_VSYNC_EVERY=N: on a steady grid only every Nth tick goes to SurfaceFlinger (default 1, all). It asks for HW vsync for
    // ever (PRESENT_FENCE_IS_NOT_RELIABLE), and each one is a oneway binder call through the composer, binderd and a SurfaceFlinger binder thread
    // (about 0.13 ms of the composer's CPU alone on mp100, 2026-12-05). VSyncPredictor fits skipped vsyncs of the same grid; a settling timeline,
    // a mode SurfaceFlinger has not taken yet and the time after a hotplug get every tick (period confirmation needs consecutive ones).
    void onTick(int64_t ts, int64_t period, bool settling) {
        std::shared_ptr<IComposerCallback> cb;
        {
            std::lock_guard<std::mutex> l(mCallbackLock);
            cb = mCallback;
        }
        // SurfaceFlinger runs at its config's period, whatever the ticks say: a hotplug makes it read the config again (RefreshHotplug.h)
        const int64_t sf = mSfPeriodNs;
        if (cb && mHotplug.due(sf, period, ts)) {
            ALOGI("refresh rate: period %lld -> %lld ns: hotplug", static_cast<long long>(sf), static_cast<long long>(period));
            cb->onHotplugEvent(kDisplay, aidl::android::hardware::graphics::common::DisplayHotplugEvent::CONNECTED);
            mFullRateUntil = ts + apklayer::composer::VsyncTimeline::kSettleNs;
        }
        if (!cb || !mVsyncEnabled) return;
        const bool steady = !settling && ts >= mFullRateUntil && sf == period;
        if (steady && mVsyncEvery > 1 && ++mSkipped < mVsyncEvery) return;
        mSkipped = 0;
        cb->onVsync(kDisplay, ts, static_cast<int32_t>(period));
    }

    struct HandleDeleter {
        void operator()(native_handle_t* h) const { if (h) { native_handle_close(h); native_handle_delete(h); } }
    };

    apklayer_display* mDisplay = nullptr;
    int32_t mWidth, mHeight, mDpi;
    std::atomic<int64_t> mPeriodNs{16666667};
    std::atomic<uint32_t> mRefreshMhz{0};
    std::atomic<int64_t> mSfPeriodNs{0};  // the config period SurfaceFlinger read last (0: not yet)
    // the timeline's thread; a hotplug for a faster output only, APKLAYER_COMPOSER_SLOWER_HOTPLUG=1: for a slower one too (not yet run on Android)
    apklayer::composer::RefreshHotplug mHotplug{envInt("APKLAYER_COMPOSER_SLOWER_HOTPLUG", 0) != 0};
    std::atomic<bool> mVsyncEnabled{false};
    const int mVsyncEvery = envInt("APKLAYER_COMPOSER_VSYNC_EVERY", 1);
    const bool mClientFenceWait = envInt("APKLAYER_COMPOSER_CLIENT_FENCE_WAIT", 0) != 0;
    int mSkipped = 0;             // the timeline's thread
    int64_t mFullRateUntil = 0;   // the timeline's thread: every tick until then (after a hotplug)
    apklayer::composer::PresentFences mFences;
    apklayer::composer::VirtualDisplays mVds{envInt("APKLAYER_VDS_DEVICE", 1) != 0};
    std::unique_ptr<apklayer::composer::VsyncTimeline> mTimeline;
    std::mutex mLock;
    std::mutex mCallbackLock;  // mCallback only
    std::shared_ptr<IComposerCallback> mCallback;
    std::map<int64_t, Composition> mLayers;
    int64_t mNextLayer = 0;
    std::unique_ptr<native_handle_t, HandleDeleter> mClientTargets[kMaxSlots];
    int mClientSlot = -1;
    int mClientFence = -1;
    std::vector<aidl::android::hardware::graphics::common::Rect> mClientDamage;
};

class Composer : public BnComposer {
  public:
    ScopedAStatus createClient(std::shared_ptr<IComposerClient>* out) override {
        if (!mClient) mClient = ndk::SharedRefBase::make<Client>();
        *out = mClient;
        return ScopedAStatus::ok();
    }
    // the present fence is signaled when the frame is handed over, not at the display's vsync: SurfaceFlinger must not take its time as a vsync
    ScopedAStatus getCapabilities(std::vector<Capability>* out) override { *out = {Capability::PRESENT_FENCE_IS_NOT_RELIABLE}; return ScopedAStatus::ok(); }

  private:
    std::shared_ptr<Client> mClient;
};

}  // namespace

extern "C" int main(int, char**) {
    ABinderProcess_setThreadPoolMaxThreadCount(4);
    ABinderProcess_startThreadPool();
    auto composer = ndk::SharedRefBase::make<Composer>();
    const std::string name = std::string(Composer::descriptor) + "/default";
    binder_status_t st = AServiceManager_addService(composer->asBinder().get(), name.c_str());
    LOG_ALWAYS_FATAL_IF(st != STATUS_OK, "cannot register %s: %d", name.c_str(), st);
    ABinderProcess_joinThreadPool();
    return 1;
}
