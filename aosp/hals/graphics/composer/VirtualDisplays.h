// The composer's virtual displays: each apklayer window is a SurfaceFlinger virtual display (libapklayer_vdisplay). With HAL virtual
// displays enabled (vdisplay asks SurfaceFlinger, transaction 1021) SurfaceFlinger composes them through this HWC: a frame that is ONE
// opaque or premultiplied layer (an app's window, nothing over it) is "device" composition: the GPU copies that layer's source crop into
// its display frame in the output buffer, scaled bilinear when the sizes differ, the rest of the output cleared to transparent black as
// RenderEngine leaves it (bridge/hals/graphics/blit.c), after the app's acquire fence, on the GPU, and SurfaceFlinger skips RenderEngine
// (Skia's whole draw setup on its main thread). Anything else (two layers: a dialog, a dim layer, the navigation bar; a transform,
// alpha, coverage blending, other dataspaces, a colour transform) is client composition: RenderEngine renders into the output buffer.
// SurfaceFlinger's legacy virtual display surface queues the output buffer with the present fence as its acquire fence, so the present
// fence is the copy's sync_file (device) or the client target's fence (client); a layer's release fence is the copy's sync_file.
// The output buffer's shared metadata page (gralloc_handle.h) carries a frame number and the layer's surface damage for vdisplay, which
// forwards it to the shell. APKLAYER_VDS_DEVICE=0: no HAL virtual displays at all (getMaxVirtualDisplayCount 0; vdisplay does not ask).
#pragma once

#include <aidl/android/hardware/graphics/composer3/BnComposerClient.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <drm_fourcc.h>
#include <log/log.h>
#include <unistd.h>

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cmath>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <utility>
#include <vector>

#include "apklayer/graphics.h"
#include "gralloc_handle.h"

// weak: an older host library without them leaves every frame to client composition
extern "C" {
__attribute__((weak)) int apklayer_gfx_blit(struct gbm_device*, const struct apklayer_gfx_blit_image*, int, const struct apklayer_gfx_blit_image*,
                                            int, int*);
__attribute__((weak)) bool apklayer_gfx_blit_can_read(struct gbm_device*, const struct apklayer_gfx_blit_image*);
__attribute__((weak)) void apklayer_gfx_blit_forget(int);
// weak: an older host library without it copies only a full-size, uncropped, opaque layer
__attribute__((weak)) int apklayer_gfx_blit_region(struct gbm_device*, const struct apklayer_gfx_blit_image*, int, const struct apklayer_gfx_blit_rect*,
                                                   const struct apklayer_gfx_blit_image*, int, int*);
// apklayer patch (amdperf3/dcc), weak: an older host library without them copies only one-plane buffers (no DCC/CCS metadata plane)
__attribute__((weak)) int apklayer_gfx_blit_planes_region(struct gbm_device*, const struct apklayer_gfx_blit_planes*, int, const struct apklayer_gfx_blit_rect*,
                                                          const struct apklayer_gfx_blit_planes*, int, int*);
__attribute__((weak)) bool apklayer_gfx_blit_planes_can_read(struct gbm_device*, const struct apklayer_gfx_blit_planes*);
}

namespace apklayer::composer {

namespace c3 = aidl::android::hardware::graphics::composer3;
namespace gc = aidl::android::hardware::graphics::common;

class VirtualDisplays {
  public:
    static constexpr int64_t kFirst = 1000;  // display ids: the primary is 0
    static constexpr int kMax = 16;
    static constexpr int kClientSlots = 8;

    explicit VirtualDisplays(bool enabled) : mEnabled(enabled && apklayer_gfx_blit != nullptr) {}
    ~VirtualDisplays() { if (mGfx) apklayer_gfx_close(mGfx); }

    int maxCount() const { return mEnabled ? kMax : 0; }
    bool has(int64_t d) const { return mDisplays.count(d) != 0; }

