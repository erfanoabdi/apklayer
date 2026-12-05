// ASTC/ETC2 emulation, the command-buffer side (TextureEmulation.h): copies to and from an emulated image go to its block images,
// and a barrier that makes it readable decodes (gfxstream's on_vkCmdCopy* and on_vkCmdPipelineBarrier). The decoder binds its own
// compute pipeline, descriptor sets and push constants, so the app's compute state of the command buffer is kept and bound again
// after it (gfxstream rebinds the pipeline and the sets).
#include "TextureState.h"

#include "TexturePerf.h"

#include <cstring>

namespace apklayer::vulkan::textures {
namespace {

constexpr size_t kKeep = 16;  // the most recent compute binds kept to replay (later ones replace earlier ones' effect)

struct SetBind {
    VkPipelineLayout layout;
    uint32_t first;
    std::vector<VkDescriptorSet> sets;
    std::vector<uint32_t> offsets;
};
struct Push {
    VkPipelineLayout layout;
    VkShaderStageFlags stages;
    uint32_t offset;
    std::vector<uint8_t> bytes;
};
// The last kKeep entries, oldest first. The slots and the vectors in them are used again: no allocation per call once they have grown.
template<class T> struct Recent {
    std::vector<T> slots;
    size_t count = 0, oldest = 0;  // oldest stays 0 until all kKeep are taken
    T& add() {
        if (count < kKeep) {
            if (count == slots.size()) slots.emplace_back();
            return slots[count++];
        }
        T& slot = slots[oldest];
        oldest = (oldest + 1) % kKeep;
        return slot;
    }
    const T& operator[](size_t i) const { return slots[(oldest + i) % count]; }
    void clear() { count = oldest = 0; }
};
struct Command {
    Device* device = nullptr;
    VkPipeline compute = VK_NULL_HANDLE;
    Recent<SetBind> sets;
    Recent<Push> pushes;
    void reset() { compute = VK_NULL_HANDLE; sets.clear(); pushes.clear(); }
};
std::unordered_map<VkCommandBuffer, std::unique_ptr<Command>> gCommands;
std::atomic<uint64_t> gCommandsChanged{1};  // counted up under gLock with every change of gCommands

// APKLAYER_VK_COMMAND_CACHE=off: every findCommand takes gLock and looks in the map
bool commandCacheEnabled() {
    static const bool on = [] { const char* v = apklayer::hostGetenv("APKLAYER_VK_COMMAND_CACHE"); return !v || strcmp(v, "off") != 0; }();
    return on;
}

// A command buffer is used by one thread at a time (externally synchronized): its Command needs the lock only to be found, and a thread
// that records into the same buffer as last time, with the map unchanged, not even then (the render threads all met on gLock here, on
// every compute bind and every push constant with a compute stage). A handle freed with its pool (vkDestroyCommandPool is not wrapped)
// stays in the map until the host hands it out again, and that allocation counts as a change.
Command* findCommand(VkCommandBuffer buffer) {
    struct Last { VkCommandBuffer buffer; Command* command; uint64_t changed; };
    static thread_local Last last;
    if (last.buffer == buffer && last.changed == gCommandsChanged.load(std::memory_order_acquire) && commandCacheEnabled()) return last.command;
    std::lock_guard<std::mutex> lock(gLock);
    auto it = gCommands.find(buffer);
    last = {buffer, it == gCommands.end() ? nullptr : it->second.get(), gCommandsChanged.load(std::memory_order_relaxed)};
    return last.command;
}

void restore(VkCommandBuffer buffer, const Command* c) {
    if (!c) return;
    const VulkanDispatch& vk = c->device->vk;
    if (c->compute) vk.vkCmdBindPipeline(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, c->compute);
    for (size_t i = 0; i < c->sets.count; i++) {
        const SetBind& s = c->sets[i];
        vk.vkCmdBindDescriptorSets(buffer, VK_PIPELINE_BIND_POINT_COMPUTE, s.layout, s.first, s.sets.size(), s.sets.data(), s.offsets.size(),
                                   s.offsets.data());
    }
    for (size_t i = 0; i < c->pushes.count; i++) {
        const Push& p = c->pushes[i];
        vk.vkCmdPushConstants(buffer, p.layout, p.stages, p.offset, p.bytes.size(), p.bytes.data());
    }
}

VKAPI_ATTR VkResult VKAPI_CALL allocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo* info, VkCommandBuffer* buffers) {
    VkResult result = host<PFN_vkAllocateCommandBuffers>("vkAllocateCommandBuffers")(device, info, buffers);
    Device* d = findDevice(device);
    if (result != VK_SUCCESS || !d) return result;
    std::lock_guard<std::mutex> lock(gLock);
    for (uint32_t i = 0; i < info->commandBufferCount; i++) {
        auto c = std::make_unique<Command>();
        c->device = d;
        gCommands[buffers[i]] = std::move(c);
    }
    gCommandsChanged.fetch_add(1, std::memory_order_release);
    return result;
}

VKAPI_ATTR void VKAPI_CALL freeCommandBuffers(VkDevice device, VkCommandPool pool, uint32_t count, const VkCommandBuffer* buffers) {
    {
        std::lock_guard<std::mutex> lock(gLock);
        for (uint32_t i = 0; i < count; i++) gCommands.erase(buffers[i]);
        gCommandsChanged.fetch_add(1, std::memory_order_release);
    }
    host<PFN_vkFreeCommandBuffers>("vkFreeCommandBuffers")(device, pool, count, buffers);
}

VKAPI_ATTR VkResult VKAPI_CALL beginCommandBuffer(VkCommandBuffer buffer, const VkCommandBufferBeginInfo* info) {
    if (Command* c = findCommand(buffer)) c->reset();
    return APKLAYER_VK_HOST_FN(PFN_vkBeginCommandBuffer, hostSymbol("vkBeginCommandBuffer"))(buffer, info);
}

VKAPI_ATTR void VKAPI_CALL cmdBindPipeline(VkCommandBuffer buffer, VkPipelineBindPoint point, VkPipeline pipeline) {
    if (point == VK_PIPELINE_BIND_POINT_COMPUTE)
        if (Command* c = findCommand(buffer)) c->compute = pipeline;
    APKLAYER_VK_HOST_FN(PFN_vkCmdBindPipeline, hostSymbol("vkCmdBindPipeline"))(buffer, point, pipeline);
}

VKAPI_ATTR void VKAPI_CALL cmdBindDescriptorSets(VkCommandBuffer buffer, VkPipelineBindPoint point, VkPipelineLayout layout, uint32_t first,
                                                 uint32_t count, const VkDescriptorSet* sets, uint32_t offsetCount, const uint32_t* offsets) {
    if (point == VK_PIPELINE_BIND_POINT_COMPUTE)
        if (Command* c = findCommand(buffer)) {
            SetBind& s = c->sets.add();
            s.layout = layout;
            s.first = first;
            s.sets.assign(sets, sets + count);
            s.offsets.assign(offsets, offsets + offsetCount);
        }
    APKLAYER_VK_HOST_FN(PFN_vkCmdBindDescriptorSets, hostSymbol("vkCmdBindDescriptorSets"))(buffer, point, layout, first, count, sets, offsetCount, offsets);
}

VKAPI_ATTR void VKAPI_CALL cmdPushConstants(VkCommandBuffer buffer, VkPipelineLayout layout, VkShaderStageFlags stages, uint32_t offset,
                                            uint32_t size, const void* values) {
    if (stages & VK_SHADER_STAGE_COMPUTE_BIT)
        if (Command* c = findCommand(buffer)) {
            auto* bytes = static_cast<const uint8_t*>(values);
            Push& p = c->pushes.add();
            p.layout = layout;
            p.stages = stages;
            p.offset = offset;
            p.bytes.assign(bytes, bytes + size);
        }
    APKLAYER_VK_HOST_FN(PFN_vkCmdPushConstants, hostSymbol("vkCmdPushConstants"))(buffer, layout, stages, offset, size, values);
}

VKAPI_ATTR void VKAPI_CALL cmdCopyBufferToImage(VkCommandBuffer buffer, VkBuffer src, VkImage dst, VkImageLayout layout, uint32_t count,
                                                const VkBufferImageCopy* regions) {
    auto fn = APKLAYER_VK_HOST_FN(PFN_vkCmdCopyBufferToImage, hostSymbol("vkCmdCopyBufferToImage"));
    CompressedImageInfo* info = findImage(dst, nullptr);
    if (!info) return fn(buffer, src, dst, layout, count, regions);
    TRACE("vkCmdCopyBufferToImage image %p layout %d regions %u (first: offset %llu mip %u %ux%u)", (void*)dst, layout, count,
          (unsigned long long)regions[0].bufferOffset, regions[0].imageSubresource.mipLevel, regions[0].imageExtent.width, regions[0].imageExtent.height);
    for (uint32_t r = 0; r < count; r++) {
        VkBufferImageCopy region = info->getBufferImageCopy(regions[r]);
        if (dumping())
            dumpRecord(findDevice(info->device()), buffer, src, region.bufferOffset,
                       (VkDeviceSize)region.imageExtent.width * region.imageExtent.height * region.imageExtent.depth * 16, VK_FORMAT_UNDEFINED,
                       regions[r].imageExtent.width, regions[r].imageExtent.height);
        fn(buffer, src, info->compressedMipmap(regions[r].imageSubresource.mipLevel), layout, 1, &region);
        info->markWritten(buffer, regions[r].imageSubresource.mipLevel, regions[r].imageOffset, regions[r].imageExtent, false);
    }
}

VKAPI_ATTR void VKAPI_CALL cmdCopyBufferToImage2(VkCommandBuffer buffer, const VkCopyBufferToImageInfo2* copy) {
    Command* c = findCommand(buffer);
    if (!c || !c->device->copyBufferToImage2) return;
    CompressedImageInfo* info = findImage(copy->dstImage, nullptr);
    if (!info) return c->device->copyBufferToImage2(buffer, copy);
    TRACE("vkCmdCopyBufferToImage2 image %p regions %u", (void*)copy->dstImage, copy->regionCount);
    for (uint32_t r = 0; r < copy->regionCount; r++) {
        VkBufferImageCopy2 region = info->getBufferImageCopy(copy->pRegions[r]);
        if (dumping())
            dumpRecord(c->device, buffer, copy->srcBuffer, region.bufferOffset,
                       (VkDeviceSize)region.imageExtent.width * region.imageExtent.height * region.imageExtent.depth * 16, VK_FORMAT_UNDEFINED,
                       copy->pRegions[r].imageExtent.width, copy->pRegions[r].imageExtent.height);
        VkCopyBufferToImageInfo2 one = *copy;
        one.dstImage = info->compressedMipmap(copy->pRegions[r].imageSubresource.mipLevel);
        one.regionCount = 1;
        one.pRegions = &region;
        c->device->copyBufferToImage2(buffer, &one);
        info->markWritten(buffer, copy->pRegions[r].imageSubresource.mipLevel, copy->pRegions[r].imageOffset, copy->pRegions[r].imageExtent, false);
    }
}

VKAPI_ATTR void VKAPI_CALL cmdCopyImageToBuffer(VkCommandBuffer buffer, VkImage src, VkImageLayout layout, VkBuffer dst, uint32_t count,
                                                const VkBufferImageCopy* regions) {
    auto fn = APKLAYER_VK_HOST_FN(PFN_vkCmdCopyImageToBuffer, hostSymbol("vkCmdCopyImageToBuffer"));
    CompressedImageInfo* info = findImage(src, nullptr);
    if (!info) return fn(buffer, src, layout, dst, count, regions);
    TRACE("vkCmdCopyImageToBuffer image %p regions %u", (void*)src, count);
    for (uint32_t r = 0; r < count; r++) {
        VkBufferImageCopy region = info->getBufferImageCopy(regions[r]);
        fn(buffer, info->compressedMipmap(regions[r].imageSubresource.mipLevel), layout, dst, 1, &region);
    }
}

VKAPI_ATTR void VKAPI_CALL cmdCopyImageToBuffer2(VkCommandBuffer buffer, const VkCopyImageToBufferInfo2* copy) {
    Command* c = findCommand(buffer);
    if (!c || !c->device->copyImageToBuffer2) return;
    CompressedImageInfo* info = findImage(copy->srcImage, nullptr);
    if (!info) return c->device->copyImageToBuffer2(buffer, copy);
    TRACE("vkCmdCopyImageToBuffer2 image %p regions %u", (void*)copy->srcImage, copy->regionCount);
    for (uint32_t r = 0; r < copy->regionCount; r++) {
        VkBufferImageCopy2 region = info->getBufferImageCopy(copy->pRegions[r]);
        VkCopyImageToBufferInfo2 one = *copy;
        one.srcImage = info->compressedMipmap(copy->pRegions[r].imageSubresource.mipLevel);
        one.regionCount = 1;
        one.pRegions = &region;
        c->device->copyImageToBuffer2(buffer, &one);
    }
}

// a copy's extent counts the source's texels: the destination's region in texels is the same only for the same block size (an uncompressed
// source's texel is a whole block of the destination: the level is taken as written whole)
bool sameBlocks(const CompressedImageInfo* from, const CompressedImageInfo* to) {
    return from && from->blockSize().width == to->blockSize().width && from->blockSize().height == to->blockSize().height;
}

VKAPI_ATTR void VKAPI_CALL cmdCopyImage(VkCommandBuffer buffer, VkImage src, VkImageLayout srcLayout, VkImage dst, VkImageLayout dstLayout,
                                        uint32_t count, const VkImageCopy* regions) {
    auto fn = APKLAYER_VK_HOST_FN(PFN_vkCmdCopyImage, hostSymbol("vkCmdCopyImage"));
    CompressedImageInfo* from = findImage(src, nullptr);
    CompressedImageInfo* to = findImage(dst, nullptr);
    if (!from && !to) return fn(buffer, src, srcLayout, dst, dstLayout, count, regions);
    TRACE("vkCmdCopyImage %p%s -> %p%s regions %u (first: mip %u -> %u, %ux%u)", (void*)src, from ? " (emulated)" : "", (void*)dst,
          to ? " (emulated)" : "", count, regions[0].srcSubresource.mipLevel, regions[0].dstSubresource.mipLevel, regions[0].extent.width,
          regions[0].extent.height);
    for (uint32_t r = 0; r < count; r++) {
        VkImageCopy region = CompressedImageInfo::getCompressedMipmapsImageCopy(regions[r], from, to);
        fn(buffer, from ? from->compressedMipmap(regions[r].srcSubresource.mipLevel) : src, srcLayout,
           to ? to->compressedMipmap(regions[r].dstSubresource.mipLevel) : dst, dstLayout, 1, &region);
        if (to) to->markWritten(buffer, regions[r].dstSubresource.mipLevel, regions[r].dstOffset, regions[r].extent, !sameBlocks(from, to));
    }
}

VKAPI_ATTR void VKAPI_CALL cmdCopyImage2(VkCommandBuffer buffer, const VkCopyImageInfo2* copy) {
    Command* c = findCommand(buffer);
    if (!c || !c->device->copyImage2) return;
    CompressedImageInfo* from = findImage(copy->srcImage, nullptr);
    CompressedImageInfo* to = findImage(copy->dstImage, nullptr);
    if (!from && !to) return c->device->copyImage2(buffer, copy);
    TRACE("vkCmdCopyImage2 %p%s -> %p%s regions %u", (void*)copy->srcImage, from ? " (emulated)" : "", (void*)copy->dstImage, to ? " (emulated)" : "",
          copy->regionCount);
    for (uint32_t r = 0; r < copy->regionCount; r++) {
        VkImageCopy2 region = CompressedImageInfo::getCompressedMipmapsImageCopy(copy->pRegions[r], from, to);
        VkCopyImageInfo2 one = *copy;
        if (from) one.srcImage = from->compressedMipmap(copy->pRegions[r].srcSubresource.mipLevel);
        if (to) one.dstImage = to->compressedMipmap(copy->pRegions[r].dstSubresource.mipLevel);
        one.regionCount = 1;
        one.pRegions = &region;
        c->device->copyImage2(buffer, &one);
        if (to) to->markWritten(buffer, copy->pRegions[r].dstSubresource.mipLevel, copy->pRegions[r].dstOffset, copy->pRegions[r].extent, !sameBlocks(from, to));
    }
}

// the emulated images' barriers: decoded when they become readable (gfxstream's decompressIfNeeded), the others collected in `out`;
// true when the decoder ran (the app's compute state is then bound again)
bool decode(VkCommandBuffer buffer, VkPipelineStageFlags src, VkPipelineStageFlags dst, const VkImageMemoryBarrier& barrier,
            CompressedImageInfo* info, Device* d, std::vector<VkImageMemoryBarrier>& out) {
    uint64_t waitStart = perf::enabled() ? perf::nowNs() : 0;
    std::lock_guard<std::mutex> lock(d->decoding);
    if (waitStart) perf::record(perf::kDecodeLockWait, perf::nowNs() - waitStart);
    perf::Scope timing(perf::kDecodeRecord);
    bool ran = false;
    if (skipDecode()) out.push_back(barrier);
    else ran = info->decompressIfNeeded(&d->vk, buffer, src, dst, barrier, out);
    TRACE("barrier image %p layout %d -> %d stages 0x%x -> 0x%x levels %u+%u layers %u+%u command buffer %p: %s", (void*)barrier.image,
          barrier.oldLayout, barrier.newLayout, src, dst, barrier.subresourceRange.baseMipLevel, barrier.subresourceRange.levelCount,
          barrier.subresourceRange.baseArrayLayer, barrier.subresourceRange.layerCount, (void*)buffer, ran ? "decoded" : "not decoded");
    return ran;
}

VKAPI_ATTR void VKAPI_CALL cmdPipelineBarrier(VkCommandBuffer buffer, VkPipelineStageFlags src, VkPipelineStageFlags dst,
                                              VkDependencyFlags flags, uint32_t memoryCount, const VkMemoryBarrier* memory,
                                              uint32_t bufferCount, const VkBufferMemoryBarrier* buffers, uint32_t imageCount,
                                              const VkImageMemoryBarrier* images) {
    auto fn = APKLAYER_VK_HOST_FN(PFN_vkCmdPipelineBarrier, hostSymbol("vkCmdPipelineBarrier"));
    bool any = false;
    for (uint32_t i = 0; i < imageCount && !any; i++) any = findImage(images[i].image, nullptr) != nullptr;
    if (!any) return fn(buffer, src, dst, flags, memoryCount, memory, bufferCount, buffers, imageCount, images);
    std::vector<VkImageMemoryBarrier> out;
    bool decoded = false;
    for (uint32_t i = 0; i < imageCount; i++) {
        Device* d = nullptr;
        CompressedImageInfo* info = findImage(images[i].image, &d);
        if (!info) out.push_back(images[i]);
        else decoded |= decode(buffer, src, dst, images[i], info, d, out);
    }
    if (decoded) restore(buffer, findCommand(buffer));
    if (memoryCount || bufferCount || !out.empty())
        fn(buffer, src, dst, flags, memoryCount, memory, bufferCount, buffers, out.size(), out.data());
}

// synchronization2 flags the version-1 barrier of the decoder can take: the low 32 bits are the same bits, the rest widened
VkPipelineStageFlags stages1(VkPipelineStageFlags2 stages, VkPipelineStageFlags none) {
    if (!stages) return none;
    return stages >> 32 ? static_cast<VkPipelineStageFlags>(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT) : static_cast<VkPipelineStageFlags>(stages);
}
VkAccessFlags access1(VkAccessFlags2 access) {
    return access >> 32 ? static_cast<VkAccessFlags>(access) | VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : static_cast<VkAccessFlags>(access);
}

// gfxstream decodes on version-1 barriers only; a synchronization2 barrier of an emulated image takes the same path as one
VKAPI_ATTR void VKAPI_CALL cmdPipelineBarrier2(VkCommandBuffer buffer, const VkDependencyInfo* dependency) {
    Command* c = findCommand(buffer);
    if (!c || !c->device->pipelineBarrier2) return;
    bool any = false;
    for (uint32_t i = 0; i < dependency->imageMemoryBarrierCount && !any; i++)
        any = findImage(dependency->pImageMemoryBarriers[i].image, nullptr) != nullptr;
    if (!any) return c->device->pipelineBarrier2(buffer, dependency);
    std::vector<VkImageMemoryBarrier2> rest;
    bool decoded = false;
    for (uint32_t i = 0; i < dependency->imageMemoryBarrierCount; i++) {
        const VkImageMemoryBarrier2& b = dependency->pImageMemoryBarriers[i];
        Device* d = nullptr;
        CompressedImageInfo* info = findImage(b.image, &d);
        if (!info) { rest.push_back(b); continue; }
        VkImageMemoryBarrier one = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, access1(b.srcAccessMask), access1(b.dstAccessMask),
                                    b.oldLayout, b.newLayout, b.srcQueueFamilyIndex, b.dstQueueFamilyIndex, b.image, b.subresourceRange};
        VkPipelineStageFlags src = stages1(b.srcStageMask, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT);
        VkPipelineStageFlags dst = stages1(b.dstStageMask, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
        std::vector<VkImageMemoryBarrier> out;
        decoded |= decode(buffer, src, dst, one, info, d, out);
        if (!out.empty()) c->device->vk.vkCmdPipelineBarrier(buffer, src, dst, 0, 0, nullptr, 0, nullptr, out.size(), out.data());
    }
    if (decoded) restore(buffer, c);
    if (dependency->memoryBarrierCount || dependency->bufferMemoryBarrierCount || !rest.empty()) {
        VkDependencyInfo others = *dependency;
        others.imageMemoryBarrierCount = rest.size();
        others.pImageMemoryBarriers = rest.data();
        c->device->pipelineBarrier2(buffer, &others);
    }
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit(VkQueue queue, uint32_t count, const VkSubmitInfo* submits, VkFence fence) {
    uint64_t pixels = 0, start = 0;
    if (perf::enabled()) {  // the decode work this submit carries, and how long the host driver's call takes
        for (uint32_t i = 0; i < count; i++)
            for (uint32_t j = 0; j < submits[i].commandBufferCount; j++) pixels += perf::takePixels(submits[i].pCommandBuffers[j]);
        start = perf::nowNs();
    }
    VkResult result = APKLAYER_VK_HOST_FN(PFN_vkQueueSubmit, hostSymbol("vkQueueSubmit"))(queue, count, submits, fence);
    if (pixels) perf::record(perf::kSubmit, perf::nowNs() - start, pixels);
    if (result != VK_SUCCESS || !dumping()) return result;
    for (uint32_t i = 0; i < count; i++) dumpSubmitted(queue, submits[i].commandBufferCount, submits[i].pCommandBuffers);
    return result;
}

VKAPI_ATTR VkResult VKAPI_CALL queueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2* submits, VkFence fence) {
    uint64_t pixels = 0, start = 0;
    if (perf::enabled()) {
        for (uint32_t i = 0; i < count; i++)
            for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; j++) pixels += perf::takePixels(submits[i].pCommandBufferInfos[j].commandBuffer);
        start = perf::nowNs();
    }
    VkResult result = APKLAYER_VK_HOST_FN(PFN_vkQueueSubmit2, hostSymbol("vkQueueSubmit2"))(queue, count, submits, fence);
    if (pixels) perf::record(perf::kSubmit, perf::nowNs() - start, pixels);
    if (result != VK_SUCCESS || !dumping()) return result;
    for (uint32_t i = 0; i < count; i++) {
        std::vector<VkCommandBuffer> cmds;
        for (uint32_t j = 0; j < submits[i].commandBufferInfoCount; j++) cmds.push_back(submits[i].pCommandBufferInfos[j].commandBuffer);
        dumpSubmitted(queue, cmds.size(), cmds.data());
    }
    return result;
}

}  // namespace

