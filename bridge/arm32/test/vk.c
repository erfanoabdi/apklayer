/* Vulkan from arm32 code without a window: a buffer filled by the GPU and read through mapped memory, then written through it and copied by the GPU. */
#include <jni.h>
#include <stdio.h>
#include <string.h>
#include <vulkan/vulkan.h>
#define OK(x) do { VkResult r = (x); if (r) { snprintf(text, sizeof text, "%s = %d", #x, r); return (*e)->NewStringUTF(e, text); } } while (0)
#define FAIL(...) do { snprintf(text, sizeof text, __VA_ARGS__); return (*e)->NewStringUTF(e, text); } while (0)
static char text[600];
JNIEXPORT jstring JNICALL Java_hello_arm32_Vk_run(JNIEnv *e, jclass c)
{
    (void)c;
    VkInstance instance; VkPhysicalDevice all[8]; VkDevice device; VkQueue queue; uint32_t n = 8;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "arm32", .apiVersion = VK_API_VERSION_1_1};
    OK(vkCreateInstance(&(VkInstanceCreateInfo){.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app}, 0, &instance));
    OK(vkEnumeratePhysicalDevices(instance, &n, all));
    VkPhysicalDeviceDriverProperties driver = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2 = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &driver};
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(all[0], &p); vkGetPhysicalDeviceProperties2(all[0], &p2);
    if (strcmp(p.deviceName, p2.properties.deviceName) || !driver.driverName[0] || p.limits.minMemoryMapAlignment < 64 || p.limits.nonCoherentAtomSize > 4096) FAIL("properties: %s / %s, %s", p.deviceName, p2.properties.deviceName, driver.driverName);
    float one = 1;
    VkDeviceQueueCreateInfo q = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueCount = 1, .pQueuePriorities = &one};
    OK(vkCreateDevice(all[0], &(VkDeviceCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &q}, 0, &device));
    PFN_vkGetDeviceQueue getQueue = (PFN_vkGetDeviceQueue)vkGetDeviceProcAddr(device, "vkGetDeviceQueue");
    if (!getQueue || vkGetDeviceProcAddr(device, "vkNoSuchThing")) FAIL("vkGetDeviceProcAddr");
    getQueue(device, 0, 0, &queue);
    VkPhysicalDeviceMemoryProperties mem; vkGetPhysicalDeviceMemoryProperties(all[0], &mem);
    const uint32_t size = 1 << 20, want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkBuffer b[2]; VkDeviceMemory m[2]; uint32_t *at[2];
    for (int i = 0; i < 2; i++) {
        OK(vkCreateBuffer(device, &(VkBufferCreateInfo){.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT}, 0, &b[i]));
        VkMemoryRequirements need; vkGetBufferMemoryRequirements(device, b[i], &need);
        uint32_t t = 0; while (t < mem.memoryTypeCount && !((need.memoryTypeBits >> t & 1) && (mem.memoryTypes[t].propertyFlags & want) == want)) t++;
        OK(vkAllocateMemory(device, &(VkMemoryAllocateInfo){.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = need.size, .memoryTypeIndex = t}, 0, &m[i]));
        OK(vkBindBufferMemory(device, b[i], m[i], 0));
        OK(vkMapMemory(device, m[i], 256 * i, VK_WHOLE_SIZE, 0, (void **)&at[i]));
    }
    at[1] -= 64;
    for (uint32_t i = 0; i < size / 4; i++) at[1][i] = i * 7;
    VkCommandPool pool; VkCommandBuffer cb[2];
    OK(vkCreateCommandPool(device, &(VkCommandPoolCreateInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO}, 0, &pool));
    OK(vkAllocateCommandBuffers(device, &(VkCommandBufferAllocateInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool, .commandBufferCount = 2}, cb));
    for (int i = 0; i < 2; i++) {
        OK(vkBeginCommandBuffer(cb[i], &(VkCommandBufferBeginInfo){.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO}));
        if (!i) vkCmdFillBuffer(cb[i], b[0], 0, size / 2, 0xabcd1234);
        else vkCmdCopyBuffer(cb[i], b[1], b[0], 1, &(VkBufferCopy){0, size / 2, size / 2});
        OK(vkEndCommandBuffer(cb[i]));
    }
    VkFence fence; OK(vkCreateFence(device, &(VkFenceCreateInfo){.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}, 0, &fence));
    OK(vkQueueSubmit(queue, 1, &(VkSubmitInfo){.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 2, .pCommandBuffers = cb}, fence));
    OK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ull));
    for (uint32_t i = 0; i < size / 4; i++) { uint32_t x = i < size / 8 ? 0xabcd1234 : (i - size / 8) * 7; if (at[0][i] != x) FAIL("word %u is %08x, expected %08x", i, at[0][i], x); }
    for (int i = 0; i < 2; i++) { vkUnmapMemory(device, m[i]); if (i) { uint32_t *again; OK(vkMapMemory(device, m[1], 0, size, 0, (void **)&again)); if (again[5] != 35) FAIL("mapped again: %u", again[5]); } vkDestroyBuffer(device, b[i], 0); vkFreeMemory(device, m[i], 0); }
    vkDestroyFence(device, fence, 0); vkDestroyCommandPool(device, pool, 0); vkDestroyDevice(device, 0); vkDestroyInstance(instance, 0);
    FAIL("PASS Vulkan %s, %s %s", p.deviceName, driver.driverName, driver.driverInfo);
}
