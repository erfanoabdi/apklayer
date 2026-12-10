// header only (included by TextureEmulation.cpp): vulkan.apklayer's build graph stays as it is (a new source file needs its regeneration, DeviceSelect.h).
// BC3 output of the ASTC emulation (bcOutput, asked once per physical device): a 2D ASTC image is transcoded into a BC3 image (8 bits per texel) instead of
// being decoded into RGBA8 (32): a quarter of the memory and of the sampling bandwidth, at BC3's quality. The transcoder is gfxstream's
// astc_to_bc3.comp (CompressedImageInfo::useBc3Output, apklayer patch); it writes the BC3 image through a block-texel RGBA32UI storage view and
// reduces each 4x4 block with clustered subgroup operations, so the device needs all of that. APKLAYER_VULKAN_TEXTURE_BC=0 turns it off.
#pragma once
#include "TextureState.h"

#include <cstdlib>
#include <cstring>

#ifdef __ANDROID__
#include "../../HostEnvironment.h"
#endif

namespace apklayer::vulkan::textures {
namespace bc {

inline const char* environment(const char* name) {
#ifdef __ANDROID__
    return apklayer::hostGetenv(name);
#else
    return std::getenv(name);
#endif
}

// what the BC3 output image is made with (CompressedImageInfo::getOutputCreateInfo) and the app's usages an emulated image may have
inline bool imageSupported(VkPhysicalDevice physical, VkFormat format) {
    auto fn = host<PFN_vkGetPhysicalDeviceImageFormatProperties>("vkGetPhysicalDeviceImageFormatProperties");
    VkImageFormatProperties p;
    return fn && fn(physical, format, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT | VK_IMAGE_CREATE_BLOCK_TEXEL_VIEW_COMPATIBLE_BIT,
                    &p) == VK_SUCCESS;
}

}  // namespace bc

// whether the physical device can take BC3 output images of the ASTC emulation (and APKLAYER_VULKAN_TEXTURE_BC is not 0); logged
inline bool bcOutput(VkPhysicalDevice physical) {
    using bc::environment;
    const char* v = environment("APKLAYER_VULKAN_TEXTURE_BC");
    if (v && (!strcmp(v, "0") || !strcmp(v, "off"))) return false;
    const char* decoder = environment("APKLAYER_VULKAN_ASTC_DECODER");
    if (decoder && !strcmp(decoder, "old")) return false;  // the per-block diagnostic decoder writes RGBA8
    auto features = host<PFN_vkGetPhysicalDeviceFeatures>("vkGetPhysicalDeviceFeatures");
    auto properties = host<PFN_vkGetPhysicalDeviceProperties>("vkGetPhysicalDeviceProperties");
    auto properties2 = host<PFN_vkGetPhysicalDeviceProperties2>("vkGetPhysicalDeviceProperties2");
    auto formats = host<PFN_vkGetPhysicalDeviceFormatProperties>("vkGetPhysicalDeviceFormatProperties");
    if (!features || !properties || !properties2 || !formats) return false;
    VkPhysicalDeviceFeatures f = {};
    features(physical, &f);
    VkPhysicalDeviceProperties one;
    properties(physical, &one);
    // the transcoder's 4x4 block is 16 consecutive invocations of one subgroup: a compute subgroup of fewer than 16 (Intel's SIMD8) breaks it.
    // The size-control limits are core in Vulkan 1.3; before it the fixed subgroupSize alone, and not on Intel, whose compute size varies.
    const bool v13 = one.apiVersion >= VK_API_VERSION_1_3;
    VkPhysicalDeviceSubgroupProperties subgroup = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
    VkPhysicalDeviceSubgroupSizeControlProperties sizes = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_PROPERTIES, &subgroup};
    VkPhysicalDeviceProperties2 props = {VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, v13 ? static_cast<void*>(&sizes) : &subgroup};
    properties2(physical, &props);
    const uint32_t smallest = v13 ? sizes.minSubgroupSize : (one.vendorID == 0x8086 ? 0 : subgroup.subgroupSize);
    constexpr VkSubgroupFeatureFlags kOps = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT | VK_SUBGROUP_FEATURE_CLUSTERED_BIT |
                                            VK_SUBGROUP_FEATURE_SHUFFLE_BIT;
    VkFormatProperties storage = {}, bc3 = {};
    formats(physical, VK_FORMAT_R32G32B32A32_UINT, &storage);
    formats(physical, VK_FORMAT_BC3_UNORM_BLOCK, &bc3);
    const char* missing = !f.textureCompressionBC ? "textureCompressionBC"
        : !(bc3.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) ? "BC3 filtering"
        : !(storage.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) ? "RGBA32UI storage"
        : !(subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) || (subgroup.supportedOperations & kOps) != kOps ? "clustered/shuffle subgroup operations"
        : smallest < 16 || subgroup.subgroupSize < 16 ? "compute subgroups of at least 16"
        : !bc::imageSupported(physical, VK_FORMAT_BC3_UNORM_BLOCK) || !bc::imageSupported(physical, VK_FORMAT_BC3_SRGB_BLOCK) ? "BC3 storage-compatible images"
        : nullptr;
    if (missing) GFXSTREAM_INFO("ASTC is decoded to RGBA8, not transcoded to BC3: the device lacks %s", missing);
    else GFXSTREAM_INFO("ASTC is transcoded to BC3 (APKLAYER_VULKAN_TEXTURE_BC=0: RGBA8)");
    return !missing;
}

}  // namespace apklayer::vulkan::textures
