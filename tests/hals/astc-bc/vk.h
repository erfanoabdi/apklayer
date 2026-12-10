// vulkan-astc-bc-test: the Vulkan side. The texture emulation is called as Android's loader calls the HAL (instanceProc/deviceProc first, the
// host loader's entry otherwise; images through createImage/destroyImage), either compiled in (tests/hals/astc-bc/build.sh) or taken from a
// built vulkan.apklayer.so loaded with bionic_translation (--hal, hal-so.h).
#pragma once
#include "../../../aosp/hals/graphics/vulkan/TextureEmulation.h"
#include <dlfcn.h>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace tx = apklayer::vulkan::textures;

// the HAL's texture-emulation entry points (TextureEmulation.h)
struct Hal {
    PFN_vkVoidFunction (*instanceProc)(const char*);
    void (*prepare)(VkPhysicalDevice, const VkDeviceCreateInfo*, tx::DeviceRequest*);
    void (*created)(VkPhysicalDevice, VkDevice, tx::DeviceRequest*, VkResult);
    void (*destroyed)(VkDevice);
    PFN_vkVoidFunction (*deviceProc)(VkDevice, const char*);
    bool (*createImage)(VkDevice, const VkImageCreateInfo*, VkImage*, VkResult*);
    bool (*destroyImage)(VkDevice, VkImage);
};

struct Vk {
    Hal hal;
    void* lib = nullptr;
    VkInstance instance = VK_NULL_HANDLE;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    VkPhysicalDeviceProperties props;
    VkPhysicalDeviceMemoryProperties memory;
    VkDevice device = VK_NULL_HANDLE;
    VkQueue queue = VK_NULL_HANDLE;
    uint32_t family = 0;
    VkCommandPool pool = VK_NULL_HANDLE;

