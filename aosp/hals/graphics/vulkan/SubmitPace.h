// header only, like SharedQueue.h (vulkan.apklayer is replayed from its existing build commands).
// apklayer patch: ../FramePace.h for Vulkan: the first vkQueueSubmit(2) of a frame waits for the end of the frame presented before it, on the queue that
// presents. A game that submits elsewhere (async compute, a transfer queue) goes on there; one that never submits on its present queue is not paced.
#pragma once

#include <vulkan/vulkan.h>

#include <cstring>
#include <map>
#include <memory>
#include <mutex>

#include "../FramePace.h"

namespace apklayer::vulkan::submit_pace {

struct Queue {
    VkDevice device;
    PFN_vkQueueSubmit submit;
    PFN_vkQueueSubmit2 submit2;
    frame_pace pace = FRAME_PACE_INIT;  // the app synchronizes calls on a queue
    ~Queue() { frame_pace_end_all(&pace); }
};
struct State {
    std::mutex lock;
    std::map<VkQueue, std::unique_ptr<Queue>> queues;
};
inline State& state() { static State s; return s; }

inline Queue* find(VkQueue queue) {
    std::lock_guard<std::mutex> g(state().lock);
    auto q = state().queues.find(queue);
    return q == state().queues.end() ? nullptr : q->second.get();  // entries live until vkDestroyDevice
}

// every queue the app asks for; next: the driver's entry points, or SharedQueue.h's
inline void registerQueue(VkDevice device, VkQueue queue, PFN_vkVoidFunction (*next)(VkDevice, const char*)) {
    if (!queue || !apklayer::pace::enabled() || find(queue)) return;
    auto q = std::make_unique<Queue>();
    q->device = device;
    q->submit = reinterpret_cast<PFN_vkQueueSubmit>(next(device, "vkQueueSubmit"));
    q->submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(next(device, "vkQueueSubmit2"));
    if (!q->submit2) q->submit2 = reinterpret_cast<PFN_vkQueueSubmit2>(next(device, "vkQueueSubmit2KHR"));
    std::lock_guard<std::mutex> g(state().lock);
    state().queues.emplace(queue, std::move(q));
}

inline void destroyed(VkDevice device) {
    std::lock_guard<std::mutex> g(state().lock);
    for (auto it = state().queues.begin(); it != state().queues.end();) it = it->second->device == device ? state().queues.erase(it) : std::next(it);
}

inline void presented(VkQueue queue, int fence) {
    if (Queue* q = apklayer::pace::enabled() ? find(queue) : nullptr) apklayer::pace::presented(&q->pace, fence);
}

VKAPI_ATTR inline VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    Queue* q = find(queue);
    if (!q || !q->submit) return VK_ERROR_DEVICE_LOST;  // every queue comes through getDeviceQueue(2), which registers it
    if (count) frame_pace_wait(&q->pace);
    return q->submit(queue, count, submits, fence);
}
VKAPI_ATTR inline VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    Queue* q = find(queue);
    if (!q || !q->submit2) return VK_ERROR_DEVICE_LOST;
    if (count) frame_pace_wait(&q->pace);
    return q->submit2(queue, count, submits, fence);
}

// our entry points where the next layer has them, null for every other name or with the pacing off
inline PFN_vkVoidFunction deviceProc(VkDevice device, const char* name, PFN_vkVoidFunction (*next)(VkDevice, const char*)) {
    if (strncmp(name, "vkQueueSubmit", 13) || !apklayer::pace::enabled() || !next(device, name)) return nullptr;
    if (!strcmp(name, "vkQueueSubmit")) return reinterpret_cast<PFN_vkVoidFunction>(queueSubmit);
    if (!strcmp(name, "vkQueueSubmit2") || !strcmp(name, "vkQueueSubmit2KHR")) return reinterpret_cast<PFN_vkVoidFunction>(queueSubmit2);
    return nullptr;
}

}  // namespace apklayer::vulkan::submit_pace
