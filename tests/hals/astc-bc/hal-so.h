// vulkan-astc-bc-test: where the HAL's texture-emulation entry points come from.
// linkedHal: the sources compiled into this program (APKLAYER_BC_TEST_LINKED, build.sh's default).
// loadHal: a built vulkan.apklayer.so (Android x86_64), loaded with bionic_translation as apklayer's btload loads Android libraries:
// libdl_bio.so from $APKLAYER_NATIVE, the library's own directory and $BIONIC_LD_LIBRARY_PATH as the search path (run under `apklayer env`,
// which sets both). The entry points are the library's exported C++ functions (Itanium names, the same on the host).
#pragma once
#include "vk.h"
#include <link.h>
#include <string>

inline bool linkedHal(Hal* hal) {
#ifdef APKLAYER_BC_TEST_LINKED
    *hal = {tx::instanceProc, tx::prepare, tx::created, tx::destroyed, tx::deviceProc, tx::createImage, tx::destroyImage};
    return true;
#else
    (void)hal;
    printf("FAIL this build has no HAL compiled in: give --hal vulkan.apklayer.so\n");
    return false;
#endif
}

inline bool loadHal(const char* path, Hal* hal) {
    const char* native = getenv("APKLAYER_NATIVE");
    if (!native) { printf("FAIL --hal needs APKLAYER_NATIVE (run under `apklayer env`)\n"); return false; }
    std::string dl = std::string(native) + "/libdl_bio.so";
    void* bio = dlopen(dl.c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (!bio) { printf("FAIL %s\n", dlerror()); return false; }
    auto parse = reinterpret_cast<void (*)(const char*, const char*)>(dlsym(bio, "dl_parse_library_path"));
    auto open = reinterpret_cast<void* (*)(const char*, int)>(dlsym(bio, "bionic_dlopen"));
    auto find = reinterpret_cast<void* (*)(void*, const char*)>(dlsym(bio, "bionic_dlsym"));
    auto error = reinterpret_cast<char* (*)()>(dlsym(bio, "bionic_dlerror"));
    auto debug = reinterpret_cast<r_debug**>(dlsym(bio, "_r_debug_ptr"));
    if (!parse || !open || !find || !error || !debug) { printf("FAIL %s lacks the bionic_translation loader\n", dl.c_str()); return false; }
    *debug = &_r_debug;
    std::string dir(path);
    dir = dir.find('/') == std::string::npos ? "." : dir.substr(0, dir.rfind('/'));
    const char* system = getenv("BIONIC_LD_LIBRARY_PATH");
    std::string search = dir + (system ? std::string(":") + system : "");
    parse(search.c_str(), ":");
    void* lib = open(path, RTLD_NOW);
    if (!lib) { printf("FAIL bionic_dlopen %s: %s\n", path, error()); return false; }
#define APKLAYER_HAL_SYM(field, name)                                                                     \
    hal->field = reinterpret_cast<decltype(hal->field)>(find(lib, name));                                  \
    if (!hal->field) { printf("FAIL %s does not export %s\n", path, name); return false; }
    APKLAYER_HAL_SYM(instanceProc, "_ZN8apklayer6vulkan8textures12instanceProcEPKc")
    APKLAYER_HAL_SYM(prepare, "_ZN8apklayer6vulkan8textures7prepareEP16VkPhysicalDevice_TPK18VkDeviceCreateInfoPNS1_13DeviceRequestE")
    APKLAYER_HAL_SYM(created, "_ZN8apklayer6vulkan8textures7createdEP16VkPhysicalDevice_TP10VkDevice_TPNS1_13DeviceRequestE8VkResult")
    APKLAYER_HAL_SYM(destroyed, "_ZN8apklayer6vulkan8textures9destroyedEP10VkDevice_T")
    APKLAYER_HAL_SYM(deviceProc, "_ZN8apklayer6vulkan8textures10deviceProcEP10VkDevice_TPKc")
    APKLAYER_HAL_SYM(createImage, "_ZN8apklayer6vulkan8textures11createImageEP10VkDevice_TPK17VkImageCreateInfoPP9VkImage_TP8VkResult")
    APKLAYER_HAL_SYM(destroyImage, "_ZN8apklayer6vulkan8textures12destroyImageEP10VkDevice_TP9VkImage_T")
#undef APKLAYER_HAL_SYM
    printf("HAL: %s (bionic_translation)\n", path);
    return true;
}