    int64_t create(int32_t w, int32_t h) {
        if (!mEnabled || static_cast<int>(mDisplays.size()) >= kMax) return -1;
        if (!mGfx && !(mGfx = apklayer_gfx_open(nullptr))) { ALOGE("virtual displays: no render node"); return -1; }
        const int64_t id = mNextId++;
        mDisplays[id].width = w;
        mDisplays[id].height = h;
        ALOGI("virtual display %lld: %dx%d", static_cast<long long>(id), w, h);
        return id;
    }
    bool destroy(int64_t d) {
        auto it = mDisplays.find(d);
        if (it == mDisplays.end()) return false;
        Disp& v = it->second;
        for (auto& [id, l] : v.layers) closeLayer(l);
        for (auto& [id, o] : v.outputs) { forget(o.handle.get()); if (o.meta) gralloc::unmapMetadata(o.meta); }
        closeFd(v.clientFence);
        closeFd(v.outputFence);
        closeFd(v.lastDone);
        mDisplays.erase(it);
        return true;
    }
    bool createLayer(int64_t d, int64_t layer) {
        auto it = mDisplays.find(d);
        if (it == mDisplays.end()) return false;
        it->second.layers[layer];
        return true;
    }
    bool destroyLayer(int64_t d, int64_t layer) {
        auto it = mDisplays.find(d);
        if (it == mDisplays.end()) return false;
        auto l = it->second.layers.find(layer);
        if (l == it->second.layers.end()) return false;
        closeLayer(l->second);
        it->second.layers.erase(l);
        return true;
    }

    // one DisplayCommand for a virtual display (the caller holds the composer's lock)
    template <typename Fail>
    void execute(const c3::DisplayCommand& c, std::vector<c3::CommandResultPayload>* out, Fail&& fail) {
        Disp& v = mDisplays.at(c.display);
        for (const c3::LayerCommand& lc : c.layers) {
            if (lc.layerLifecycleBatchCommandType == c3::LayerLifecycleBatchCommandType::CREATE) v.layers[lc.layer];
            if (lc.layerLifecycleBatchCommandType == c3::LayerLifecycleBatchCommandType::DESTROY) { destroyLayer(c.display, lc.layer); continue; }
            auto it = v.layers.find(lc.layer);
            if (it == v.layers.end()) return fail(c3::IComposerClient::EX_BAD_LAYER);
            apply(it->second, lc);
        }
        if (c.colorTransformMatrix) v.colorIdentity = identity(*c.colorTransformMatrix);
        if (c.clientTarget) {
            const c3::Buffer& b = c.clientTarget->buffer;
            if (b.slot < 0 || b.slot >= kClientSlots) return fail(c3::IComposerClient::EX_BAD_PARAMETER);
            if (b.handle) v.clientTargets[b.slot].reset(::android::dupFromAidl(*b.handle));
            closeFd(v.clientFence);
            v.clientFence = b.fence.get() >= 0 ? dup(b.fence.get()) : -1;
        }
        if (c.virtualDisplayOutputBuffer) setOutput(v, *c.virtualDisplayOutputBuffer);
        if (c.validateDisplay || c.presentOrValidateDisplay) validate(c.display, v, out);
        if (c.presentOrValidateDisplay) {  // never presented here: SurfaceFlinger presents after the validate (it fails the frame without this)
            c3::PresentOrValidate r;
            r.display = c.display;
            r.result = c3::PresentOrValidate::Result::Validated;
            out->push_back(c3::CommandResultPayload::make<c3::CommandResultPayload::Tag::presentOrValidateResult>(r));
        }
        if (c.presentDisplay) present(c.display, v, out);
    }

  private:
    struct HandleDeleter {
        void operator()(native_handle_t* h) const { if (h) { native_handle_close(h); native_handle_delete(h); } }
    };
    using Handle = std::unique_ptr<native_handle_t, HandleDeleter>;

