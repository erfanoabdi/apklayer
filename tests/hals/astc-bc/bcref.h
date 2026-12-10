// vulkan-astc-bc-test: a slow CPU BC1 colour encoder as the yardstick for the GPU transcoder's colour quality: per 4x4 block every pair of the
// block's own colours (and the bounding box's corners) as endpoints, indices against the decoded palette, the best pair refined twice by least
// squares. What BC1 itself loses on a picture shows here; the GPU's distance from it is the transcoder's own loss. Alpha is kept exact (only RGB
// is compared).
#pragma once
#include "pictures.h"
#include <cmath>

namespace bcref {

inline void unpack(uint32_t c, float* rgb) {
    uint32_t r = c >> 11, g = (c >> 5) & 63, b = c & 31;
    rgb[0] = float((r << 3) | (r >> 2)); rgb[1] = float((g << 2) | (g >> 4)); rgb[2] = float((b << 3) | (b >> 2));
}
inline uint32_t pack(const float* rgb) {
    auto q = [](float v, float m) { return uint32_t(std::lround(std::clamp(v, 0.0f, 255.0f) * m / 255.0f)); };
    return q(rgb[0], 31) << 11 | q(rgb[1], 63) << 5 | q(rgb[2], 31);
}
// the error of the block with endpoints c0 >= c1, indices into `index`
inline float fit(const float (*px)[3], uint32_t c0, uint32_t c1, int* index) {
    float p[4][3];
    unpack(c0, p[0]);
    unpack(c1, p[1]);
    for (int k = 0; k < 3; k++) { p[2][k] = (2 * p[0][k] + p[1][k]) / 3; p[3][k] = (p[0][k] + 2 * p[1][k]) / 3; }
    float total = 0;
    for (int i = 0; i < 16; i++) {
        float best = 1e30f;
        for (int j = 0; j < (c0 == c1 ? 1 : 4); j++) {
            float e = 0;
            for (int k = 0; k < 3; k++) e += (px[i][k] - p[j][k]) * (px[i][k] - p[j][k]);
            if (e < best) best = e, index[i] = j;
        }
        total += best;
    }
    return total;
}
inline void order(uint32_t& a, uint32_t& b) { if (a < b) std::swap(a, b); }

// the block's texels as this encoder's BC1 decodes them, into `out` (RGB; alpha from the source)
inline void encodeBlock(const float (*px)[3], float (*out)[3]) {
    uint32_t q[16];
    for (int i = 0; i < 16; i++) q[i] = pack(px[i]);
    uint32_t b0 = 0, b1 = 0;
    int index[16], best[16];
    float bestError = 1e30f;
    auto consider = [&](uint32_t a, uint32_t b) {
        order(a, b);
        float e = fit(px, a, b, index);
        if (e < bestError) { bestError = e; b0 = a; b1 = b; std::copy(index, index + 16, best); }
    };
    float lo[3] = {255, 255, 255}, hi[3] = {0, 0, 0};
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 3; k++) lo[k] = std::min(lo[k], px[i][k]), hi[k] = std::max(hi[k], px[i][k]);
    for (int corner = 0; corner < 4; corner++) {  // the bounding box's diagonals
        float a[3], b[3];
        for (int k = 0; k < 3; k++) { bool flip = (k == 1 && (corner & 1)) || (k == 2 && (corner & 2)); a[k] = flip ? lo[k] : hi[k]; b[k] = flip ? hi[k] : lo[k]; }
        consider(pack(a), pack(b));
    }
    for (int i = 0; i < 16; i++)
        for (int j = i; j < 16; j++) consider(q[i], q[j]);
    for (int pass = 0; pass < 2; pass++) {  // least squares on the best pair's indices
        static const float weight[4] = {1, 0, 2.0f / 3, 1.0f / 3};
        float aa = 0, bb = 0, ab = 0, xa[3] = {}, xb[3] = {};
        for (int i = 0; i < 16; i++) {
            float w = weight[best[i]];
            aa += w * w; bb += (1 - w) * (1 - w); ab += w * (1 - w);
            for (int k = 0; k < 3; k++) xa[k] += w * px[i][k], xb[k] += (1 - w) * px[i][k];
        }
        float det = aa * bb - ab * ab;
        if (std::fabs(det) < 1e-4f) break;
        float e0[3], e1[3];
        for (int k = 0; k < 3; k++) { e0[k] = (bb * xa[k] - ab * xb[k]) / det; e1[k] = (aa * xb[k] - ab * xa[k]) / det; }
        consider(pack(e0), pack(e1));
    }
    float p[4][3];
    unpack(b0, p[0]);
    unpack(b1, p[1]);
    for (int k = 0; k < 3; k++) { p[2][k] = (2 * p[0][k] + p[1][k]) / 3; p[3][k] = (p[0][k] + 2 * p[1][k]) / 3; }
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 3; k++) out[i][k] = p[best[i]][k];
}

// the picture through this encoder (edge texels repeated into a cut block, as the transcoder does)
inline Picture encode(const Picture& in) {
    Picture out = in;
    for (uint32_t by = 0; by < in.h; by += 4)
        for (uint32_t bx = 0; bx < in.w; bx += 4) {
            float px[16][3], got[16][3];
            for (int i = 0; i < 16; i++) {
                uint32_t x = std::min(in.w - 1, bx + i % 4), y = std::min(in.h - 1, by + i / 4);
                for (int k = 0; k < 3; k++) px[i][k] = in.rgba[(size_t(y) * in.w + x) * 4 + k];
            }
            encodeBlock(px, got);
            for (int i = 0; i < 16; i++) {
                uint32_t x = bx + i % 4, y = by + i / 4;
                if (x >= in.w || y >= in.h) continue;
                for (int k = 0; k < 3; k++) out.rgba[(size_t(y) * in.w + x) * 4 + k] = uint8_t(std::lround(got[i][k]));
            }
        }
    return out;
}

}  // namespace bcref
