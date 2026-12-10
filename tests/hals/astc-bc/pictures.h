// vulkan-astc-bc-test: test pictures (procedural, or a photo given with --image), their mip levels, and ASTC through astcenc (encode, and its
// decode as the reference every GPU result is measured against)
#pragma once
#include "astcenc.h"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>

struct Picture {
    uint32_t w = 0, h = 0;
    std::vector<uint8_t> rgba;  // w * h * 4
};

// kinds: 0 gradients with hard edges, a noise patch and an alpha ramp (as tests/vm/astc-probe.py); 1 smooth "photo-like" (sums of sines, opaque);
// 2 UI-like: flat shapes, thin lines, text-like strokes, cut-out alpha; 3 the photo (--image) cropped from its centre (kind 1 without one)
inline Picture makePicture(uint32_t w, uint32_t h, int kind, uint32_t seed, const Picture* photo) {
    Picture p;
    p.w = w;
    p.h = h;
    p.rgba.resize(size_t(w) * h * 4);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> uni(0, 1);
    if (kind == 3 && photo && photo->w >= w && photo->h >= h) {
        uint32_t x0 = (photo->w - w) / 2 + (seed % 7) * 3 % std::max(1u, photo->w - w + 1), y0 = (photo->h - h) / 2;
        x0 = std::min(x0, photo->w - w);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++)
                for (int c = 0; c < 4; c++) p.rgba[(size_t(y) * w + x) * 4 + c] = photo->rgba[(size_t(y + y0) * photo->w + x + x0) * 4 + c];
        return p;
    }
    if (kind == 3) kind = 1;
    float phase[6];
    for (float& f : phase) f = uni(rng) * 6.28f;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            float fx = float(x) / std::max(1u, w - 1), fy = float(y) / std::max(1u, h - 1), c[4];
            if (kind == 0) {
                c[0] = fx; c[1] = fy; c[2] = 0.5f + 0.5f * std::sin((x + y) / 5.0f + seed); c[3] = 1 - fx * 0.8f;
                if (((x / 8) + (y / 8)) % 2 == 0) for (int i = 0; i < 3; i++) c[i] = 1 - c[i];
                if (y >= h / 3 && y < h / 2 && x >= w / 4 && x < w / 2) for (float& v : c) v = uni(rng);
            } else if (kind == 1) {
                for (int i = 0; i < 3; i++)
                    c[i] = 0.5f + 0.25f * std::sin(fx * (3 + i) * 3.1f + phase[i]) * std::cos(fy * (2 + i) * 2.3f + phase[i + 3]) +
                           0.2f * std::sin((fx + fy) * 17.0f + phase[i]) * std::sin(fx * 11.0f) + 0.04f * (uni(rng) - 0.5f);
                c[3] = 1;
            } else {
                float bg = (((x / 24) + (y / 16)) % 3) * 0.3f;
                c[0] = bg; c[1] = 0.2f + bg * 0.5f; c[2] = 0.8f - bg; c[3] = 1;
                if ((x % 13) == 0 || (y % 11) == 0) { c[0] = 1; c[1] = 1; c[2] = 1; }                // thin lines
                float dx = fx - 0.5f, dy = fy - 0.5f;
                if (dx * dx + dy * dy < 0.08f) { c[0] = 0.9f; c[1] = 0.6f; c[2] = 0.1f; }         // a disc
                if (((x * 7 + y * 3) % 17) < 2 && y > h / 2) { c[0] = 0; c[1] = 0; c[2] = 0; }     // strokes
                c[3] = (x / 6 + y / 5) % 4 == 0 ? 0.0f : (fx > 0.8f ? 0.5f : 1.0f);               // cut-out and half alpha
            }
            for (int i = 0; i < 4; i++) p.rgba[(size_t(y) * w + x) * 4 + i] = uint8_t(std::lround(std::clamp(c[i], 0.0f, 1.0f) * 255));
        }
    return p;
}