    struct Layer {
        c3::Composition requested = c3::Composition::INVALID, chosen = c3::Composition::INVALID;
        std::map<int32_t, Handle> buffers;
        int32_t slot = -1;
        int fence = -1;  // the current buffer's acquire fence (ours)
        gc::BlendMode blend = gc::BlendMode::NONE;
        float alpha = 1.f, brightness = 1.f;
        gc::Rect frame{};
        gc::FRect crop{};
        gc::Transform transform = gc::Transform::NONE;
        gc::Dataspace dataspace = gc::Dataspace::UNKNOWN;
        bool colorIdentity = true;
        std::vector<gc::Rect> damage;  // as SurfaceFlinger last sent it (it sends changes only)
    };
    struct Output {
        Handle handle;
        gralloc::SharedMetadata* meta = nullptr;
        uint64_t used = 0;
    };
    struct Disp {
        int32_t width = 0, height = 0;
        std::map<int64_t, Layer> layers;
        bool colorIdentity = true;
        Handle clientTargets[kClientSlots];
        int clientFence = -1;
        std::map<uint64_t, Output> outputs;  // by gralloc buffer id
        uint64_t current = 0;                // the output buffer of this frame (its id), 0 none
        int outputFence = -1;
        int64_t bypass = -1;       // the layer validate took as device composition this frame
        int64_t lastBypass = -1;   // ... the frame before
        int lastDone = -1;         // that frame's copy fence
        uint32_t seq = 0;
        uint64_t useClock = 0;
        const char* why = "";  // the last reason logged
    };

    static void closeFd(int& fd) { if (fd >= 0) close(fd); fd = -1; }
    static void forget(const native_handle_t* h) { if (h && h->numFds > 0 && apklayer_gfx_blit_forget) apklayer_gfx_blit_forget(h->data[0]); }
    static void closeLayer(Layer& l) {
        for (auto& [s, h] : l.buffers) forget(h.get());
        closeFd(l.fence);
    }
    static bool identity(const std::vector<float>& m) {
        if (m.size() != 16) return true;
        for (int i = 0; i < 16; i++) if (std::fabs(m[i] - (i % 5 == 0 ? 1.f : 0.f)) > 1e-4f) return false;
        return true;
    }
    // the buffer as the copy takes it: every plane (a DCC/CCS modifier's metadata plane too) where the host library has the planes calls
    static bool image(const native_handle_t* h, apklayer_gfx_blit_planes* img, uint32_t* fourcc = nullptr) {
        gralloc::HandleData d;
        const bool planes = apklayer_gfx_blit_planes_region != nullptr && apklayer_gfx_blit_planes_can_read != nullptr;
        if (!h || !gralloc::decode(h, &d) || d.numPlanes < 1 || d.numPlanes > APKLAYER_GFX_MAX_PLANES || (d.numPlanes != 1 && !planes) ||
            d.packed != 0) return false;
        *img = {};
        img->image = {h->data[0], d.width, d.height, d.fourcc, d.stride[0], d.offset[0], d.modifier};
        img->num_planes = static_cast<int>(d.numPlanes);
        for (uint32_t i = 0; i < d.numPlanes; i++) img->fd[i] = h->data[i], img->stride[i] = d.stride[i], img->offset[i] = d.offset[i];
        if (fourcc) *fourcc = d.fourcc;
        return true;
    }
    bool canRead(const apklayer_gfx_blit_planes& img) {
        return apklayer_gfx_blit_planes_can_read ? apklayer_gfx_blit_planes_can_read(mGbm(), &img) : apklayer_gfx_blit_can_read(mGbm(), &img.image);
    }
    int copy(const apklayer_gfx_blit_planes& src, int srcFence, const apklayer_gfx_blit_rect& rect, const apklayer_gfx_blit_planes& dst, int dstFence,
             int* done) {
        if (apklayer_gfx_blit_planes_region) return apklayer_gfx_blit_planes_region(mGbm(), &src, srcFence, &rect, &dst, dstFence, done);
        return apklayer_gfx_blit_region ? apklayer_gfx_blit_region(mGbm(), &src.image, srcFence, &rect, &dst.image, dstFence, done)
                                        : apklayer_gfx_blit(mGbm(), &src.image, srcFence, &dst.image, dstFence, done);
    }

