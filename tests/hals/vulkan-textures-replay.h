// The command buffer side of the HAL's texture emulation (TextureCommands.cpp), part of vulkan-textures-test: what the HAL binds
// again after a decode is the compute state of that command buffer, across interleaved buffers, a full ring of kept calls, a free and
// reallocation, a destroyed pool, and threads that allocate and free beside each other (the per-thread command lookup,
// APKLAYER_VK_COMMAND_CACHE=off without it). Also: the lock-free image filter forgets no emulated image (APKLAYER_VK_IMAGE_FILTER=off).
// Included once, after CHECK/dev/sym/gDevice.
#include "../../aosp/hals/graphics/vulkan/TextureState.h"
#include <string>
#include <thread>

namespace replay {

static VkPipelineLayout appLayout;
static VkPipeline appPipeline;
static std::string restored;  // the app's compute state as the HAL bound it through the device's table (the decoder's own calls are left out)
static PFN_vkCmdBindPipeline realPipeline;
static PFN_vkCmdBindDescriptorSets realSets;
static PFN_vkCmdPushConstants realPush;

static VKAPI_ATTR void VKAPI_CALL onPipeline(VkCommandBuffer c, VkPipelineBindPoint point, VkPipeline pipeline) {
    if (pipeline == appPipeline) restored += "P ";
    realPipeline(c, point, pipeline);
}
static VKAPI_ATTR void VKAPI_CALL onSets(VkCommandBuffer c, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first, uint32_t count,
                                         const VkDescriptorSet* sets, uint32_t offsetCount, const uint32_t* offsets) {
    if (layout == appLayout) restored += "S" + std::to_string(offsetCount ? offsets[0] : 0) + " ";
    realSets(c, point, layout, first, count, sets, offsetCount, offsets);
}
static VKAPI_ATTR void VKAPI_CALL onPush(VkCommandBuffer c, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset, uint32_t size,
                                         const void* values) {
    if (layout == appLayout) restored += "c" + std::to_string(*static_cast<const uint32_t*>(values)) + " ";
    realPush(c, layout, stages, offset, size, values);
}

static void run(VkPhysicalDevice gpu, uint32_t family) {
    printf("round command state replay\n");
    // an empty compute shader
    static const uint32_t code[] = {0x07230203, 0x00010000, 0, 5, 0, 0x00020011, 1, 0x0003000E, 0, 1, 0x0005000F, 5, 1, 0x6E69616D, 0,
                                    0x00060010, 1, 17, 1, 1, 1, 0x00020013, 2, 0x00030021, 3, 2, 0x00050036, 2, 1, 0, 3, 0x000200F8, 4,
                                    0x000100FD, 0x00010038};
    VkDescriptorSetLayoutBinding binding = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_COMPUTE_BIT};
    VkDescriptorSetLayoutCreateInfo sli = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &binding};
    VkDescriptorSetLayout setLayout;
    dev<PFN_vkCreateDescriptorSetLayout>("vkCreateDescriptorSetLayout")(gDevice, &sli, nullptr, &setLayout);
    VkPushConstantRange range = {VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pli = {VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &setLayout, 1, &range};
    dev<PFN_vkCreatePipelineLayout>("vkCreatePipelineLayout")(gDevice, &pli, nullptr, &appLayout);
    VkShaderModuleCreateInfo smi = {VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, sizeof code, code};
    VkShaderModule module;
    dev<PFN_vkCreateShaderModule>("vkCreateShaderModule")(gDevice, &smi, nullptr, &module);
    VkComputePipelineCreateInfo cpi = {VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0,
        {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, module, "main"}, appLayout};
    CHECK(dev<PFN_vkCreateComputePipelines>("vkCreateComputePipelines")(gDevice, VK_NULL_HANDLE, 1, &cpi, nullptr, &appPipeline) == VK_SUCCESS, "pipeline");
    VkDescriptorPoolSize poolSize = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC, 1};
    VkDescriptorPoolCreateInfo dpi = {VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 1, 1, &poolSize};
    VkDescriptorPool descriptors;
    dev<PFN_vkCreateDescriptorPool>("vkCreateDescriptorPool")(gDevice, &dpi, nullptr, &descriptors);
    VkDescriptorSetAllocateInfo dsa = {VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, descriptors, 1, &setLayout};
    VkDescriptorSet set;
    dev<PFN_vkAllocateDescriptorSets>("vkAllocateDescriptorSets")(gDevice, &dsa, &set);

    // many emulated images, half destroyed, the rest later: the filter must know every one of them, in any order
    VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_ASTC_4x4_UNORM_BLOCK, {4, 4, 1}, 1, 1,
                            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    std::vector<VkImage> many(300);
    VkResult r;
    for (VkImage& i : many) CHECK(tx::createImage(gDevice, &ci, &i, &r) && r == VK_SUCCESS, "createImage %d", r);
    for (size_t i = 0; i < many.size(); i += 2) CHECK(tx::destroyImage(gDevice, many[i]), "emulated image %zu not found", i);
    for (size_t i = 1; i < many.size(); i += 2) CHECK(tx::findImage(many[i], nullptr), "emulated image %zu not found", i);
    for (size_t i = 1; i < many.size(); i += 2) CHECK(tx::destroyImage(gDevice, many[i]), "emulated image %zu not destroyed", i);

    VkImage image;
    CHECK(tx::createImage(gDevice, &ci, &image, &r) && r == VK_SUCCESS, "createImage %d", r);
    VkMemoryRequirements req;
    dev<PFN_vkGetImageMemoryRequirements>("vkGetImageMemoryRequirements")(gDevice, image, &req);
    uint32_t type = 0;
    while (!(req.memoryTypeBits & (1u << type))) type++;
    VkMemoryAllocateInfo mai = {VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, type};
    VkDeviceMemory memory;
    dev<PFN_vkAllocateMemory>("vkAllocateMemory")(gDevice, &mai, nullptr, &memory);
    dev<PFN_vkBindImageMemory>("vkBindImageMemory")(gDevice, image, memory, 0);

    auto createPool = dev<PFN_vkCreateCommandPool>("vkCreateCommandPool");
    auto destroyPool = dev<PFN_vkDestroyCommandPool>("vkDestroyCommandPool");
    auto allocate = dev<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers");
    auto release = dev<PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers");
    auto begin = dev<PFN_vkBeginCommandBuffer>("vkBeginCommandBuffer");
    auto bind = dev<PFN_vkCmdBindPipeline>("vkCmdBindPipeline");
    auto bindSets = dev<PFN_vkCmdBindDescriptorSets>("vkCmdBindDescriptorSets");
    auto push = dev<PFN_vkCmdPushConstants>("vkCmdPushConstants");
    auto barrier = dev<PFN_vkCmdPipelineBarrier>("vkCmdPipelineBarrier");
    VkCommandPoolCreateInfo pci = {VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, nullptr, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, family};
    VkCommandPool pool;
    createPool(gDevice, &pci, nullptr, &pool);
    VkCommandBufferAllocateInfo cai = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
    VkCommandBuffer cb[2];
    allocate(gDevice, &cai, cb);
    VkCommandBufferBeginInfo bi = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};

    tx::Device* d = tx::findDevice(gDevice);
    realPipeline = d->vk.vkCmdBindPipeline; d->vk.vkCmdBindPipeline = onPipeline;
    realSets = d->vk.vkCmdBindDescriptorSets; d->vk.vkCmdBindDescriptorSets = onSets;
    realPush = d->vk.vkCmdPushConstants; d->vk.vkCmdPushConstants = onPush;
    auto decode = [&](VkCommandBuffer c) {  // an upload layout, then readable: the decoder runs and the app's state is bound again
        VkImageMemoryBarrier b = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED,
                                  VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, image,
                                  {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        barrier(c, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        restored.clear();
        barrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        return restored;
    };
    auto value = [&](VkCommandBuffer c, uint32_t v) { push(c, appLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, 4, &v); };
    auto sets = [&](VkCommandBuffer c, uint32_t offset) { bindSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, appLayout, 0, 1, &set, 1, &offset); };
    auto expect = [&](const char* what, const std::string& got, const std::string& want) {
        CHECK(got == want, "%s: bound again '%s', want '%s'", what, got.c_str(), want.c_str());
    };

    begin(cb[0], &bi); begin(cb[1], &bi);
    bind(cb[0], VK_PIPELINE_BIND_POINT_COMPUTE, appPipeline);
    value(cb[0], 1); value(cb[1], 2); sets(cb[0], 0); value(cb[1], 3);
    expect("first buffer", decode(cb[0]), "P S0 c1 ");
    expect("second buffer", decode(cb[1]), "c2 c3 ");
    std::string kept = "P S0 ";
    for (uint32_t v = 10; v < 50; v++) value(cb[0], v);  // more than the HAL keeps: the last 16, oldest first
    for (uint32_t v = 34; v < 50; v++) kept += "c" + std::to_string(v) + " ";
    expect("full ring", decode(cb[0]), kept);
    begin(cb[0], &bi);
    expect("after begin", decode(cb[0]), "");
    value(cb[0], 5);
    expect("after begin and push", decode(cb[0]), "c5 ");

    VkCommandBuffer old = cb[0];
    release(gDevice, pool, 1, &cb[0]);
    cai.commandBufferCount = 1;
    allocate(gDevice, &cai, &cb[0]);
    printf("freed and allocated again: %s handle\n", cb[0] == old ? "the same" : "another");
    begin(cb[0], &bi);
    value(cb[0], 6);
    expect("after free", decode(cb[0]), "c6 ");

    old = cb[0];
    value(cb[0], 7);  // the thread's last buffer, then gone with its pool
    destroyPool(gDevice, pool, nullptr);
    createPool(gDevice, &pci, nullptr, &pool);
    cai.commandPool = pool;
    allocate(gDevice, &cai, &cb[0]);
    printf("pool destroyed and a buffer allocated: %s handle\n", cb[0] == old ? "the same" : "another");
    begin(cb[0], &bi);
    value(cb[0], 8);
    expect("after pool destroy", decode(cb[0]), "c8 ");

    d->vk.vkCmdBindPipeline = realPipeline; d->vk.vkCmdBindDescriptorSets = realSets; d->vk.vkCmdPushConstants = realPush;

    // threads that allocate, record and free beside each other (a stale lookup is a use after free: build with -fsanitize=address)
    std::vector<std::thread> threads;
    for (int t = 0; t < 4; t++)
        threads.emplace_back([&] {
            VkCommandPool own;
            createPool(gDevice, &pci, nullptr, &own);
            VkCommandBufferAllocateInfo info = {VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, own, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 2};
            VkCommandBuffer mine[2];
            allocate(gDevice, &info, mine);
            for (uint32_t i = 0; i < 2000; i++) {
                VkCommandBuffer& c = mine[i & 1];
                begin(c, &bi);
                bind(c, VK_PIPELINE_BIND_POINT_COMPUTE, appPipeline);
                for (uint32_t v = 0; v < 20; v++) { value(c, v); sets(c, 0); }
                if (i % 3 == 0) { release(gDevice, own, 1, &c); info.commandBufferCount = 1; allocate(gDevice, &info, &c); }
            }
            destroyPool(gDevice, own, nullptr);
        });
    for (std::thread& t : threads) t.join();

    destroyPool(gDevice, pool, nullptr);
    CHECK(tx::destroyImage(gDevice, image), "destroyImage");
    dev<PFN_vkFreeMemory>("vkFreeMemory")(gDevice, memory, nullptr);
    dev<PFN_vkDestroyDescriptorPool>("vkDestroyDescriptorPool")(gDevice, descriptors, nullptr);
    dev<PFN_vkDestroyPipeline>("vkDestroyPipeline")(gDevice, appPipeline, nullptr);
    dev<PFN_vkDestroyShaderModule>("vkDestroyShaderModule")(gDevice, module, nullptr);
    dev<PFN_vkDestroyPipelineLayout>("vkDestroyPipelineLayout")(gDevice, appLayout, nullptr);
    dev<PFN_vkDestroyDescriptorSetLayout>("vkDestroyDescriptorSetLayout")(gDevice, setLayout, nullptr);
}

}  // namespace replay
