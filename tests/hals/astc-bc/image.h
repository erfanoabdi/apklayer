// vulkan-astc-bc-test: an ASTC image made, uploaded and read the way an app does, through the HAL's emulation
#pragma once
#include "vk.h"
#include "pictures.h"
#include "shaders.h"

struct Level {  // one level of one layer: its blocks and astcenc's decode of them
    uint32_t layer, level, w, h;
    std::vector<uint8_t> blocks;
    Picture ref;
    VkDeviceSize offset = 0;  // in the upload buffer
};

struct AstcImage {
    VkFormat format;
    uint32_t w, h, levels, layers;
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0, rgbaSize = 0;  // the memory the app is asked for; what a plain RGBA8 image of the same shape takes
    bool emulated = false;
    VkImageView view = VK_NULL_HANDLE;

    bool create(Vk& vk) {
        VkImageCreateInfo ci = {VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, VK_IMAGE_TYPE_2D, format, {w, h, 1},
                                levels, layers, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
                                VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
        VkResult r;
        emulated = vk.hal.createImage(vk.device, &ci, &image, &r);
        if (!emulated) r = vk.VK(vkCreateImage)(vk.device, &ci, nullptr, &image);
        if (r != VK_SUCCESS) { printf("FAIL vkCreateImage format %d: %d\n", format, r); return false; }
        VkMemoryRequirements req;
        vk.VK(vkGetImageMemoryRequirements)(vk.device, image, &req);
        size = req.size;
        memory = vk.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (vk.VK(vkBindImageMemory)(vk.device, image, memory, 0) != VK_SUCCESS) { printf("FAIL vkBindImageMemory\n"); return false; }
        ci.format = VK_FORMAT_R8G8B8A8_UNORM;
        ci.flags = 0;
        VkImage plain;
        vk.VK(vkCreateImage)(vk.device, &ci, nullptr, &plain);
        vk.VK(vkGetImageMemoryRequirements)(vk.device, plain, &req);
        rgbaSize = req.size;
        vk.VK(vkDestroyImage)(vk.device, plain, nullptr);
        VkImageViewCreateInfo vci = {VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, image, VK_IMAGE_VIEW_TYPE_2D_ARRAY, format, {},
                                     {VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, layers}};
        if (vk.VK(vkCreateImageView)(vk.device, &vci, nullptr, &view) != VK_SUCCESS) { printf("FAIL vkCreateImageView\n"); return false; }
        return true;
    }
    void destroy(Vk& vk) {
        vk.VK(vkDestroyImageView)(vk.device, view, nullptr);
        if (!vk.hal.destroyImage(vk.device, image)) vk.VK(vkDestroyImage)(vk.device, image, nullptr);
        vk.VK(vkFreeMemory)(vk.device, memory, nullptr);
    }
    // the output image is BC3 when the whole emulated image (output + blocks) takes less than an RGBA8 image alone
    bool bc3() const { return emulated && size < rgbaSize; }

    // the copies of `subs` from `buffer` (rowLength: bufferRowLength/ImageHeight in texels, as Unity's uploads name them)
    void upload(Vk& vk, VkCommandBuffer cb, VkBuffer buffer, const std::vector<Level*>& subs, bool rowLength, VkOffset3D at = {0, 0, 0},
                VkExtent3D extent = {0, 0, 0}) {
        std::vector<VkBufferImageCopy> regions;
        for (Level* s : subs) {
            VkExtent3D e = extent.width ? extent : VkExtent3D{s->w, s->h, 1};
            regions.push_back({s->offset, rowLength ? e.width : 0, rowLength ? e.height : 0, {VK_IMAGE_ASPECT_COLOR_BIT, s->level, s->layer, 1}, at, e});
        }
        vk.VK(vkCmdCopyBufferToImage)(cb, buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, regions.size(), regions.data());
    }
};

// reads every level of every layer of the app's view back as RGBA8 texels (the fetch shader), `out` must hold them all
struct Reader {
    Vk::Compute fetch;
    VkSampler nearest;
    explicit Reader(Vk& vk) : fetch(vk.compute(kFetchSpv, sizeof kFetchSpv, 24)), nearest(vk.sampler(VK_FILTER_NEAREST)) {}
    void destroy(Vk& vk) { vk.destroy(fetch); vk.VK(vkDestroySampler)(vk.device, nearest, nullptr); }
    // returns the texel offset of each level in `out`
    std::vector<uint32_t> read(Vk& vk, AstcImage& image, std::vector<Level>& subs, Vk::Buffer& out, bool srgb) {
        vk.bind(fetch, nearest, image.view, out.buffer);
        VkCommandBuffer cb = vk.begin();
        vk.VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fetch.pipeline);
        vk.VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, fetch.layout, 0, 1, &fetch.descriptors, 0, nullptr);
        std::vector<uint32_t> offsets;
        uint32_t offset = 0;
        for (Level& s : subs) {
            int32_t push[6] = {int32_t(s.level), int32_t(s.layer), int32_t(s.w), int32_t(s.h), srgb ? 1 : 0, int32_t(offset)};
            vk.VK(vkCmdPushConstants)(cb, fetch.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
            vk.VK(vkCmdDispatch)(cb, (s.w + 7) / 8, (s.h + 7) / 8, 1);
            offsets.push_back(offset);
            offset += s.w * s.h;
        }
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vk.VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        if (!vk.submit(cb)) printf("FAIL read submit\n");
        return offsets;
    }
};

inline VkFormat astcFormat(uint32_t bx, uint32_t by, bool srgb) {
    static const uint32_t sizes[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    for (int i = 0; i < 14; i++)
        if (sizes[i][0] == bx && sizes[i][1] == by) return VkFormat(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * i + (srgb ? 1 : 0));
    return VK_FORMAT_UNDEFINED;
}