    void apply(Layer& l, const c3::LayerCommand& lc) {
        if (lc.composition) l.requested = lc.composition->composition;
        if (lc.bufferSlotsToClear) for (int32_t s : *lc.bufferSlotsToClear) {
            auto it = l.buffers.find(s);
            if (it != l.buffers.end()) { forget(it->second.get()); l.buffers.erase(it); }
        }
        if (lc.buffer) {
            const c3::Buffer& b = *lc.buffer;
            if (b.handle) {
                Handle& slot = l.buffers[b.slot];
                forget(slot.get());
                slot.reset(::android::dupFromAidl(*b.handle));
            }
            l.slot = b.slot;
            closeFd(l.fence);
            l.fence = b.fence.get() >= 0 ? dup(b.fence.get()) : -1;
        }
        if (lc.damage) {
            l.damage.clear();
            for (const auto& r : *lc.damage) if (r) l.damage.push_back(*r);
        }
        if (lc.blendMode) l.blend = lc.blendMode->blendMode;
        if (lc.planeAlpha) l.alpha = lc.planeAlpha->alpha;
        if (lc.displayFrame) l.frame = *lc.displayFrame;
        if (lc.sourceCrop) l.crop = *lc.sourceCrop;
        if (lc.transform) l.transform = lc.transform->transform;
        if (lc.dataspace) l.dataspace = lc.dataspace->dataspace;
        if (lc.colorTransform) l.colorIdentity = identity(*lc.colorTransform);
        if (lc.brightness) l.brightness = lc.brightness->brightness;
    }

    void setOutput(Disp& v, const c3::Buffer& b) {
        closeFd(v.outputFence);
        v.outputFence = b.fence.get() >= 0 ? dup(b.fence.get()) : -1;
        v.current = 0;
        if (!b.handle) return;
        Handle h(::android::dupFromAidl(*b.handle));
        gralloc::HandleData d;
        if (!h || !gralloc::decode(h.get(), &d)) return;
        v.current = d.id;
        auto it = v.outputs.find(d.id);
        if (it == v.outputs.end()) {
            if (v.outputs.size() >= 12) {  // the sink's buffers: a resize replaces them all
                auto old = v.outputs.begin();
                for (auto o = v.outputs.begin(); o != v.outputs.end(); ++o) if (o->second.used < old->second.used) old = o;
                forget(old->second.handle.get());
                if (old->second.meta) gralloc::unmapMetadata(old->second.meta);
                v.outputs.erase(old);
            }
            Output& o = v.outputs[d.id];
            o.meta = gralloc::mapMetadata(h.get());
            o.handle = std::move(h);
            it = v.outputs.find(d.id);
        }
        it->second.used = ++v.useClock;
    }

    const native_handle_t* layerBuffer(const Layer& l) const {
        auto it = l.buffers.find(l.slot);
        return it == l.buffers.end() ? nullptr : it->second.get();
    }

    // the output buffer's size (the display's until the first output buffer)
    void outputSize(const Disp& v, int32_t* w, int32_t* h) const {
        *w = v.width, *h = v.height;
        auto o = v.outputs.find(v.current);
        gralloc::HandleData od;
        if (o != v.outputs.end() && gralloc::decode(o->second.handle.get(), &od)) *w = static_cast<int32_t>(od.width), *h = static_cast<int32_t>(od.height);
    }
    // whether l is its whole buffer over the whole output, pixel for pixel (the damage is then the output's)
    static bool fullSize(const Layer& l, int32_t bw, int32_t bh, int32_t ow, int32_t oh) {
        return l.frame.left == 0 && l.frame.top == 0 && l.frame.right == ow && l.frame.bottom == oh && bw == ow && bh == oh && l.crop.left == 0.f &&
               l.crop.top == 0.f && l.crop.right == static_cast<float>(bw) && l.crop.bottom == static_cast<float>(bh);
    }

