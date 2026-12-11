// header only, like QueuePriority.h (vulkan.apklayer is replayed from its existing build commands; a new source file needs a graph regeneration).
// apklayer patch: a second queue in a graphics family that has only one on the host. HWUI's Vulkan renderer (VulkanManager.cpp) asks its graphics
// family for 2 queues, one for the RenderThread and one for hardware-buffer uploads on another thread, and aborts when the family lists fewer
// ("queueCount < kRequestedQueueCount"); RADV lists 1 graphics queue (mp100, Vega 8: DocumentsUI under debug.hwui.renderer=skiavk died before its
// first frame, DCC on or off). Such a family is reported with 2, the host device is made with the host's count, every index past it gets the
// host's last queue, and what Vulkan wants externally synchronized on a queue (submits, wait idle, sparse binds, vkDeviceWaitIdle, and Driver.cpp's
// own acquire/release submits) runs under that queue's lock. Only devices made with a widened count pay for the lock. APKLAYER_VULKAN_SHARED_QUEUE=0: off;
// =force: every graphics family is shared as if the host had one queue (an A/B of the sharing on a GPU with several, e.g. NVIDIA's 16).
// APKLAYER_VULKAN_SHARED_QUEUE_STATS=1: each shared queue logs its locked calls and the time they waited for the lock (every 5 s and at vkDestroyDevice).
#pragma once

#include <log/log.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

#include "../../HostEnvironment.h"

