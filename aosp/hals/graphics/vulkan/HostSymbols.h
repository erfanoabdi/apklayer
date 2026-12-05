// The host Vulkan loader's entry points, looked up once per name (apklayer patch, round 13).
// The HAL is an Android library: its dlsym is bionic_translation's apkenv_loader_dlsym (a mutex, a failing glibc dlsym of "bionic_<name>" through
// every loaded library with the error string built, a walk over the soinfo list, then the real glibc dlsym). The texture emulation's wrappers
// (vkCmdBindPipeline, vkCmdBindDescriptorSets, vkCmdPushConstants, vkBeginCommandBuffer, vkCmdPipelineBarrier, vkCmdCopy*, vkQueueSubmit)
// resolved their host function on EVERY call: on Endfield (mp100, perf of the 10 s spot) UnityGfxDeviceWorker spent 1.6% of all process samples
// (about 5% of one core, 17% of that thread) in apkenv_loader_dlsym / do_we_have_this_handle / do_lookup_x.
// A symbol of an open handle never changes (the host library is never closed), so a hit is cached; a miss (null) is not, exactly as before.
// APKLAYER_VK_SYMBOL_CACHE=off restores the lookup on every call. Lock-free: immutable entries published by compare-and-swap, never freed.
#pragma once
#include <dlfcn.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#include "../../HostEnvironment.h"

namespace apklayer::vulkan {

inline bool symbolCacheEnabled() {
    static const bool enabled = []() { const char* v = apklayer::hostGetenv("APKLAYER_VK_SYMBOL_CACHE"); return !v || strcmp(v, "off") != 0; }();
    return enabled;
}

// The hot wrappers (TextureCommands.cpp: one call per vkCmdBindPipeline/vkCmdBindDescriptorSets/...) keep the resolved function in a pointer of their own,
// one per call site: a load and a test instead of a hash, a probe and a string compare. A null answer is not kept (looked up again, as before).
// `lookup` is the expression that resolves it (hostSymbol(name)).
#define APKLAYER_VK_HOST_FN(T, lookup)                                                               \
    ([]() -> T {                                                                                     \
        static std::atomic<void*> kept;                                                              \
        void* f = kept.load(std::memory_order_relaxed);                                              \
        if (!f) {                                                                                    \
            f = (lookup);                                                                            \
            if (f && ::apklayer::vulkan::symbolCacheEnabled()) kept.store(f, std::memory_order_relaxed); \
        }                                                                                            \
        return reinterpret_cast<T>(f);                                                               \
    }())

inline void* cachedHostSymbol(void* library, const char* name) {
    if (!library || !name) return nullptr;
    if (!symbolCacheEnabled()) return dlsym(library, name);
    struct Entry {
        void* library;
        std::string name;
        void* symbol;
    };
    constexpr size_t kSlots = 2048;  // a power of two; the HAL names about 120 functions
    static std::atomic<Entry*> table[kSlots];
    uint32_t hash = 2166136261u;
    for (const char* c = name; *c; c++) hash = (hash ^ (uint8_t)*c) * 16777619u;
    for (size_t probe = 0; probe < 64; probe++) {
        std::atomic<Entry*>& slot = table[(hash + probe) & (kSlots - 1)];
        Entry* e = slot.load(std::memory_order_acquire);
        if (e) {
            if (e->library == library && e->name == name) return e->symbol;
            continue;
        }
        void* symbol = dlsym(library, name);
        if (!symbol) return nullptr;
        Entry* fresh = new Entry{library, name, symbol};
        Entry* expected = nullptr;
        if (slot.compare_exchange_strong(expected, fresh, std::memory_order_acq_rel)) return symbol;
        delete fresh;
        if (expected->library == library && expected->name == name) return expected->symbol;
    }
    return dlsym(library, name);
}

}  // namespace apklayer::vulkan
