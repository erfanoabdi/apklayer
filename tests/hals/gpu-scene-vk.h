/* gpu-scene.h's frame by a Vulkan game, for framegen-client.c and gpu-load.c: 3 shadow maps and the geometry (a draw an object), occlusion, lighting, bloom, the
 * last pass into the caller's buffer; every pass a render pass of its own with a barrier before it, the whole frame one vkQueueSubmit, as most games do. Two frames in
 * flight; the queue at LOW priority as an app's (QueuePriority.h). Shaders: gpu-scene-vk.vert and .frag, built by meson. Vulkan 1.3. */
#ifndef APKLAYER_GPU_SCENE_VK_H
#define APKLAYER_GPU_SCENE_VK_H
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
static const uint32_t vks_vert[] = {
#include "gpu-scene-vk.vert.h"
};
static const uint32_t vks_frag[] = {
#include "gpu-scene-vk.frag.h"
};

enum { VKS_GEOM, VKS_DEPTH, VKS_AO, VKS_LIGHT, VKS_BLOOM, VKS_MAP, VKS_IMAGES };
struct vks_image { VkImage image; VkImageView view; uint32_t w, h; };
struct vkscene {
    VkPhysicalDevice phys; VkDevice dev; VkQueue queue; VkPipelineLayout layout; VkDescriptorSet set;
    VkPipeline pipe[6];  /* by kind (the .frag); 0: the shadow maps */
    VkCommandBuffer cmd[2]; VkFence fence[2];
    struct vks_image im[VKS_IMAGES], out[8];
    int ready;  /* the images have their layout */
};
struct vks_push { float obj[4], view[4]; int kind, n, frame, shift; };
#define VKS_DO(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { printf("error scene Vulkan %d at line %d\n", r_, __LINE__); return -1; } } while (0)

static uint32_t vks_memory(const struct vkscene *v, uint32_t bits, VkMemoryPropertyFlags want)
{
    VkPhysicalDeviceMemoryProperties m;
    vkGetPhysicalDeviceMemoryProperties(v->phys, &m);
    for (uint32_t i = 0; i < m.memoryTypeCount; i++) if (bits & (1u << i) && (m.memoryTypes[i].propertyFlags & want) == want) return i;
    return 0;
}

