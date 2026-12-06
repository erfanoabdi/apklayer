/* How long a lazy media service (codec2, the media server, the extractor) stays without clients before it ends. A player opens and releases
 * its codecs per video: ended at once, the next video started codec2 again (28 starts in one session, docs/PERF-REVIEW-2026-12-06.md).
 * APKLAYER_LAZY_GRACE_S (default 60; 0: at once, as before). */
#pragma once
#include "../HostEnvironment.h"
#include <cstdint>
#include <cstdlib>
#include <ctime>
namespace apklayer {
inline int lazyGraceSeconds() {
    const char* v = hostGetenv("APKLAYER_LAZY_GRACE_S");
    return v && *v ? std::atoi(v) : 60;
}
inline int64_t monotonicSeconds() {
    timespec t{};
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec;
}
}