    // nullptr: the layer can be copied; else why not (logged when it changes)
    const char* ineligible(const Disp& v, const Layer& l) {
        if (l.requested != c3::Composition::DEVICE) return "not a device layer";
        if (l.alpha < 0.999f || l.brightness < 0.999f) return "alpha or dimming";
        if (l.transform != gc::Transform::NONE) return "a transform";
        if (!l.colorIdentity || !v.colorIdentity) return "a colour transform";
        if (l.dataspace != gc::Dataspace::UNKNOWN && l.dataspace != gc::Dataspace::SRGB) return "a dataspace other than sRGB";
        apklayer_gfx_blit_planes srcp;
        uint32_t fourcc = 0;
        if (!image(layerBuffer(l), &srcp, &fourcc)) return "no buffer the copy takes (packed, or planes the host library cannot pass)";
        const apklayer_gfx_blit_image& src = srcp.image;
        const bool opaqueFormat = fourcc == DRM_FORMAT_XBGR8888 || fourcc == DRM_FORMAT_XRGB8888;
        if (!opaqueFormat && fourcc != DRM_FORMAT_ABGR8888 && fourcc != DRM_FORMAT_ARGB8888) return "not an 8-bit RGB buffer";
        // apklayer patch (amdperf2/sflayer): PREMULTIPLIED over RenderEngine's transparent-black clear is the layer's own rgba, which the
        // copy writes; COVERAGE (rgb times alpha) stays with RenderEngine
        if (l.blend == gc::BlendMode::COVERAGE && !opaqueFormat) return "coverage blending";
        const bool region = apklayer_gfx_blit_region != nullptr;
        if (l.blend != gc::BlendMode::NONE && !opaqueFormat && !region) return "blended (not opaque)";
        const int32_t w = static_cast<int32_t>(src.width), h = static_cast<int32_t>(src.height);
        int32_t ow, oh;
        outputSize(v, &ow, &oh);
        if (!region && !fullSize(l, w, h, ow, oh)) return "not the output's size";
        if (l.frame.left < 0 || l.frame.top < 0 || l.frame.right > ow || l.frame.bottom > oh || l.frame.right <= l.frame.left ||
            l.frame.bottom <= l.frame.top) return "a display frame outside the output";
        if (!(l.crop.left >= 0.f && l.crop.top >= 0.f && l.crop.right > l.crop.left && l.crop.bottom > l.crop.top &&
              l.crop.right <= static_cast<float>(w) && l.crop.bottom <= static_cast<float>(h))) return "a source crop outside the buffer";
        if (mRefused.count({fourcc, src.modifier})) return "a copy of this layout failed before";
        // apklayer patch (amdperf3/dcc): the output buffer too. A DCC output the composer could not pass whole failed every present with no
        // client composition to fall back on (kVdsSkip each frame: the shell got no frames at all)
        auto o = v.outputs.find(v.current);
        apklayer_gfx_blit_planes dst;
        if (o != v.outputs.end()) {
            if (!image(o->second.handle.get(), &dst)) return "an output buffer the copy cannot take";
            if (mRefused.count({dst.image.fourcc, dst.image.modifier})) return "a copy into this output layout failed before";
        }
        return canRead(srcp) ? nullptr : "the GPU cannot import it";
    }

    struct gbm_device* mGbm() { return apklayer_gfx_gbm_device(mGfx); }

    void validate(int64_t d, Disp& v, std::vector<c3::CommandResultPayload>* out) {
        v.bypass = -1;
        const char* why = v.layers.size() != 1 ? "layers != 1" : ineligible(v, v.layers.begin()->second);
        if (!why) v.bypass = v.layers.begin()->first;
        const char* how = why ? why : copyKind(v, v.layers.begin()->second);  // the kind of copy is logged too: the measurement tells them apart
        if (how != v.why) {
            ALOGI("virtual display %lld: %s%s%s (%zu layers)", static_cast<long long>(d), why ? "client composition: " : "device composition (GPU copy, ",
                  how, why ? "" : ")", v.layers.size());
            v.why = how;
        }
        c3::ChangedCompositionTypes changed;
        changed.display = d;
        for (auto& [id, l] : v.layers) {
            l.chosen = id == v.bypass ? c3::Composition::DEVICE : c3::Composition::CLIENT;
            if (l.requested != l.chosen) changed.layers.push_back({id, l.chosen});
            l.requested = l.chosen;  // SurfaceFlinger takes the change and sends a type again only when it wants another one
        }
        if (!changed.layers.empty()) out->push_back(c3::CommandResultPayload::make<c3::CommandResultPayload::Tag::changedCompositionTypes>(changed));
        if (v.bypass < 0) {
            c3::ClientTargetPropertyWithBrightness p;
            p.display = d;
            p.clientTargetProperty.pixelFormat = gc::PixelFormat::RGBA_8888;
            p.clientTargetProperty.dataspace = gc::Dataspace::UNKNOWN;
            p.brightness = 1.f;
            out->push_back(c3::CommandResultPayload::make<c3::CommandResultPayload::Tag::clientTargetProperty>(p));
        }
    }

