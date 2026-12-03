// Per-stage timing of the ASTC/ETC2 emulation (apklayer patch, round 14): which stage blocks the app's gfx thread, and how much decode work a queue
// submit carries. Off by default (one cached bool per call). APKLAYER_VULKAN_TEXTURE_PERF=1 (or APKLAYER_PERF=1) turns it on.
// Output (GFXSTREAM_INFO, stderr/logcat), timestamps are CLOCK_MONOTONIC ms, the clock of "[apklayer] t=<ms>" and of the game's frame log:
//   texperf t=<ms> SLOW <stage> <ms> ms items=<n>      one line for every single call of a stage that took >= 2 ms (APKLAYER_VULKAN_TEXTURE_PERF_SLOW_US)
//   texperf t=<ms> 1s <stage> n= total_ms= max_ms= items=   one line per stage per second (only stages that ran)
// Stages: pipeline.shader / pipeline.compute (vkCreateShaderModule / vkCreateComputePipelines of a decoder), image.setup (descriptor pool, sets, 2 views per
// mip of the first decode of an image), image.create (vkCreateImage of the output + one image per mip), image.bind, decode.lockwait (waiting for the
// decoder lock), decode.record (decompressIfNeeded: all of the above plus the barriers), decode.pixels (items = pixels dispatched, no time),
// submit (vkQueueSubmit of command buffers that hold decodes: wall time of the host call, items = pixels decoded in them).
// A freeze that lines up with a "submit" of many pixels is decode work on the GPU (the compute dispatches share the queue with the frame);
// one that lines up with pipeline.* / image.* is host-driver CPU work on the calling thread.
#pragma once
#include <time.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "../../HostEnvironment.h"
#include "gfxstream/common/logging.h"

namespace apklayer::vulkan::perf {

enum Stage { kPipelineShader, kPipelineCompute, kImageSetup, kImageCreate, kImageBind, kDecodeLockWait, kDecodeRecord, kDecodePixels, kSubmit, kStages };
constexpr const char* kNames[kStages] = {"pipeline.shader", "pipeline.compute", "image.setup", "image.create", "image.bind",
                                         "decode.lockwait", "decode.record", "decode.pixels", "submit"};

inline bool enabled() {
    static const bool on = [] {
        for (const char* name : {"APKLAYER_VULKAN_TEXTURE_PERF", "APKLAYER_PERF"}) {
            const char* v = apklayer::hostGetenv(name);
            if (v && *v && strcmp(v, "0") && strcmp(v, "off")) return true;
        }
        return false;
    }();
    return on;
}

inline uint64_t nowNs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000000ull + uint64_t(ts.tv_nsec);
}

struct Totals {
    std::atomic<uint64_t> count{0}, ns{0}, max{0}, items{0};
};
inline Totals* totals() { static Totals t[kStages]; return t; }

inline void record(Stage stage, uint64_t ns, uint64_t items = 0) {
    static const uint64_t slow = [] {
        const char* v = apklayer::hostGetenv("APKLAYER_VULKAN_TEXTURE_PERF_SLOW_US");
        return (v && *v ? strtoull(v, nullptr, 10) : 2000ull) * 1000;
    }();
    static std::atomic<uint64_t> nextReport{0};
    Totals& t = totals()[stage];
    t.count++; t.ns += ns; t.items += items;
    uint64_t seen = t.max.load(std::memory_order_relaxed);
    while (ns > seen && !t.max.compare_exchange_weak(seen, ns)) {}
    uint64_t now = nowNs();
    if (stage != kDecodePixels && ns >= slow)
        GFXSTREAM_INFO("texperf t=%llu SLOW %s %.2f ms items=%llu", (unsigned long long)(now / 1000000), kNames[stage], ns / 1e6, (unsigned long long)items);
    uint64_t due = nextReport.load(std::memory_order_relaxed);
    if (now < due || !nextReport.compare_exchange_strong(due, now + 1000000000ull)) return;
    for (int s = 0; s < kStages; s++) {
        Totals& u = totals()[s];
        uint64_t n = u.count.exchange(0), total = u.ns.exchange(0), max = u.max.exchange(0), it = u.items.exchange(0);
        if (n) GFXSTREAM_INFO("texperf t=%llu 1s %s n=%llu total_ms=%.2f max_ms=%.2f items=%llu", (unsigned long long)(now / 1000000), kNames[s],
                              (unsigned long long)n, total / 1e6, max / 1e6, (unsigned long long)it);
    }
}

// the stage's wall time from construction to destruction (nothing when off)
struct Scope {
    Stage stage;
    uint64_t start, items;
    explicit Scope(Stage s, uint64_t n = 0) : stage(s), start(enabled() ? nowNs() : 0), items(n) {}
    ~Scope() { if (start) record(stage, nowNs() - start, items); }
};

// pixels the decoder dispatched into a command buffer, taken by the submit that holds it
inline std::mutex& pixelsLock() { static std::mutex m; return m; }
inline std::unordered_map<const void*, uint64_t>& pixelsMap() { static std::unordered_map<const void*, uint64_t> m; return m; }
inline void addPixels(const void* commandBuffer, uint64_t pixels) {
    if (!enabled()) return;
    { std::lock_guard<std::mutex> l(pixelsLock()); pixelsMap()[commandBuffer] += pixels; }
    record(kDecodePixels, 0, pixels);
}
inline uint64_t takePixels(const void* commandBuffer) {
    std::lock_guard<std::mutex> l(pixelsLock());
    auto it = pixelsMap().find(commandBuffer);
    if (it == pixelsMap().end()) return 0;
    uint64_t p = it->second;
    pixelsMap().erase(it);
    return p;
}

}  // namespace apklayer::vulkan::perf
