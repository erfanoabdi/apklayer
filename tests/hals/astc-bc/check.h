// vulkan-astc-bc-test check: real ASTC content (astcenc) through the HAL's emulation, read back through the app's view, measured against
// astcenc's own decode. RGBA8 output (APKLAYER_VULKAN_TEXTURE_BC=0) must be within 2 of it everywhere. BC3 output is lossy, and how much depends
// on the picture (a block of colours off one line has no good BC1 encoding): its colour is measured against a slow CPU BC1 encoder of the same
// texels (bcref.h): the PSNR may be at most kBcGap below that one's (or reach kBcGood), its worst 4x4 block at most kBcBlockGap worse (a broken block, a wrong layer
// or level shows there first), and alpha (BC4) must reach kBcAlphaFloor.
#pragma once
#include "image.h"
#include "bcref.h"

constexpr double kBcGap = 3, kBcGood = 40, kBcBlockGap = 24, kBcAlphaFloor = 28;

struct CheckCase {
    uint32_t bx, by;
    bool srgb;
    uint32_t w, h, layers, levels;
    int kind;          // makePicture's kind of layer 0 (layer l takes (kind + l) % 4)
    bool rowLength;    // the upload names its rows in texels
    bool partial;      // then a block-aligned region of level 0 is uploaded again in its own command buffer (the one-region decode)
};

struct CheckResult {
    int failures = 0;
    double worstRgb = 99, worstAlpha = 99, worstBlock = 0, worstGap = -99;  // gap: the CPU encoder's RGB PSNR minus ours (BC3)
    int maxDiff = 0;
    bool bc3 = false;
};

inline void judge(const char* name, const uint8_t* got, const Picture& ref, bool bc3, CheckResult& total, const char* where, bool verbose) {
    Score s = score(got, ref), cpu;
    bool bad = s.maxDiff > 2;
    if (bc3) {
        cpu = score(bcref::encode(ref).rgba.data(), ref);
        bad = s.rgb < std::min(cpu.rgb - kBcGap, kBcGood) || s.worstBlock > cpu.worstBlock + kBcBlockGap || s.alpha < kBcAlphaFloor;
        total.worstGap = std::max(total.worstGap, cpu.rgb - s.rgb);
    }
    if (bad) total.failures++;
    if (bad || verbose)
        printf("%s %s %s %ux%u: rgb %.1f dB (CPU BC1 %.1f) alpha %.1f dB max diff %d worst block %.1f (CPU BC1 %.1f)\n", bad ? "FAIL" : " ", name,
               where, ref.w, ref.h, s.rgb, cpu.rgb, s.alpha, s.maxDiff, s.worstBlock, cpu.worstBlock);
    total.worstRgb = std::min(total.worstRgb, s.rgb);
    total.worstAlpha = std::min(total.worstAlpha, s.alpha);
    total.worstBlock = std::max(total.worstBlock, s.worstBlock);
    total.maxDiff = std::max(total.maxDiff, s.maxDiff);
}

