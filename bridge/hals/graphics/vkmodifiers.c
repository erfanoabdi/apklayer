/* apklayer graphics HAL, host side: the explicit modifiers the host's Vulkan drivers of the buffer's GPU import (readback.h apklayer_gfx_vk_modifiers).
 * A GPU-render buffer with a tiled modifier (modifiers.c) is also imported by the Vulkan HAL (swapchain images and AHardwareBuffers, Driver.cpp and
 * HardwareBuffer.cpp: VkImageDrmFormatModifierExplicitCreateInfoEXT). EGL's list is Mesa's GL driver's; the Vulkan driver may be another one (AMDVLK
 * beside radeonsi) or list fewer (NVIDIA's EGL listed kinds its Vulkan did not: vkCreateImage failed). Every Vulkan device of the buffer's GPU is
 * asked, as the HAL may end up on any of them; a modifier is kept only when each lists it sampled and colour-attachment, with the same plane count
 * (planes: for the caller to compare with GBM's; modifiers.c keeps the multi-plane ones, AMD DCC and Intel CCS, only when they are allowed). Written here
 * because the HAL's own query (HardwareBuffer.cpp) is Android-side and runs per image, after the buffer exists. */
#include "readback.h"

#include <drm_fourcc.h>
#include <stdio.h>

#if __has_include(<vulkan/vulkan.h>)
#include <dlfcn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <vulkan/vulkan.h>