    template<class T> T sym(const char* name) { return reinterpret_cast<T>(dlsym(lib, name)); }
    template<class T> T dev(const char* name) {  // what the loader would hand the app
        if (PFN_vkVoidFunction f = hal.deviceProc(device, name)) return reinterpret_cast<T>(f);
        return reinterpret_cast<T>(sym<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr")(device, name));
    }
    template<class T> T inst(const char* name) {
        if (PFN_vkVoidFunction f = hal.instanceProc(name)) return reinterpret_cast<T>(f);
        return sym<T>(name);
    }
#define VK(name) dev<PFN_##name>(#name)

    // 0 ok, 77 skip
    int init(const char* gpuName) {
        lib = dlopen("libvulkan.so.1", RTLD_NOW);
        if (!lib) { printf("SKIP no host Vulkan loader\n"); return 77; }
        VkApplicationInfo app = {VK_STRUCTURE_TYPE_APPLICATION_INFO, nullptr, "vulkan-astc-bc-test", 1, nullptr, 0, VK_API_VERSION_1_3};
        VkInstanceCreateInfo ici = {VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, nullptr, 0, &app};
        if (sym<PFN_vkCreateInstance>("vkCreateInstance")(&ici, nullptr, &instance) != VK_SUCCESS) { printf("SKIP no Vulkan instance\n"); return 77; }
        uint32_t n = 0;
        sym<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(instance, &n, nullptr);
        std::vector<VkPhysicalDevice> gpus(n);
        sym<PFN_vkEnumeratePhysicalDevices>("vkEnumeratePhysicalDevices")(instance, &n, gpus.data());
        for (VkPhysicalDevice p : gpus) {
            sym<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(p, &props);
            if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU && (!gpuName || strstr(props.deviceName, gpuName))) { gpu = p; break; }
        }
        if (!gpu) { printf("SKIP no matching Vulkan device\n"); return 77; }
        sym<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties")(gpu, &props);
        sym<PFN_vkGetPhysicalDeviceMemoryProperties>("vkGetPhysicalDeviceMemoryProperties")(gpu, &memory);
        VkPhysicalDeviceFeatures real = {}, reported = {};
        sym<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures")(gpu, &real);
        inst<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures")(gpu, &reported);
        printf("device %s (driver 0x%x): ASTC %d BC %d (host), ASTC %d (reported)\n", props.deviceName, props.driverVersion,
               real.textureCompressionASTC_LDR, real.textureCompressionBC, reported.textureCompressionASTC_LDR);
        uint32_t qn = 0;
        sym<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties")(gpu, &qn, nullptr);
        std::vector<VkQueueFamilyProperties> qf(qn);
        sym<PFN_vkGetPhysicalDeviceQueueFamilyProperties>("vkGetPhysicalDeviceQueueFamilyProperties")(gpu, &qn, qf.data());
        while (family < qn && !(qf[family].queueFlags & VK_QUEUE_GRAPHICS_BIT)) family++;  // the queue a game draws on: decodes share it
        float priority = 1;
        VkDeviceQueueCreateInfo qci = {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, nullptr, 0, family, 1, &priority};
        VkPhysicalDeviceFeatures want = {};
        want.textureCompressionASTC_LDR = VK_TRUE;
        VkDeviceCreateInfo dci = {VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, nullptr, 0, 1, &qci, 0, nullptr, 0, nullptr, &want};
        tx::DeviceRequest request;
        hal.prepare(gpu, &dci, &request);
        VkResult r = sym<PFN_vkCreateDevice>("vkCreateDevice")(gpu, &dci, nullptr, &device);
        hal.created(gpu, r == VK_SUCCESS ? device : VK_NULL_HANDLE, &request, r);
        if (r != VK_SUCCESS) { printf("FAIL vkCreateDevice %d\n", r); return 1; }
        VK(vkGetDeviceQueue)(device, family, 0, &queue);
        VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
        VK(vkCreateCommandPool)(device, &pci, nullptr, &pool);
        return 0;
    }
    void finish() {
        VK(vkDestroyCommandPool)(device, pool, nullptr);
        hal.destroyed(device);
        sym<PFN_vkDestroyDevice>("vkDestroyDevice")(device, nullptr);
        sym<PFN_vkDestroyInstance>("vkDestroyInstance")(instance, nullptr);
    }

