// header only: vulkan.apklayer is replayed from its existing build commands (DeviceSelect.h); a new source file needs a graph regeneration.
// apklayer patch: an app's Vulkan queues at LOW global priority (../GpuPriority.h), so SurfaceFlinger, the shell's filter and framegen
// and the desktop compositor go ahead of the game's work on the host GPU. createDevice (Driver.cpp) enables VK_KHR_global_priority (or the
// EXT) when the host device lists it and chains VkDeviceQueueGlobalPriorityCreateInfoKHR LOW into copies of the app's queue infos; a queue
// that already asks a priority keeps it, and with the KHR extension a family that does not list LOW is left alone. The device is created
// again without it when the host refuses (Driver.cpp). Lowering needs no privilege (RADV, ANV).
#pragma once

#include <log/log.h>
#include <vulkan/vulkan.h>

#include <atomic>
#include <cstring>
#include <vector>

#include "../GpuPriority.h"

namespace apklayer::vulkan::priority {

struct Request {
    const char* extension = nullptr;  // to enable on the host device
    std::vector<VkDeviceQueueCreateInfo> queues;
    std::vector<VkDeviceQueueGlobalPriorityCreateInfoKHR> priorities;  // reserved up front: queues[i].pNext points into it
};

inline void logOnce(const char* what) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true)) ALOGI("GPU priority: %s", what);
}

inline bool asksPriority(const void* chain) {
    for (auto* link = static_cast<const VkBaseInStructure*>(chain); link; link = link->pNext)
        if (link->sType == VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR) return true;
    return false;
}

// Families that list LOW (VK_KHR_global_priority's query); all of them when the query is not there.
inline std::vector<bool> lowFamilies(VkPhysicalDevice physical, bool khr, PFN_vkGetPhysicalDeviceQueueFamilyProperties2 familyProperties) {
    uint32_t count = 0;
    if (!khr || !familyProperties) return {};
    familyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyGlobalPriorityPropertiesKHR> priorities(count, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_GLOBAL_PRIORITY_PROPERTIES_KHR});
    std::vector<VkQueueFamilyProperties2> families(count, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
    for (uint32_t i = 0; i < count; i++) families[i].pNext = &priorities[i];
    familyProperties(physical, &count, families.data());
    std::vector<bool> low(count, false);
    for (uint32_t i = 0; i < count && i < priorities.size(); i++)
        for (uint32_t p = 0; p < priorities[i].priorityCount && p < VK_MAX_GLOBAL_PRIORITY_SIZE_KHR; p++)
            low[i] = low[i] || priorities[i].priorities[p] == VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR;
    return low;
}

// false: nothing to change (a system process, APKLAYER_GPU_PRIORITY=default, no extension on the host device, or no queue to lower).
template <class HasExtension>
bool prepare(VkPhysicalDevice physical, const VkDeviceCreateInfo& info, HasExtension hasExtension,
             PFN_vkGetPhysicalDeviceQueueFamilyProperties2 familyProperties, Request* out) {
    if (!apklayer::gpu::lowPriority() || info.queueCreateInfoCount == 0) return false;
    bool khr = hasExtension(physical, VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);
    if (!khr && !hasExtension(physical, VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME)) {
        logOnce("the host Vulkan device has no global priority extension, app queues at the default");
        return false;
    }
    std::vector<bool> low = lowFamilies(physical, khr, familyProperties);
    out->extension = khr ? VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME : VK_EXT_GLOBAL_PRIORITY_EXTENSION_NAME;
    out->queues.assign(info.pQueueCreateInfos, info.pQueueCreateInfos + info.queueCreateInfoCount);
    out->priorities.clear();
    out->priorities.reserve(info.queueCreateInfoCount);
    for (auto& queue : out->queues) {
        if (asksPriority(queue.pNext)) continue;
        if (khr && (queue.queueFamilyIndex >= low.size() || !low[queue.queueFamilyIndex])) continue;
        out->priorities.push_back({VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR, queue.pNext, VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR});
        queue.pNext = &out->priorities.back();
    }
    return !out->priorities.empty();
}

}  // namespace apklayer::vulkan::priority