namespace apklayer::vulkan::shared_queue {

constexpr uint32_t kReported = 2;

enum Mode { kOff, kOn, kForce };
inline Mode mode() {  // the host's environment (an app's own is Android's: HostEnvironment.h)
    static const Mode m = [] {
        const char* e = apklayer::hostGetenv("APKLAYER_VULKAN_SHARED_QUEUE");
        return e && !strcmp(e, "0") ? kOff : e && !strcmp(e, "force") ? kForce : kOn;
    }();
    return m;
}
inline bool enabled() { return mode() != kOff; }
inline bool statsOn() {
    static const bool on = [] { const char* e = apklayer::hostGetenv("APKLAYER_VULKAN_SHARED_QUEUE_STATS"); return e && strcmp(e, "0"); }();
    return on;
}

inline void widen(VkQueueFamilyProperties* family) {
    if (enabled() && (family->queueFlags & VK_QUEUE_GRAPHICS_BIT) && family->queueCount == 1) family->queueCount = kReported;
}

inline int64_t nowNs() { return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

using Resolve = PFN_vkVoidFunction (*)(VkDevice, const char*);

struct Queue {  // one host queue of a device made with a widened family
    VkDevice device;
    std::mutex lock;
    PFN_vkQueueSubmit submit;
    PFN_vkQueueSubmit2 submit2;
    PFN_vkQueueWaitIdle waitIdle;
    PFN_vkQueueBindSparse bindSparse;
    // APKLAYER_VULKAN_SHARED_QUEUE_STATS: locked calls, those that found the lock taken, their total and longest wait, the time the lock was held
    std::atomic<int64_t> calls{0}, contended{0}, waitedNs{0}, maxWaitNs{0}, heldNs{0}, reportedAt{0};
};

inline void report(Queue* q, const char* when) {
    const int64_t calls = q->calls.load(), contended = q->contended.load();
    ALOGI("shared queue %p (%s): %lld locked calls, %lld waited (%.1f%%), wait total %.3f ms, longest %.3f ms, held %.3f ms", static_cast<void*>(q), when,
          (long long)calls, (long long)contended, calls ? 100.0 * contended / calls : 0.0, q->waitedNs.load() / 1e6, q->maxWaitNs.load() / 1e6,
          q->heldNs.load() / 1e6);
}

// The queue's lock for one call; with the statistics on, its wait and hold are counted
class Hold {
public:
    explicit Hold(Queue* q) : q_(q) {
        if (!q_) return;
        if (!statsOn()) { q_->lock.lock(); return; }
        if (q_->lock.try_lock()) { start_ = nowNs(); }
        else {
            const int64_t asked = nowNs();
            q_->lock.lock();
            start_ = nowNs();
            const int64_t waited = start_ - asked;
            q_->contended++;
            q_->waitedNs += waited;
            for (int64_t m = q_->maxWaitNs.load(); waited > m && !q_->maxWaitNs.compare_exchange_weak(m, waited);) {}
        }
        q_->calls++;
    }
    ~Hold() {
        if (!q_) return;
        if (statsOn()) {
            const int64_t end = nowNs();
            q_->heldNs += end - start_;
            int64_t last = q_->reportedAt.load();
            if (!last) q_->reportedAt.compare_exchange_strong(last, end);
            else if (end - last > 5000000000ll && q_->reportedAt.compare_exchange_strong(last, end)) report(q_, "5 s");
        }
        q_->lock.unlock();
    }
    Hold(const Hold&) = delete;
    Hold& operator=(const Hold&) = delete;
private:
    Queue* q_;
    int64_t start_ = 0;
};

struct State {
    std::mutex lock;
    std::map<VkDevice, std::vector<uint32_t>> hostCounts;  // per family: the host's count where it was widened, else 0
    std::map<VkDevice, PFN_vkDeviceWaitIdle> waitIdle;
    std::map<VkQueue, std::unique_ptr<Queue>> queues;
};
inline State& state() { static State s; return s; }

inline Queue* find(VkQueue queue) {
    std::lock_guard<std::mutex> g(state().lock);
    auto q = state().queues.find(queue);
    return q == state().queues.end() ? nullptr : q->second.get();  // entries live until vkDestroyDevice
}

// Holds the queue's lock when the queue is shared, else nothing (Driver.cpp's acquire/release submits).
class Guard {
public:
    explicit Guard(VkQueue queue) : hold_(find(queue)) {}
private:
    Hold hold_;
};

// vkCreateDevice: queue infos asking more than the host has in a widened family are cut to the host's count. false: nothing cut.
inline bool clamp(VkPhysicalDevice physical, const VkDeviceQueueCreateInfo* infos, uint32_t count, PFN_vkGetPhysicalDeviceQueueFamilyProperties properties,
                  std::vector<VkDeviceQueueCreateInfo>* out, std::vector<uint32_t>* hostCounts) {
    if (!enabled() || !properties || !count) return false;
    uint32_t families = 0;
    properties(physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> host(families);
    properties(physical, &families, host.data());
    out->assign(infos, infos + count);
    hostCounts->assign(families, 0);
    bool cut = false;
    for (auto& info : *out) {
        if (info.queueFamilyIndex >= families) continue;
        const VkQueueFamilyProperties& family = host[info.queueFamilyIndex];
        VkQueueFamilyProperties widened = family;
        widen(&widened);
        const bool graphics = family.queueFlags & VK_QUEUE_GRAPHICS_BIT;
        const uint32_t have = mode() == kForce && graphics ? 1 : widened.queueCount > family.queueCount ? family.queueCount : UINT32_MAX;
        if (info.queueCount > have) {
            info.queueCount = have;
            (*hostCounts)[info.queueFamilyIndex] = have;
            cut = true;
        }
    }
    return cut;
}

inline void created(VkDevice device, std::vector<uint32_t> hostCounts, Resolve resolve) {
    std::lock_guard<std::mutex> g(state().lock);
    state().hostCounts[device] = std::move(hostCounts);
    state().waitIdle[device] = reinterpret_cast<PFN_vkDeviceWaitIdle>(resolve(device, "vkDeviceWaitIdle"));
}

inline bool widened(VkDevice device) {
    std::lock_guard<std::mutex> g(state().lock);
    return state().hostCounts.count(device) != 0;
}

// the host index of an app's queue index
inline uint32_t hostIndex(VkDevice device, uint32_t family, uint32_t index) {
    std::lock_guard<std::mutex> g(state().lock);
    auto d = state().hostCounts.find(device);
    if (d == state().hostCounts.end() || family >= d->second.size() || !d->second[family] || index < d->second[family]) return index;
    return d->second[family] - 1;
}

inline void registerQueue(VkDevice device, VkQueue queue, Resolve resolve) {
    if (!queue || !widened(device) || find(queue)) return;
    auto q = std::make_unique<Queue>();
    q->device = device;
    q->submit = reinterpret_cast<PFN_vkQueueSubmit>(resolve(device, "vkQueueSubmit"));
    q->submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(resolve(device, "vkQueueSubmit2"));
    if (!q->submit2) q->submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(resolve(device, "vkQueueSubmit2KHR"));
    q->waitIdle = reinterpret_cast<PFN_vkQueueWaitIdle>(resolve(device, "vkQueueWaitIdle"));
    q->bindSparse = reinterpret_cast<PFN_vkQueueBindSparse>(resolve(device, "vkQueueBindSparse"));
    std::lock_guard<std::mutex> g(state().lock);
    state().queues.emplace(queue, std::move(q));
}

inline void destroyed(VkDevice device) {
    std::lock_guard<std::mutex> g(state().lock);
    state().hostCounts.erase(device);
    state().waitIdle.erase(device);
    for (auto it = state().queues.begin(); it != state().queues.end();) {
        if (it->second->device != device) { ++it; continue; }
        if (statsOn()) report(it->second.get(), "device destroyed");
        it = state().queues.erase(it);
    }
}

VKAPI_ATTR inline VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    Queue* q = find(queue);
    if (!q) return VK_ERROR_DEVICE_LOST;  // every queue of a widened device comes through getDeviceQueue(2), which registers it
    Hold hold(q);
    return q->submit(queue, count, submits, fence);
}
VKAPI_ATTR inline VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    Queue* q = find(queue);
    if (!q) return VK_ERROR_DEVICE_LOST;  // every queue of a widened device comes through getDeviceQueue(2), which registers it
    Hold hold(q);
    return q->submit2(queue, count, submits, fence);
}
VKAPI_ATTR inline VkResult VKAPI_CALL queueWaitIdle(VkQueue queue) {
    Queue* q = find(queue);
    if (!q) return VK_ERROR_DEVICE_LOST;  // every queue of a widened device comes through getDeviceQueue(2), which registers it
    Hold hold(q);
    return q->waitIdle(queue);
}
VKAPI_ATTR inline VkResult VKAPI_CALL queueBindSparse(VkQueue queue, uint32_t count, const VkBindSparseInfo* binds, VkFence fence) {
    Queue* q = find(queue);
    if (!q) return VK_ERROR_DEVICE_LOST;  // every queue of a widened device comes through getDeviceQueue(2), which registers it
    Hold hold(q);
    return q->bindSparse(queue, count, binds, fence);
}
// vkDeviceWaitIdle synchronizes every queue of the device: all their locks, in the map's (address) order
VKAPI_ATTR inline VkResult VKAPI_CALL deviceWaitIdle(VkDevice device) {
    std::vector<Queue*> mine;
    PFN_vkDeviceWaitIdle next = nullptr;
    {
        std::lock_guard<std::mutex> g(state().lock);
        for (auto& [handle, q] : state().queues) if (q->device == device) mine.push_back(q.get());
        auto w = state().waitIdle.find(device);
        if (w != state().waitIdle.end()) next = w->second;
    }
    if (!next) return VK_ERROR_DEVICE_LOST;
    for (Queue* q : mine) q->lock.lock();
    VkResult result = next(device);
    for (auto it = mine.rbegin(); it != mine.rend(); ++it) (*it)->lock.unlock();
    return result;
}

// Device entry points of a widened device where the next layer has them; null for every other device and name.
inline PFN_vkVoidFunction deviceProc(VkDevice device, const char* name, Resolve resolve) {
    if (!widened(device) || !resolve(device, name)) return nullptr;
    if (!strcmp(name, "vkQueueSubmit")) return reinterpret_cast<PFN_vkVoidFunction>(queueSubmit);
    if (!strcmp(name, "vkQueueSubmit2") || !strcmp(name, "vkQueueSubmit2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(queueSubmit2);
    if (!strcmp(name, "vkQueueWaitIdle")) return reinterpret_cast<PFN_vkVoidFunction>(queueWaitIdle);
    if (!strcmp(name, "vkQueueBindSparse")) return reinterpret_cast<PFN_vkVoidFunction>(queueBindSparse);
    if (!strcmp(name, "vkDeviceWaitIdle")) return reinterpret_cast<PFN_vkVoidFunction>(deviceWaitIdle);
    return nullptr;
}

}  // namespace apklayer::vulkan::shared_queue