inline CheckResult runCheck(Vk& vk, Reader& reader, const CheckCase& c, const Picture* photo, bool verbose) {
    CheckResult result;
    char name[96];
    snprintf(name, sizeof name, "%ux%u%s %ux%u L%u M%u kind%d%s%s", c.bx, c.by, c.srgb ? "-srgb" : "", c.w, c.h, c.layers, c.levels, c.kind,
             c.rowLength ? " rowlen" : "", c.partial ? " partial" : "");
    Astc astc(c.bx, c.by, c.srgb, c.w * c.h > 65536 ? ASTCENC_PRE_FAST : ASTCENC_PRE_MEDIUM);
    std::vector<Level> subs;
    VkDeviceSize size = 0;
    for (uint32_t l = 0; l < c.layers; l++) {
        Picture p = makePicture(c.w, c.h, (c.kind + l) % 4, 17 * l + c.bx * 3 + c.by, photo);
        for (uint32_t m = 0; m < c.levels; m++) {
            Level s = {l, m, p.w, p.h, astc.encode(p)};
            s.ref = astc.decode(s.blocks, p.w, p.h);
            s.offset = size;
            size = (size + s.blocks.size() + 255) & ~VkDeviceSize(255);
            subs.push_back(std::move(s));
            if (m + 1 < c.levels) p = halve(p);
        }
    }
    AstcImage image = {astcFormat(c.bx, c.by, c.srgb), c.w, c.h, c.levels, c.layers};
    if (!image.create(vk)) { result.failures++; return result; }
    result.bc3 = image.bc3();
    // a second picture for the partial upload: a block-aligned region (2x2 ASTC blocks at block (1,1)) of level 0, layer 0
    const uint32_t rx = c.bx, ry = c.by, rw = std::min(2 * c.bx, c.w - rx), rh = std::min(2 * c.by, c.h - ry);
    Level patch = {0, 0, rw, rh};
    std::vector<uint8_t> mixed;
    if (c.partial) {
        Picture b = makePicture(c.w, c.h, (c.kind + 2) % 4, 99, photo);
        std::vector<uint8_t> bb = astc.encode(b);
        mixed = subs[0].blocks;
        const uint32_t row = (c.w + c.bx - 1) / c.bx;
        for (uint32_t y = 0; y < (rh + c.by - 1) / c.by; y++)
            for (uint32_t x = 0; x < (rw + c.bx - 1) / c.bx; x++) {
                size_t at = (size_t(1 + y) * row + 1 + x) * 16;
                memcpy(mixed.data() + at, bb.data() + at, 16);
                patch.blocks.insert(patch.blocks.end(), bb.begin() + at, bb.begin() + at + 16);
            }
        patch.offset = size;
        size += patch.blocks.size();
    }
    Vk::Buffer up = vk.buffer(size + 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
    for (Level& s : subs) memcpy(up.data + s.offset, s.blocks.data(), s.blocks.size());
    if (c.partial) memcpy(up.data + patch.offset, patch.blocks.data(), patch.blocks.size());
    size_t texels = 0;
    for (Level& s : subs) texels += size_t(s.w) * s.h;
    Vk::Buffer out = vk.buffer(texels * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT);

    VkCommandBuffer cb = vk.begin();
    vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    std::vector<Level*> all;
    for (Level& s : subs) all.push_back(&s);
    image.upload(vk, cb, up.buffer, all, c.rowLength);
    vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
               VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
    if (!vk.submit(cb)) { printf("FAIL %s: upload submit\n", name); result.failures++; }
    std::vector<uint32_t> at = reader.read(vk, image, subs, out, c.srgb);
    for (size_t i = 0; i < subs.size(); i++) {
        char where[32];
        snprintf(where, sizeof where, "layer %u level %u", subs[i].layer, subs[i].level);
        judge(name, out.data + size_t(at[i]) * 4, subs[i].ref, result.bc3, result, where, verbose);
    }
    if (c.partial) {  // readable -> writable (no decode), the region alone, writable -> readable: that level's region is decoded, the rest kept
        cb = vk.begin();
        vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_ACCESS_SHADER_READ_BIT,
                   VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1);
        image.upload(vk, cb, up.buffer, {&patch}, c.rowLength, {int32_t(rx), int32_t(ry), 0}, {rw, rh, 1});
        vk.barrier(cb, image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT,
                   VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1);
        if (!vk.submit(cb)) { printf("FAIL %s: partial submit\n", name); result.failures++; }
        subs[0].ref = astc.decode(mixed, subs[0].w, subs[0].h);
        at = reader.read(vk, image, subs, out, c.srgb);
        for (size_t i = 0; i < subs.size(); i++) {
            char where[48];
            snprintf(where, sizeof where, "after the partial upload, layer %u level %u", subs[i].layer, subs[i].level);
            judge(name, out.data + size_t(at[i]) * 4, subs[i].ref, result.bc3, result, where, verbose);
        }
    }
    printf("%s %s: output %s, memory %llu (RGBA8 image alone %llu), worst rgb %.1f dB alpha %.1f dB, max diff %d, worst block %.1f",
           result.failures ? "FAIL" : "ok", name, !image.emulated ? "native" : result.bc3 ? "BC3" : "RGBA8", (unsigned long long)image.size,
           (unsigned long long)image.rgbaSize, result.worstRgb, result.worstAlpha, result.maxDiff, result.worstBlock);
    if (result.bc3) printf(", largest gap to the CPU BC1 encoder %.1f dB", result.worstGap);
    printf("\n");
    image.destroy(vk);
    vk.destroy(up);
    vk.destroy(out);
    return result;
}

inline int check(Vk& vk, const Picture* photo, bool verbose, bool quick) {
    static const uint32_t sizes[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6}, {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    std::vector<CheckCase> cases;
    // every block size, UNORM and sRGB, 2 layers x 2 levels, a size that is no block multiple (as tests/vm/astc-probe.py), rows named in texels half the time
    for (int i = 0; i < 14; i++)
        for (int srgb = 0; srgb < 2; srgb++) cases.push_back({sizes[i][0], sizes[i][1], srgb == 1, 61, 45, 2, 2, (i + srgb) % 4, (i + srgb) % 2 == 1, false});
    if (!quick) {
        // full mip chains down to 1x1, several layers, the common game block sizes, each kind of picture
        for (uint32_t b : {4u, 6u, 8u})
            for (int kind = 0; kind < 4; kind++) cases.push_back({b, b, kind == 1, 256, 256, kind == 3 ? 3u : 1u, 9, kind, false, false});
        cases.push_back({4, 4, false, 1024, 512, 1, 11, 3, true, false});
        cases.push_back({6, 6, true, 1000, 600, 1, 10, 3, true, false});
    }
    // the one-region decode (a block-aligned region uploaded again, single layer)
    for (uint32_t b : {4u, 6u, 8u, 12u}) cases.push_back({b, b, false, 96, 72, 1, 2, 2, false, true});
    int failures = 0;
    CheckResult worst;
    int bc = 0, rgba = 0;
    Reader reader(vk);
    for (const CheckCase& c : cases) {
        CheckResult r = runCheck(vk, reader, c, photo, verbose);
        failures += r.failures;
        (r.bc3 ? bc : rgba)++;
        worst.worstRgb = std::min(worst.worstRgb, r.worstRgb);
        worst.worstAlpha = std::min(worst.worstAlpha, r.worstAlpha);
        worst.worstBlock = std::max(worst.worstBlock, r.worstBlock);
        worst.maxDiff = std::max(worst.maxDiff, r.maxDiff);
        worst.worstGap = std::max(worst.worstGap, r.worstGap);
    }
    reader.destroy(vk);
    printf("check: %zu cases (%d BC3, %d RGBA8 output), worst rgb %.1f dB alpha %.1f dB, max diff %d, worst block %.1f, largest gap to the CPU BC1 "
           "encoder %.1f dB: %s (%d failures)\n", cases.size(), bc, rgba, worst.worstRgb, worst.worstAlpha, worst.maxDiff, worst.worstBlock,
           bc ? worst.worstGap : 0.0, failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
}