/* fd >= 0: the caller's dmabuf (its own one is kept) */
static int vks_image(struct vkscene *v, struct vks_image *o, VkFormat f, uint32_t w, uint32_t h, int fd, uint64_t modifier, uint32_t stride, uint32_t offset)
{
    const int depth = f == VK_FORMAT_D32_SFLOAT;
    VkSubresourceLayout plane = { .offset = offset, .rowPitch = stride };
    VkImageDrmFormatModifierExplicitCreateInfoEXT mod = { VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT, NULL, modifier, 1, &plane };
    VkExternalMemoryImageCreateInfo ext = { VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO, &mod, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT };
    VkImageCreateInfo ii = { .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .pNext = fd >= 0 ? &ext : NULL, .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = { w, h, 1 }, .mipLevels = 1, .arrayLayers = 1,
        .samples = 1, .tiling = fd >= 0 ? VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT : VK_IMAGE_TILING_OPTIMAL,
        .usage = fd >= 0 ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_SAMPLED_BIT | (VkImageUsageFlags)(depth ? VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT : VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) };
    VKS_DO(vkCreateImage(v->dev, &ii, NULL, &o->image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(v->dev, o->image, &req);
    VkMemoryDedicatedAllocateInfo own = { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, NULL, o->image, VK_NULL_HANDLE };
    VkImportMemoryFdInfoKHR in = { VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, &own, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd >= 0 ? dup(fd) : -1 };
    VkMemoryAllocateInfo mi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, fd >= 0 ? (void *)&in : (void *)&own, req.size, vks_memory(v, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory mem;
    VKS_DO(vkAllocateMemory(v->dev, &mi, NULL, &mem));
    VKS_DO(vkBindImageMemory(v->dev, o->image, mem, 0));
    VkImageViewCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = o->image, .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = f,
        .subresourceRange = { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    VKS_DO(vkCreateImageView(v->dev, &vi, NULL, &o->view));
    o->w = w; o->h = h;
    return 0;
}

static int vks_pipeline(struct vkscene *v, VkShaderModule vs, VkShaderModule fs, int kind)
{
    const VkFormat f = kind == 3 || kind == 4 ? VK_FORMAT_R16G16B16A16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    VkPipelineRenderingCreateInfo ri = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO, .colorAttachmentCount = kind > 0, .pColorAttachmentFormats = &f,
        .depthAttachmentFormat = kind < 2 ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED };
    VkPipelineShaderStageCreateInfo st[2] = { { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = vs, .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = fs, .pName = "main" } };
    VkPipelineVertexInputStateCreateInfo vi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST };
    VkPipelineViewportStateCreateInfo vp = { .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, .viewportCount = 1, .scissorCount = 1 };
    VkPipelineRasterizationStateCreateInfo rs = { .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1 };
    VkPipelineMultisampleStateCreateInfo ms = { .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO, .rasterizationSamples = 1 };
    VkPipelineDepthStencilStateCreateInfo ds = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO, .depthTestEnable = kind < 2, .depthWriteEnable = kind < 2, .depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL };
    VkPipelineColorBlendAttachmentState ba = { .colorWriteMask = 15 };
    VkPipelineColorBlendStateCreateInfo cb = { .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO, .attachmentCount = kind > 0, .pAttachments = &ba };
    VkPipelineDynamicStateCreateInfo dy = { .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO, .dynamicStateCount = 2, .pDynamicStates = (VkDynamicState[]){ VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR } };
    VkGraphicsPipelineCreateInfo gi = { .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, .pNext = &ri, .stageCount = kind ? 2 : 1, .pStages = st, .pVertexInputState = &vi, .pInputAssemblyState = &ia,
        .pViewportState = &vp, .pRasterizationState = &rs, .pMultisampleState = &ms, .pDepthStencilState = &ds, .pColorBlendState = &cb, .pDynamicState = &dy, .layout = v->layout };
    VKS_DO(vkCreateGraphicsPipelines(v->dev, VK_NULL_HANDLE, 1, &gi, NULL, &v->pipe[kind]));
    return 0;
}

static int vks_init(struct vkscene *v)
{
    memset(v, 0, sizeof *v);
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3 };
    VkInstanceCreateInfo ci = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    VkInstance inst;
    VKS_DO(vkCreateInstance(&ci, NULL, &inst));
    VkPhysicalDevice all[8];
    uint32_t n = 8;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, all);
    if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || !n) { printf("error no Vulkan device\n"); return -1; }
    v->phys = all[0];
    for (uint32_t i = 0; i < n; i++) { VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(all[i], &p); if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) { v->phys = all[i]; break; } }
    VkDeviceQueueGlobalPriorityCreateInfoKHR low = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR, NULL, VK_QUEUE_GLOBAL_PRIORITY_LOW_KHR };
    VkDeviceQueueCreateInfo qi = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, &low, 0, 0, 1, (float[]){ 1 } };  /* family 0: graphics on every driver we know */
    VkPhysicalDeviceVulkan13Features f13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, .dynamicRendering = 1, .synchronization2 = 1 };
    const char *ext[] = { "VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf", "VK_EXT_image_drm_format_modifier", "VK_KHR_global_priority" };
    VkDeviceCreateInfo di = { .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &f13, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .enabledExtensionCount = 4, .ppEnabledExtensionNames = ext };
    VKS_DO(vkCreateDevice(v->phys, &di, NULL, &v->dev));
    vkGetDeviceQueue(v->dev, 0, 0, &v->queue);
    if (vks_image(v, &v->im[VKS_GEOM], VK_FORMAT_R8G8B8A8_UNORM, 1920, 1080, -1, 0, 0, 0) || vks_image(v, &v->im[VKS_DEPTH], VK_FORMAT_D32_SFLOAT, 1920, 1080, -1, 0, 0, 0)
        || vks_image(v, &v->im[VKS_AO], VK_FORMAT_R8G8B8A8_UNORM, 960, 540, -1, 0, 0, 0) || vks_image(v, &v->im[VKS_LIGHT], VK_FORMAT_R16G16B16A16_SFLOAT, 1920, 1080, -1, 0, 0, 0)
        || vks_image(v, &v->im[VKS_BLOOM], VK_FORMAT_R16G16B16A16_SFLOAT, 960, 540, -1, 0, 0, 0) || vks_image(v, &v->im[VKS_MAP], VK_FORMAT_D32_SFLOAT, 2048, 2048, -1, 0, 0, 0)) return -1;
    VkSamplerCreateInfo si = { .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO, .addressModeU = 2, .addressModeV = 2, .addressModeW = 2 };
    VkSampler sampler;
    VKS_DO(vkCreateSampler(v->dev, &si, NULL, &sampler));
    VkDescriptorSetLayoutBinding bi = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VKS_IMAGES, VK_SHADER_STAGE_FRAGMENT_BIT, NULL };
    VkDescriptorSetLayoutCreateInfo li = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, .bindingCount = 1, .pBindings = &bi };
    VkDescriptorSetLayout sl;
    VKS_DO(vkCreateDescriptorSetLayout(v->dev, &li, NULL, &sl));
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(struct vks_push) };
    VkPipelineLayoutCreateInfo pi = { .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, .setLayoutCount = 1, .pSetLayouts = &sl, .pushConstantRangeCount = 1, .pPushConstantRanges = &pr };
    VKS_DO(vkCreatePipelineLayout(v->dev, &pi, NULL, &v->layout));
    VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VKS_IMAGES };
    VkDescriptorPoolCreateInfo dp = { .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, .maxSets = 1, .poolSizeCount = 1, .pPoolSizes = &ps };
    VkDescriptorPool pool;
    VKS_DO(vkCreateDescriptorPool(v->dev, &dp, NULL, &pool));
    VkDescriptorSetAllocateInfo da = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, NULL, pool, 1, &sl };
    VKS_DO(vkAllocateDescriptorSets(v->dev, &da, &v->set));
    VkDescriptorImageInfo ims[VKS_IMAGES];
    for (int i = 0; i < VKS_IMAGES; i++) ims[i] = (VkDescriptorImageInfo){ sampler, v->im[i].view, VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet wr = { .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, .dstSet = v->set, .descriptorCount = VKS_IMAGES, .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, .pImageInfo = ims };
    vkUpdateDescriptorSets(v->dev, 1, &wr, 0, NULL);
    VkShaderModuleCreateInfo mv = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vks_vert, .pCode = vks_vert }, mf = { .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, .codeSize = sizeof vks_frag, .pCode = vks_frag };
    VkShaderModule vs, fs;
    VKS_DO(vkCreateShaderModule(v->dev, &mv, NULL, &vs));
    VKS_DO(vkCreateShaderModule(v->dev, &mf, NULL, &fs));
    for (int i = 0; i < 6; i++) if (vks_pipeline(v, vs, fs, i)) return -1;
    VkCommandPoolCreateInfo cp = { .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT };
    VkCommandPool cpool;
    VKS_DO(vkCreateCommandPool(v->dev, &cp, NULL, &cpool));
    VkCommandBufferAllocateInfo ca = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, cpool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2 };
    VKS_DO(vkAllocateCommandBuffers(v->dev, &ca, v->cmd));
    VkFenceCreateInfo fi = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, .flags = VK_FENCE_CREATE_SIGNALED_BIT };
    for (int i = 0; i < 2; i++) VKS_DO(vkCreateFence(v->dev, &fi, NULL, &v->fence[i]));
    return 0;
}