    // the kind of copy validate took (one literal per kind: logged when it changes)
    const char* copyKind(const Disp& v, const Layer& l) const {
        static const char* const kKinds[3][2] = {{"full size", "full size, premultiplied"},
                                                 {"scaled", "scaled, premultiplied"},
                                                 {"cropped or placed 1:1", "cropped or placed 1:1, premultiplied"}};
        apklayer_gfx_blit_planes srcp{};
        int32_t ow, oh;
        outputSize(v, &ow, &oh);
        image(layerBuffer(l), &srcp);  // validate found it
        const apklayer_gfx_blit_image& src = srcp.image;
        const bool scaled = l.crop.right - l.crop.left != static_cast<float>(l.frame.right - l.frame.left) ||
                            l.crop.bottom - l.crop.top != static_cast<float>(l.frame.bottom - l.frame.top);
        const int kind = fullSize(l, static_cast<int32_t>(src.width), static_cast<int32_t>(src.height), ow, oh) ? 0 : scaled ? 1 : 2;
        return kKinds[kind][l.blend == gc::BlendMode::PREMULTIPLIED ? 1 : 0];
    }

    // the damage of this frame for the shell, against the frame before: x, y, w, h; false: the whole buffer
    static bool damageOf(const Layer& l, uint32_t w, uint32_t h, int32_t r[4]) {
        if (l.damage.empty()) return false;
        int32_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
        for (const auto& d : l.damage) {
            if (d.left < 0 || d.top < 0 || d.right <= d.left || d.bottom <= d.top) return false;  // empty ("unchanged") or invalid: whole
            x0 = std::min(x0, d.left), y0 = std::min(y0, d.top), x1 = std::max(x1, d.right), y1 = std::max(y1, d.bottom);
        }
        x1 = std::min(x1, static_cast<int32_t>(w)), y1 = std::min(y1, static_cast<int32_t>(h));
        if (x1 <= x0 || y1 <= y0) return false;
        r[0] = x0, r[1] = y0, r[2] = x1 - x0, r[3] = y1 - y0;
        return true;
    }