static VkFormat vk_format(uint32_t fourcc)
{
    switch (fourcc) {
    case DRM_FORMAT_ABGR8888: case DRM_FORMAT_XBGR8888: return VK_FORMAT_R8G8B8A8_UNORM;
    case DRM_FORMAT_ARGB8888: case DRM_FORMAT_XRGB8888: return VK_FORMAT_B8G8R8A8_UNORM;
    case DRM_FORMAT_RGB565: return VK_FORMAT_R5G6B5_UNORM_PACK16;
    case DRM_FORMAT_ABGR2101010: case DRM_FORMAT_XBGR2101010: return VK_FORMAT_A2B10G10R10_UNORM_PACK32;
    case DRM_FORMAT_ABGR16161616F: return VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static int has_ext(const VkExtensionProperties *e, uint32_t n, const char *name)
{
    for (uint32_t i = 0; i < n; i++) if (!strcmp(e[i].extensionName, name)) return 1;
    return 0;
}

int apklayer_gfx_vk_modifiers(struct gbm_device *gbm, uint32_t fourcc, uint64_t *out, int *planes, int max)
{
    VkFormat format = vk_format(fourcc);
    if (format == VK_FORMAT_UNDEFINED) return 0;  /* a format the check does not know: no tiled modifier */
    struct stat st;
    if (fstat(gbm_device_get_fd(gbm), &st) != 0 || !S_ISCHR(st.st_mode)) return -1;
    unsigned vendor = 0;
    char path[96];
    snprintf(path, sizeof path, "/sys/dev/char/%u:%u/device/vendor", major(st.st_rdev), minor(st.st_rdev));
    FILE *f = fopen(path, "r");
    if (f) { if (fscanf(f, "%x", &vendor) != 1) vendor = 0; fclose(f); }

    void *lib = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!lib) return -1;
    PFN_vkGetInstanceProcAddr gipa = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
    PFN_vkCreateInstance create = gipa ? (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance") : NULL;
    VkInstance inst = NULL;
    VkApplicationInfo app = { .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "apklayer-gfx", .apiVersion = VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ic = { .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app };
    if (!create || create(&ic, NULL, &inst) != VK_SUCCESS) return -1;  /* the loader stays loaded (as the shell's): drivers do not all unload cleanly */
#define FN(name) PFN_##name name = (PFN_##name)gipa(inst, #name)
    FN(vkDestroyInstance);
    FN(vkEnumeratePhysicalDevices);
    FN(vkEnumerateDeviceExtensionProperties);
    FN(vkGetPhysicalDeviceProperties2);
    FN(vkGetPhysicalDeviceFormatProperties2);
#undef FN
    int result = -1;  /* no Vulkan device of this GPU: the Vulkan HAL cannot use it either, EGL's list stands */
    enum { kMax = 64 };
    uint64_t keep[kMax];
    int keep_planes[kMax], nkeep = 0;
    VkPhysicalDevice pds[8];
    uint32_t np = 8;
    if (vkDestroyInstance && vkEnumeratePhysicalDevices && vkEnumerateDeviceExtensionProperties && vkGetPhysicalDeviceProperties2 &&
        vkGetPhysicalDeviceFormatProperties2 && vkEnumeratePhysicalDevices(inst, &np, pds) >= 0) {
        for (uint32_t d = 0; d < np; d++) {
            uint32_t ne = 0;
            vkEnumerateDeviceExtensionProperties(pds[d], NULL, &ne, NULL);
            VkExtensionProperties *ext = calloc(ne ? ne : 1, sizeof *ext);
            if (!ext) continue;
            vkEnumerateDeviceExtensionProperties(pds[d], NULL, &ne, ext);
            int drm_ext = has_ext(ext, ne, VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME);
            int mod_ext = has_ext(ext, ne, VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME);
            free(ext);
            VkPhysicalDeviceDrmPropertiesEXT drm = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT };
            VkPhysicalDeviceProperties2 props = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = drm_ext ? &drm : NULL };
            vkGetPhysicalDeviceProperties2(pds[d], &props);
            int same = drm_ext ? (drm.hasRender && makedev(drm.renderMajor, drm.renderMinor) == st.st_rdev) ||
                                     (drm.hasPrimary && makedev(drm.primaryMajor, drm.primaryMinor) == st.st_rdev)
                               : vendor && props.properties.vendorID == vendor;  /* a driver that cannot name its node: any of the same vendor */
            if (!same) continue;
            VkDrmFormatModifierPropertiesEXT mods[kMax];
            VkDrmFormatModifierPropertiesListEXT list = { .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT, .drmFormatModifierCount = 0 };
            VkFormatProperties2 fp = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &list };
            if (mod_ext) {
                vkGetPhysicalDeviceFormatProperties2(pds[d], format, &fp);
                if (list.drmFormatModifierCount > kMax) list.drmFormatModifierCount = kMax;
                list.pDrmFormatModifierProperties = mods;
                vkGetPhysicalDeviceFormatProperties2(pds[d], format, &fp);
            }
            const VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT;
            uint64_t these[kMax];
            int these_planes[kMax], nthese = 0;
            for (uint32_t i = 0; i < list.drmFormatModifierCount; i++)
                if ((mods[i].drmFormatModifierTilingFeatures & need) == need) {
                    these_planes[nthese] = (int)mods[i].drmFormatModifierPlaneCount;
                    these[nthese++] = mods[i].drmFormatModifier;
                }
            if (result < 0) {  /* the first device of this GPU: its list */
                memcpy(keep, these, sizeof(uint64_t) * (size_t)nthese);
                memcpy(keep_planes, these_planes, sizeof(int) * (size_t)nthese);
                nkeep = nthese;
            } else {  /* another driver of the same GPU: what both list, with the same planes */
                int k = 0;
                for (int i = 0; i < nkeep; i++)
                    for (int j = 0; j < nthese; j++)
                        if (keep[i] == these[j] && keep_planes[i] == these_planes[j]) { keep_planes[k] = keep_planes[i]; keep[k++] = keep[i]; break; }
                nkeep = k;
            }
            result = 0;
        }
    }
    if (vkDestroyInstance) vkDestroyInstance(inst, NULL);
    if (result < 0) return -1;
    int copied = nkeep < max ? nkeep : max;
    memcpy(out, keep, sizeof(uint64_t) * (size_t)copied);
    if (planes) memcpy(planes, keep_planes, sizeof(int) * (size_t)copied);
    return copied;
}
#else
int apklayer_gfx_vk_modifiers(struct gbm_device *gbm, uint32_t fourcc, uint64_t *out, int *planes, int max)
{
    (void)gbm; (void)fourcc; (void)out; (void)planes; (void)max;
    return 0;  /* built without the Vulkan headers: unchecked, so no tiled modifier (LINEAR) */
}
#endif