static void vks_barrier(VkCommandBuffer c, VkImage image, int depth)  /* image: from no layout; none: after the passes before */
{
    VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT };
    VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_IGNORED,
        VK_QUEUE_FAMILY_IGNORED, image, { depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    vkCmdPipelineBarrier(c, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, !image, &mb, 0, NULL, image ? 1 : 0, &ib);
}

static void vks_pass(const struct vkscene *v, VkCommandBuffer c, int kind, const struct vks_image *color, const struct vks_image *depth, int n, int objects, int frame, int shift, float view)
{
    const struct vks_image *t = color ? color : depth;
    vks_barrier(c, VK_NULL_HANDLE, 0);
    VkRenderingAttachmentInfo ca = { .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO, .imageView = color ? color->view : VK_NULL_HANDLE, .imageLayout = VK_IMAGE_LAYOUT_GENERAL, .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, .storeOp = VK_ATTACHMENT_STORE_OP_STORE };
    VkRenderingAttachmentInfo da = ca;
    da.imageView = depth ? depth->view : VK_NULL_HANDLE; da.clearValue.depthStencil.depth = 1;
    VkRenderingInfo ri = { .sType = VK_STRUCTURE_TYPE_RENDERING_INFO, .renderArea = { { 0, 0 }, { t->w, t->h } }, .layerCount = 1, .colorAttachmentCount = color != NULL, .pColorAttachments = &ca, .pDepthAttachment = depth ? &da : NULL };
    vkCmdBeginRendering(c, &ri);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, v->pipe[kind]);
    vkCmdSetViewport(c, 0, 1, &(VkViewport){ 0, 0, (float)t->w, (float)t->h, 0, 1 });
    vkCmdSetScissor(c, 0, 1, &ri.renderArea);
    for (int i = 0; i < (kind < 2 ? objects : 1); i++) {
        double a = i * 2.4 + frame * 0.01;
        struct vks_push p = { { (float)(sin(a) * (1 + i % 7)), (float)(cos(a * 1.3) * 2.5), (float)(sin(a * 0.7) * 3 + 1), 0.4f + 0.1f * (float)(i % 5) }, { view, 0, 0, 0 }, kind, n, frame, shift };
        vkCmdPushConstants(c, v->layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof p, &p);
        vkCmdDraw(c, kind < 2 ? 16 * 16 * 6 : 3, 1, 0, 0);
    }
    vkCmdEndRendering(c);
}