    uint32_t type(uint32_t bits, VkMemoryPropertyFlags flags) {
        for (uint32_t i = 0; i < memory.memoryTypeCount; i++)
            if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
        return 0;
    }
    VkDeviceMemory allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags flags) {
        VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type(req.memoryTypeBits, flags)};
        VkDeviceMemory m = VK_NULL_HANDLE;
        VK(vkAllocateMemory)(device, &mai, nullptr, &m);
        return m;
    }

    struct Buffer { VkBuffer buffer = VK_NULL_HANDLE; VkDeviceMemory memory = VK_NULL_HANDLE; uint8_t* data = nullptr; VkDeviceSize size = 0; };
    Buffer buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool deviceLocal = false) {  // host-visible and mapped, or device-local
        Buffer b;
        b.size = size;
        VkBufferCreateInfo bci = {VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, usage};
        VK(vkCreateBuffer)(device, &bci, nullptr, &b.buffer);
        VkMemoryRequirements req;
        VK(vkGetBufferMemoryRequirements)(device, b.buffer, &req);
        b.memory = allocate(req, deviceLocal ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK(vkBindBufferMemory)(device, b.buffer, b.memory, 0);
        if (!deviceLocal) VK(vkMapMemory)(device, b.memory, 0, size, 0, reinterpret_cast<void**>(&b.data));
        return b;
    }
    void destroy(Buffer& b) {
        VK(vkDestroyBuffer)(device, b.buffer, nullptr);
        VK(vkFreeMemory)(device, b.memory, nullptr);
        b = {};
    }

    VkCommandBuffer begin() {
        VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cb;
        VK(vkAllocateCommandBuffers)(device, &cai, &cb);
        VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
        VK(vkBeginCommandBuffer)(cb, &bi);
        return cb;
    }
    bool submit(VkCommandBuffer cb) {  // and wait
        VK(vkEndCommandBuffer)(cb);
        VkSubmitInfo si = {VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cb};
        bool ok = VK(vkQueueSubmit)(queue, 1, &si, VK_NULL_HANDLE) == VK_SUCCESS && VK(vkQueueWaitIdle)(queue) == VK_SUCCESS;
        VK(vkFreeCommandBuffers)(device, pool, 1, &cb);
        return ok;
    }
    void barrier(VkCommandBuffer cb, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst,
                 VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage, uint32_t level = 0, uint32_t levels = VK_REMAINING_MIP_LEVELS) {
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, src, dst, from, to, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
                                  image, {VK_IMAGE_ASPECT_COLOR_BIT, level, levels, 0, VK_REMAINING_ARRAY_LAYERS}};
        VK(vkCmdPipelineBarrier)(cb, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
    }

    // a compute pipeline: binding 0 a combined image sampler, binding 1 a storage buffer, `push` bytes of push constants
    struct Compute { VkDescriptorSetLayout set; VkPipelineLayout layout; VkPipeline pipeline; VkDescriptorPool pool; VkDescriptorSet descriptors; };
    Compute compute(const uint32_t* code, size_t bytes, uint32_t push) {
        Compute c = {};
        VkDescriptorSetLayoutBinding bindings[2] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                    {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo sci = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, bindings};
        VK(vkCreateDescriptorSetLayout)(device, &sci, nullptr, &c.set);
        VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, push};
        VkPipelineLayoutCreateInfo lci = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &c.set, 1, &range};
        VK(vkCreatePipelineLayout)(device, &lci, nullptr, &c.layout);
        VkShaderModuleCreateInfo mci = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, bytes, code};
        VkShaderModule module;
        VK(vkCreateShaderModule)(device, &mci, nullptr, &module);
        VkComputePipelineCreateInfo pci = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
                                           {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main"},
                                           c.layout};
        VK(vkCreateComputePipelines)(device, VK_NULL_HANDLE, 1, &pci, nullptr, &c.pipeline);
        VK(vkDestroyShaderModule)(device, module, nullptr);
        VkDescriptorPoolSize sizes[2] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
        VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 2, sizes};
        VK(vkCreateDescriptorPool)(device, &dpi, nullptr, &c.pool);
        VkDescriptorSetAllocateInfo dai = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, c.pool, 1, &c.set};
        VK(vkAllocateDescriptorSets)(device, &dai, &c.descriptors);
        return c;
    }
    void bind(Compute& c, VkSampler sampler, VkImageView view, VkBuffer out) {
        VkDescriptorImageInfo ii = {sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkDescriptorBufferInfo bi = {out, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c.descriptors, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii},
                                     {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, c.descriptors, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi}};
        VK(vkUpdateDescriptorSets)(device, 2, w, 0, nullptr);
    }
    void destroy(Compute& c) {
        VK(vkDestroyDescriptorPool)(device, c.pool, nullptr);
        VK(vkDestroyPipeline)(device, c.pipeline, nullptr);
        VK(vkDestroyPipelineLayout)(device, c.layout, nullptr);
        VK(vkDestroyDescriptorSetLayout)(device, c.set, nullptr);
    }
    VkSampler sampler(VkFilter filter) {
        VkSamplerCreateInfo sci = {VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, nullptr, 0, filter, filter,
                                   filter == VK_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST,
                                   VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT, 0, VK_FALSE, 1,
                                   VK_FALSE, VK_COMPARE_OP_ALWAYS, 0, VK_LOD_CLAMP_NONE, VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK, VK_FALSE};
        VkSampler s;
        VK(vkCreateSampler)(device, &sci, nullptr, &s);
        return s;
    }
};
