// vulkan-astc-bc-test bench: the GPU time of (1) decoding a large ASTC texture with all its levels (what a game's upload costs on its queue) and
// (2) a screen-sized pass sampling it, filtered, `taps` times per pixel, at level 0 (minified about 2x: the bandwidth-bound case) and at the level
// of detail a mipmapped 1:1 draw would use (trilinear). Run once with APKLAYER_VULKAN_TEXTURE_BC=0 and once without, and compare.
#pragma once
#include "image.h"
#include <cmath>

struct BenchOptions {
    uint32_t size = 4096, bx = 4, by = 4, screenW = 1920, screenH = 1080, taps = 4, reps = 25;
    bool srgb = false;
};

struct Timer {
    VkQueryPool pool = VK_NULL_HANDLE;
    double period = 1;  // ns per tick
    uint64_t mask = ~0ull;
    void create(Vk& vk, uint32_t count) {
        VkQueryPoolCreateInfo qci = {VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, count};
        vk.VK(vkCreateQueryPool)(vk.device, &qci, nullptr, &pool);
        period = vk.props.limits.timestampPeriod;
    }
    std::vector<double> ms(Vk& vk, uint32_t pairs) {  // the pairs' differences
        std::vector<uint64_t> t(pairs * 2);
        vk.VK(vkGetQueryPoolResults)(vk.device, pool, 0, pairs * 2, t.size() * 8, t.data(), 8, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
        std::vector<double> out;
        for (uint32_t i = 0; i < pairs; i++) out.push_back(double(t[2 * i + 1] - t[2 * i]) * period / 1e6);
        return out;
    }
};

inline double median(std::vector<double> v) {
    std::sort(v.begin(), v.end());
    return v.empty() ? 0 : v[v.size() / 2];
}

inline int bench(Vk& vk, const Picture* photo, const BenchOptions& o) {
    const uint32_t levels = 1 + uint32_t(std::floor(std::log2(double(o.size))));
    Astc astc(o.bx, o.by, o.srgb, ASTCENC_PRE_FASTEST);
    // level k: a 512x512 picture's blocks repeated over the level (content does not change the cost of either output format); levels under 512
    // are that picture's own smaller levels
    Picture p0 = makePicture(512, 512, 3, 1, photo);
    std::vector<Picture> small = {p0};
    while (small.back().w > 1 || small.back().h > 1) small.push_back(halve(small.back()));
    std::vector<uint8_t> tile = astc.encode(p0);
    const uint32_t tileRow = (512 + o.bx - 1) / o.bx, tileRows = (512 + o.by - 1) / o.by;
    std::vector<Level> subs;
    VkDeviceSize size = 0;
    for (uint32_t m = 0; m < levels; m++) {
        Level s = {0, m, std::max(1u, o.size >> m), std::max(1u, o.size >> m)};
        if (s.w >= 512) {
            const uint32_t row = (s.w + o.bx - 1) / o.bx, rows = (s.h + o.by - 1) / o.by;
            s.blocks.resize(size_t(row) * rows * 16);
            for (uint32_t y = 0; y < rows; y++)
                for (uint32_t x = 0; x < row; x++) memcpy(&s.blocks[(size_t(y) * row + x) * 16], &tile[(size_t(y % tileRows) * tileRow + x % tileRow) * 16], 16);
        } else {
            uint32_t k = 0;
            while (small[k].w > s.w) k++;
            s.blocks = astc.encode(small[k]);
        }
        s.offset = size;
        size = (size + s.blocks.size() + 255) & ~VkDeviceSize(255);
        subs.push_back(std::move(s));
    }
    AstcImage image = {astcFormat(o.bx, o.by, o.srgb), o.size, o.size, levels, 1};
    if (!image.create(vk)) return 1;
    printf("bench texture %ux%u ASTC %ux%u%s, %u levels: output %s, memory %.1f MiB (a plain RGBA8 image %.1f MiB)\n", o.size, o.size, o.bx, o.by,
           o.srgb ? " sRGB" : "", levels, !image.emulated ? "native" : image.bc3() ? "BC3" : "RGBA8", image.size / 1048576.0, image.rgbaSize / 1048576.0);
    Vk::Buffer up = vk.buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (Level& s : subs) memcpy(up.data + s.offset, s.blocks.data(), s.blocks.size());
    Timer timer;
    timer.create(vk, 2 * std::max(o.reps, 8u));
    // (1) decode: the upload, then readable <-> writable round trips; each writable -> readable barrier decodes every level again
    VkCommandBuffer cb = vk.begin();
    vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    std::vector<Level*> all;
    for (Level& s : subs) all.push_back(&s);
    image.upload(vk, cb, up.buffer, all, false);
    vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    vk.submit(cb);
    const uint32_t decodes = 8;
    cb = vk.begin();
    vk.VK(vkCmdResetQueryPool)(cb, timer.pool, 0, 2 * decodes);
    for (uint32_t i = 0; i < decodes; i++) {
        vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        vk.VK(vkCmdWriteTimestamp)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, 2 * i);
        vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
        vk.VK(vkCmdWriteTimestamp)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, 2 * i + 1);
    }
    vk.submit(cb);
    std::vector<double> d = timer.ms(vk, decodes);
    printf("bench decode (all levels): median %.3f ms, min %.3f ms over %u\n", median(d), *std::min_element(d.begin(), d.end()), decodes);

    // (2) sampling
    Vk::Compute sample = vk.compute(kSampleSpv, sizeof kSampleSpv, 20);
    VkSampler linear = vk.sampler(VK_FILTER_LINEAR);
    Vk::Buffer out = vk.buffer(VkDeviceSize(o.screenW) * o.screenH * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, true);  // in video memory, as a render target
    vk.bind(sample, linear, image.view, out.buffer);
    struct { const char* name; float lod; } modes[] = {{"level 0 (minified)", 0.0f}, {"mipmapped (trilinear)", float(std::log2(double(o.size) / o.screenW))}};
    for (auto& mode : modes) {
        cb = vk.begin();
        vk.VK(vkCmdResetQueryPool)(cb, timer.pool, 0, 2 * o.reps);
        vk.VK(vkCmdBindPipeline)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, sample.pipeline);
        vk.VK(vkCmdBindDescriptorSets)(cb, VK_PIPELINE_BIND_POINT_COMPUTE, sample.layout, 0, 1, &sample.descriptors, 0, nullptr);
        struct { int32_t w, h, taps; float lod, scale; } push = {int32_t(o.screenW), int32_t(o.screenH), int32_t(o.taps), mode.lod, 1.0f};
        vk.VK(vkCmdPushConstants)(cb, sample.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, &push);
        VkMemoryBarrier mb = {VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_WRITE_BIT};
        for (uint32_t i = 0; i < 2 * o.reps; i++) {  // the first half untimed: the GPU's clocks come up
            const uint32_t q = i - o.reps;
            vk.VK(vkCmdPipelineBarrier)(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
            if (i >= o.reps) vk.VK(vkCmdWriteTimestamp)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, 2 * q);
            vk.VK(vkCmdDispatch)(cb, (o.screenW + 7) / 8, (o.screenH + 7) / 8, 1);
            if (i >= o.reps) vk.VK(vkCmdWriteTimestamp)(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, timer.pool, 2 * q + 1);
        }
        vk.submit(cb);
        std::vector<double> t = timer.ms(vk, o.reps);
        printf("bench sample %ux%u x%u taps, %s lod %.2f: median %.3f ms, min %.3f ms over %u\n", o.screenW, o.screenH, o.taps, mode.name, mode.lod,
               median(t), *std::min_element(t.begin(), t.end()), o.reps);
    }
    vk.destroy(sample);
    vk.VK(vkDestroySampler)(vk.device, linear, nullptr);
    vk.VK(vkDestroyQueryPool)(vk.device, timer.pool, nullptr);
    vk.destroy(out);
    vk.destroy(up);
    image.destroy(vk);
    return 0;
}