void forgetCommands(Device* device) {
    for (auto it = gCommands.begin(); it != gCommands.end();)
        it = it->second->device == device ? gCommands.erase(it) : std::next(it);
    gCommandsChanged.fetch_add(1, std::memory_order_release);
}

PFN_vkVoidFunction commandProc(VkDevice device, const char* name) {
    static const struct { const char* name; PFN_vkVoidFunction function; } ours[] = {
        {"vkAllocateCommandBuffers", reinterpret_cast<PFN_vkVoidFunction>(allocateCommandBuffers)},
        {"vkFreeCommandBuffers", reinterpret_cast<PFN_vkVoidFunction>(freeCommandBuffers)},
        {"vkBeginCommandBuffer", reinterpret_cast<PFN_vkVoidFunction>(beginCommandBuffer)},
        {"vkCmdBindPipeline", reinterpret_cast<PFN_vkVoidFunction>(cmdBindPipeline)},
        {"vkCmdBindDescriptorSets", reinterpret_cast<PFN_vkVoidFunction>(cmdBindDescriptorSets)},
        {"vkCmdPushConstants", reinterpret_cast<PFN_vkVoidFunction>(cmdPushConstants)},
        {"vkCmdCopyBufferToImage", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyBufferToImage)},
        {"vkCmdCopyBufferToImage2", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyBufferToImage2)},
        {"vkCmdCopyBufferToImage2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyBufferToImage2)},
        {"vkCmdCopyImageToBuffer", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyImageToBuffer)},
        {"vkCmdCopyImageToBuffer2", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyImageToBuffer2)},
        {"vkCmdCopyImageToBuffer2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyImageToBuffer2)},
        {"vkCmdCopyImage", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyImage)},
        {"vkCmdCopyImage2", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyImage2)},
        {"vkCmdCopyImage2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdCopyImage2)},
        {"vkQueueSubmit", reinterpret_cast<PFN_vkVoidFunction>(queueSubmit)},
        {"vkQueueSubmit2", reinterpret_cast<PFN_vkVoidFunction>(queueSubmit2)},
        {"vkQueueSubmit2KHR", reinterpret_cast<PFN_vkVoidFunction>(queueSubmit2)},
        {"vkCmdPipelineBarrier", reinterpret_cast<PFN_vkVoidFunction>(cmdPipelineBarrier)},
        {"vkCmdPipelineBarrier2", reinterpret_cast<PFN_vkVoidFunction>(cmdPipelineBarrier2)},
        {"vkCmdPipelineBarrier2KHR", reinterpret_cast<PFN_vkVoidFunction>(cmdPipelineBarrier2)},
    };
    auto proc = host<PFN_vkGetDeviceProcAddr>("vkGetDeviceProcAddr");
    for (const auto& o : ours)
        if (!strcmp(name, o.name)) return proc(device, name) ? o.function : nullptr;
    return nullptr;
}

}  // namespace apklayer::vulkan::textures