    void present(int64_t d, Disp& v, std::vector<c3::CommandResultPayload>* out) {
        auto o = v.outputs.find(v.current);
        gralloc::SharedMetadata* meta = o != v.outputs.end() ? o->second.meta : nullptr;
        apklayer_gfx_blit_planes dstp{};
        const bool haveDst = o != v.outputs.end() && image(o->second.handle.get(), &dstp);
        const apklayer_gfx_blit_image& dst = dstp.image;
        c3::ReleaseFences rf;
        rf.display = d;
        int presentFd = -1;
        uint32_t flags = 0;
        int32_t damage[4] = {0, 0, 0, 0};
        auto l = v.bypass >= 0 ? v.layers.find(v.bypass) : v.layers.end();
        if (l != v.layers.end() && l->second.chosen == c3::Composition::DEVICE) {
            apklayer_gfx_blit_planes srcp{};
            const apklayer_gfx_blit_image& src = srcp.image;
            int done = -1, r = -EINVAL;
            bool full = false;
            if (haveDst && image(layerBuffer(l->second), &srcp)) {
                const Layer& ly = l->second;
                full = fullSize(ly, static_cast<int32_t>(src.width), static_cast<int32_t>(src.height), static_cast<int32_t>(dst.width),
                                static_cast<int32_t>(dst.height));
                // a premultiplied layer keeps its alpha (what RenderEngine writes); X formats sample alpha 1 anyway
                const apklayer_gfx_blit_rect rect{{ly.crop.left, ly.crop.top, ly.crop.right, ly.crop.bottom},
                                                  {ly.frame.left, ly.frame.top, ly.frame.right, ly.frame.bottom},
                                                  ly.blend == gc::BlendMode::PREMULTIPLIED};
                r = copy(srcp, ly.fence, rect, dstp, v.outputFence, &done);
            }
            if (r != 0) {
                ALOGW("virtual display %lld: copy of a %ux%u buffer (fourcc 0x%x, modifier 0x%llx, %d planes) into 0x%llx (%d planes) failed (%d): "
                      "client composition from now on", static_cast<long long>(d), src.width, src.height, src.fourcc,
                      static_cast<unsigned long long>(src.modifier), srcp.num_planes, static_cast<unsigned long long>(dst.modifier), dstp.num_planes, r);
                if (src.fourcc) mRefused.insert({src.fourcc, src.modifier});
                if (!haveDst && o != v.outputs.end()) {  // an output the copy cannot take: its layout is refused (validate then asks for client composition)
                    gralloc::HandleData od;
                    if (gralloc::decode(o->second.handle.get(), &od) && od.fourcc) mRefused.insert({od.fourcc, od.modifier});
                }
                flags = gralloc::kVdsSkip;  // the output holds no frame: vdisplay drops it
                v.lastBypass = -1;
            } else {
                presentFd = done >= 0 ? dup(done) : -1;
                if (done >= 0) rf.layers.push_back({v.bypass, ndk::ScopedFileDescriptor(dup(done))});
                // damage is in buffer coordinates: forwarded only when the buffer is the output pixel for pixel (else the whole frame)
                if (full && v.lastBypass == v.bypass && damageOf(l->second, dst.width, dst.height, damage)) flags = gralloc::kVdsDamage;
                closeFd(v.lastDone);
                v.lastDone = done;
                v.lastBypass = v.bypass;
            }
        } else {
            // RenderEngine composed into the output: the frame is ready when its fence signals. The layer copied last frame is released
            // after that copy too.
            presentFd = v.clientFence >= 0 ? dup(v.clientFence) : -1;
            if (v.lastBypass >= 0 && v.lastDone >= 0 && v.layers.count(v.lastBypass))
                rf.layers.push_back({v.lastBypass, ndk::ScopedFileDescriptor(dup(v.lastDone))});
            closeFd(v.lastDone);
            v.lastBypass = -1;
        }
        if (meta) {
            meta->vdsFlags = flags;
            for (int i = 0; i < 4; i++) meta->vdsDamage[i] = damage[i];
            meta->vdsSeq = ++v.seq;
        }
        for (auto& [id, layer] : v.layers) closeFd(layer.fence);
        closeFd(v.clientFence);
        closeFd(v.outputFence);
        // the legacy virtual display surface queues the output only with a valid present fence (it cancels it otherwise)
        if (presentFd < 0) presentFd = mFences();
        c3::PresentFence pf;
        pf.display = d;
        pf.fence = ndk::ScopedFileDescriptor(presentFd);
        out->push_back(c3::CommandResultPayload::make<c3::CommandResultPayload::Tag::presentFence>(std::move(pf)));
        out->push_back(c3::CommandResultPayload::make<c3::CommandResultPayload::Tag::releaseFences>(std::move(rf)));
    }

  public:
    std::function<int()> mFences;  // a signaled sync_file (the composer's PresentFences)

  private:
    const bool mEnabled;
    apklayer_gfx* mGfx = nullptr;
    int64_t mNextId = kFirst;
    std::map<int64_t, Disp> mDisplays;
    std::set<std::pair<uint32_t, uint64_t>> mRefused;  // (fourcc, modifier) the GPU could not copy
};

}  // namespace apklayer::composer