// the next level: 2x2 box filter, edges clamped
inline Picture halve(const Picture& in) {
    Picture p;
    p.w = std::max(1u, in.w / 2);
    p.h = std::max(1u, in.h / 2);
    p.rgba.resize(size_t(p.w) * p.h * 4);
    for (uint32_t y = 0; y < p.h; y++)
        for (uint32_t x = 0; x < p.w; x++)
            for (int c = 0; c < 4; c++) {
                uint32_t sum = 0;
                for (uint32_t j = 0; j < 2; j++)
                    for (uint32_t i = 0; i < 2; i++)
                        sum += in.rgba[(size_t(std::min(in.h - 1, y * 2 + j)) * in.w + std::min(in.w - 1, x * 2 + i)) * 4 + c];
                p.rgba[(size_t(y) * p.w + x) * 4 + c] = uint8_t((sum + 2) / 4);
            }
    return p;
}

struct Astc {
    astcenc_context* context = nullptr;
    uint32_t bx, by;
    Astc(uint32_t bx, uint32_t by, bool srgb, float quality) : bx(bx), by(by) {
        astcenc_config config;
        if (astcenc_config_init(srgb ? ASTCENC_PRF_LDR_SRGB : ASTCENC_PRF_LDR, bx, by, 1, quality, 0, &config) != ASTCENC_SUCCESS ||
            astcenc_context_alloc(&config, 1, &context) != ASTCENC_SUCCESS) {
            printf("FAIL astcenc %ux%u\n", bx, by);
            exit(1);
        }
    }
    ~Astc() { astcenc_context_free(context); }
    size_t blocks(const Picture& p) const { return size_t((p.w + bx - 1) / bx) * ((p.h + by - 1) / by) * 16; }
    std::vector<uint8_t> encode(const Picture& p) {
        std::vector<uint8_t> out(blocks(p));
        void* slice = const_cast<uint8_t*>(p.rgba.data());
        astcenc_image image = {p.w, p.h, 1, ASTCENC_TYPE_U8, &slice};
        astcenc_swizzle swizzle = {ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
        astcenc_compress_image(context, &image, &swizzle, out.data(), out.size(), 0);
        astcenc_compress_reset(context);
        return out;
    }
    Picture decode(const std::vector<uint8_t>& blocks, uint32_t w, uint32_t h) {
        Picture p;
        p.w = w;
        p.h = h;
        p.rgba.resize(size_t(w) * h * 4);
        void* slice = p.rgba.data();
        astcenc_image image = {w, h, 1, ASTCENC_TYPE_U8, &slice};
        astcenc_swizzle swizzle = {ASTCENC_SWZ_R, ASTCENC_SWZ_G, ASTCENC_SWZ_B, ASTCENC_SWZ_A};
        astcenc_decompress_image(context, blocks.data(), blocks.size(), &image, &swizzle, 0);
        astcenc_decompress_reset(context);
        return p;
    }
};

// what a result is measured with against the reference: PSNR of RGB and of alpha (99 = identical), the largest channel difference, and the
// worst 4x4 block's mean RGB difference (a broken block hides in a good PSNR)
struct Score {
    double rgb = 99, alpha = 99;
    int maxDiff = 0;
    double worstBlock = 0;
};
inline Score score(const uint8_t* got, const Picture& ref) {
    Score s;
    double se[2] = {0, 0};
    size_t n = size_t(ref.w) * ref.h;
    for (size_t i = 0; i < n; i++)
        for (int c = 0; c < 4; c++) {
            int d = int(got[i * 4 + c]) - int(ref.rgba[i * 4 + c]);
            se[c == 3] += double(d) * d;
            s.maxDiff = std::max(s.maxDiff, std::abs(d));
        }
    auto psnr = [](double sum, double count) { return sum == 0 ? 99.0 : 10 * std::log10(255.0 * 255.0 / (sum / count)); };
    s.rgb = psnr(se[0], n * 3.0);
    s.alpha = psnr(se[1], double(n));
    for (uint32_t by = 0; by < ref.h; by += 4)
        for (uint32_t bx = 0; bx < ref.w; bx += 4) {
            double sum = 0;
            int count = 0;
            for (uint32_t y = by; y < std::min(ref.h, by + 4); y++)
                for (uint32_t x = bx; x < std::min(ref.w, bx + 4); x++, count++)
                    for (int c = 0; c < 3; c++) sum += std::abs(int(got[(size_t(y) * ref.w + x) * 4 + c]) - int(ref.rgba[(size_t(y) * ref.w + x) * 4 + c]));
            s.worstBlock = std::max(s.worstBlock, sum / (count * 3));
        }
    return s;
}