static int vks_wait(const struct vkscene *v, int i) { return vkWaitForFences(v->dev, 1, &v->fence[i & 1], VK_TRUE, 1000000000) == VK_SUCCESS ? 0 : -1; }

/* submits frame number i (its fence: vks_wait), whose last pass goes to out (NULL: none), the pattern moved by shift */
static int vks_draw(struct vkscene *v, double k, int i, int shift, const struct vks_image *out)
{
    const int objects = (int)(60 * k) + 20, samples = (int)(12 * k) + 4, lights = (int)(24 * k) + 4;
    VkCommandBuffer c = v->cmd[i & 1];
    if (vks_wait(v, i)) return -1;
    VKS_DO(vkResetFences(v->dev, 1, &v->fence[i & 1]));
    VkCommandBufferBeginInfo bi = { .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT };
    VKS_DO(vkBeginCommandBuffer(c, &bi));
    if (!v->ready) for (int j = 0; j < VKS_IMAGES; j++) vks_barrier(c, v->im[j].image, j == VKS_DEPTH || j == VKS_MAP);
    v->ready = 1;
    if (out) vks_barrier(c, out->image, 0);  /* its old picture is not needed */
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, v->layout, 0, 1, &v->set, 0, NULL);
    for (int j = 1; j <= 3; j++) vks_pass(v, c, 0, NULL, &v->im[VKS_MAP], 0, objects, i, 0, 0.12f * (float)j);
    vks_pass(v, c, 1, &v->im[VKS_GEOM], &v->im[VKS_DEPTH], 0, objects, i, 0, 0);
    vks_pass(v, c, 2, &v->im[VKS_AO], NULL, samples, 0, i, 0, 0);
    vks_pass(v, c, 3, &v->im[VKS_LIGHT], NULL, lights, 0, i, 0, 0);
    vks_pass(v, c, 4, &v->im[VKS_BLOOM], NULL, 0, 0, i, 0, 0);
    if (out) vks_pass(v, c, 5, out, NULL, 0, 0, i, shift, 0);
    VKS_DO(vkEndCommandBuffer(c));
    VkSubmitInfo si = { .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &c };
    VKS_DO(vkQueueSubmit(v->queue, 1, &si, v->fence[i & 1]));
    return 0;
}

static __attribute__((unused)) double vks_time(void *v, double k)
{
    static int i;
    double t[5];
    for (int j = 0; j < 5; j++, i++) {
        double a = scene_now();
        if (vks_draw(v, k, i, 0, NULL) || vks_wait(v, i)) return 1e9;
        a = (scene_now() - a) * 1000;
        int m = j;
        for (; m && t[m - 1] > a; m--) t[m] = t[m - 1];
        t[m] = a;
    }
    return t[2];
}
#endif
