// apklayer: YUV gralloc buffers (a video decoder's, a camera's) as Android external formats (VkExternalFormatANDROID), HardwareBuffer.cpp.
// The external format number is the host's VkFormat, as Mesa's Android runtime does it, plus one bit for formats whose chroma order is the
// other way round (NV21, YV12): the host has no VkFormat for those, its sampler conversion swaps them. No Android call here: a host test includes it.
#pragma once
#include <vulkan/vulkan_core.h>

#include <cstdint>

namespace apklayer::vulkan::external_format {

constexpr uint64_t kSwapChroma = 1ull << 32;

constexpr uint32_t fourcc(char a, char b, char c, char d) {
    return static_cast<uint32_t>(a) | static_cast<uint32_t>(b) << 8 | static_cast<uint32_t>(c) << 16 | static_cast<uint32_t>(d) << 24;
}

// the external format of a YUV DRM format, 0 for every other one
inline uint64_t fromFourcc(uint32_t drm) {
    switch (drm) {
        case fourcc('N', 'V', '1', '2'): return VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
        case fourcc('N', 'V', '2', '1'): return VK_FORMAT_G8_B8R8_2PLANE_420_UNORM | kSwapChroma;
        case fourcc('N', 'V', '1', '6'): return VK_FORMAT_G8_B8R8_2PLANE_422_UNORM;
        case fourcc('Y', 'U', '1', '2'): return VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM;
        case fourcc('Y', 'V', '1', '2'): return VK_FORMAT_G8_B8_R8_3PLANE_420_UNORM | kSwapChroma;
        case fourcc('P', '0', '1', '0'): return VK_FORMAT_G10X6_B10X6R10X6_2PLANE_420_UNORM_3PACK16;
        default: return 0;
    }
}

inline VkFormat hostFormat(uint64_t external) { return static_cast<VkFormat>(external & 0xffffffffu); }

inline VkComponentMapping components(uint64_t external) {
    if (!(external & kSwapChroma)) return {};  // identity
    return {VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_IDENTITY};
}

struct Conversion {
    VkSamplerYcbcrModelConversion model;
    VkSamplerYcbcrRange range;
    VkChromaLocation x, y;
};

// How to read the buffer: the same rules as the EGL shim's hints (egl/Egl.cpp). Android dataspace: standard and range bits; unspecified means
// limited range and BT.709 for HD, else BT.601. Chroma sits as in H.264/HEVC/VP9 by default (left, between two rows), where the host can.
inline Conversion conversion(int32_t dataspace, uint32_t width, uint32_t height, VkFormatFeatureFlags features) {
    const int32_t standard = dataspace & 0x003F0000, range = dataspace & 0x38000000;
    const bool hd = height > 576 || width > 1024;
    const bool cosited = features & VK_FORMAT_FEATURE_COSITED_CHROMA_SAMPLES_BIT, midpoint = features & VK_FORMAT_FEATURE_MIDPOINT_CHROMA_SAMPLES_BIT;
    return {standard == (1 << 16) || (standard == 0 && hd) ? VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_709
            : standard == (6 << 16)                        ? VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_2020
                                                           : VK_SAMPLER_YCBCR_MODEL_CONVERSION_YCBCR_601,
            range == (1 << 27) ? VK_SAMPLER_YCBCR_RANGE_ITU_FULL : VK_SAMPLER_YCBCR_RANGE_ITU_NARROW,
            cosited ? VK_CHROMA_LOCATION_COSITED_EVEN : VK_CHROMA_LOCATION_MIDPOINT, midpoint ? VK_CHROMA_LOCATION_MIDPOINT : VK_CHROMA_LOCATION_COSITED_EVEN};
}

}  // namespace apklayer::vulkan::external_format
