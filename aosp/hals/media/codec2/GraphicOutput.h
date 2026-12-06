/* Shared software-YUV to mapper-described gralloc copy, published before callbacks. */
#pragma once
#include "DecoderParams.h"
#include <apklayer/codec.h>
#include <C2PlatformSupport.h>
#include <cstdio>
#include <chrono>
#include <cstring>
#include <vector>
namespace apklayer {
struct DecodedGraphic {
    std::shared_ptr<C2GraphicBlock> block;
    uint32_t width, height;
    bool changed;
    int64_t fetchUs = 0;  // time waiting for a free output buffer (the consumer releasing one)
};
// The host library's NV12-capable open (bridge/hals/media/codec.c), weak: an older host library has only open(), whose frames are I420.
extern "C" int apklayer_codec_open_output(const apklayer_codec_config *, unsigned, apklayer_codec **) __attribute__((weak));
inline int openHostCodec(const apklayer_codec_config *config, apklayer_codec **out) {
    return apklayer_codec_open_output ? apklayer_codec_open_output(config, APKLAYER_CODEC_OUTPUT_NV12, out) : apklayer_codec_open(config, out);
}
// One chroma row from two planes into an interleaved one (NV12 order: first, second). Written for the vectorizer: no stride, no branch.
inline void interleaveRow(uint8_t *__restrict out, const uint8_t *__restrict first, const uint8_t *__restrict second, unsigned n) {
    for (unsigned x = 0; x < n; x++) { out[2 * x] = first[x]; out[2 * x + 1] = second[x]; }
}
inline c2_status_t copyGraphic(apklayer_codec_frame *raw, const std::shared_ptr<C2BlockPool>& pool,
        const std::shared_ptr<DecoderParams>& params, DecodedGraphic *out) {
    apklayer_codec_frame_info info;
    apklayer_codec_frame_describe(raw, &info);
    const void *planes[4];
    c2_status_t status = C2_OK;
    // I420 (software decoders) or NV12 (hardware decoders, given as they are by apklayer_codec_open_output)
    bool nv12 = !strcmp(info.format, "NV12");
    if ((!nv12 && strcmp(info.format, "I420")) || apklayer_codec_frame_map(raw, planes)) {
        status = C2_CANNOT_DO; return status;
    }
    auto& block = out->block;
    auto t0 = std::chrono::steady_clock::now();
    status = pool->fetchGraphicBlock((info.width + 15) & ~15u, (info.height + 1) & ~1u,
        HAL_PIXEL_FORMAT_YCBCR_420_888, {C2MemoryUsage::CPU_READ, C2MemoryUsage::CPU_WRITE}, &block);
    out->fetchUs = std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - t0).count();
    if (status != C2_OK) { fprintf(stderr, "codec2: fetch graphic block %d\n", status); return status; }
    { // Publish CPU plane writes before notifying any cloned output work.
        C2GraphicView target = block->map().get();
        if (target.error()) { fprintf(stderr, "codec2: output map %d\n", target.error()); status = target.error(); return status; }
        auto layout = target.layout();
        // The block is write-combined dmabuf memory: whole rows are written at once (memcpy, or one interleaved row built in cached memory).
        // Byte stores at a stride cost ~85 ms per 720p frame here.
        uint8_t *const *dst = target.data();
        const unsigned cw = (info.width + 1) / 2, ch = (info.height + 1) / 2;
        bool semiPlanar = layout.planes[1].colInc == 2 && layout.planes[2].colInc == 2 && layout.planes[1].rowInc == layout.planes[2].rowInc &&
                (dst[1] - dst[2] == 1 || dst[2] - dst[1] == 1);
        for (unsigned y = 0; y < info.height; y++)
            memcpy(dst[0] + y * layout.planes[0].rowInc, static_cast<const uint8_t *>(planes[0]) + y * info.stride[0], info.width);
        const auto *src1 = static_cast<const uint8_t *>(planes[1]), *src2 = nv12 ? nullptr : static_cast<const uint8_t *>(planes[2]);
        if (semiPlanar) {
            bool uFirst = dst[1] < dst[2];
            uint8_t *base = uFirst ? dst[1] : dst[2];
            if (nv12 && uFirst) {  // NV12 into NV12: row copies
                for (unsigned y = 0; y < ch; y++) memcpy(base + y * layout.planes[1].rowInc, src1 + y * info.stride[1], cw * 2);
            } else {
                uint8_t row[4096];  // one chroma row of a 4096-wide picture, the most DecoderParams takes; no allocation per frame
                if (cw * 2 > sizeof row) { fprintf(stderr, "codec2: %u wide\n", info.width); return C2_CANNOT_DO; }
                for (unsigned y = 0; y < ch; y++) {
                    if (nv12) {  // NV12 into NV21: swap the pairs
                        const uint8_t *uv = src1 + y * info.stride[1];
                        for (unsigned x = 0; x < cw; x++) { row[2 * x] = uv[2 * x + 1]; row[2 * x + 1] = uv[2 * x]; }
                    } else {
                        const uint8_t *u = src1 + y * info.stride[1], *v = src2 + y * info.stride[2];
                        interleaveRow(row, uFirst ? u : v, uFirst ? v : u, cw);
                    }
                    memcpy(base + y * layout.planes[1].rowInc, row, cw * 2);
                }
            }
        } else {
            for (unsigned p = 1; p < 3; p++) {
                const auto& plane = layout.planes[p];
                for (unsigned y = 0; y < ch; y++) {
                    auto *d = dst[p] + y * plane.rowInc;
                    // NV12 source: U at even bytes, V at odd ones
                    if (nv12) { auto *uv = src1 + y * info.stride[1] + (p - 1); for (unsigned x = 0; x < cw; x++) d[x * plane.colInc] = uv[2 * x]; continue; }
                    auto *src = static_cast<const uint8_t *>(planes[p]) + y * info.stride[p];
                    if (plane.colInc == 1) memcpy(d, src, cw);
                    else for (unsigned x = 0; x < cw; x++) d[x * plane.colInc] = src[x];
                }
            }
        }
    }
    C2StreamPictureSizeInfo::output size(0u, info.width, info.height);
    bool changed = info.width != params->width() || info.height != params->height();
    if (changed) {
        std::vector<std::unique_ptr<C2SettingResult>> failures;
        status = params->config({&size}, C2_MAY_BLOCK, &failures);
        if (status != C2_OK) return status;
    }
    out->width = info.width; out->height = info.height; out->changed = changed;
    return C2_OK;
}
}
