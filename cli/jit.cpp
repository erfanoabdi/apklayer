#include "jit.h"

#include <unistd.h>

#include "util.h"

namespace apklayer {

// Measured on a 12-CPU, 31 GB x86_64 PC (perf5 c2, CHANGELOG): C1 only (-XX:TieredStopAtLevel=1, what every JVM had) runs an app's hot Java
// 2.2-2.8x slower than C2, its own code and the framework's alike (a Java workload's work done in its 30th to 60th second: 345-417k vs 853-915k
// batches; view trees built and laid out: 3.0-3.6k vs 9.5-9.9k). The tiering costs: level-3 profiled code and C2 compiles, which a light app
// whose code is only lukewarm keeps paying (uibench's list scroll, its last 45 s: +45-80% JVM CPU with HotSpot's thresholds), and more code
// cache and metaspace. C2 thresholds 4x HotSpot's (only really hot code reaches C2) without the AOT cache's training replay: the scroll +35-40%
// (~0.4 s CPU in 45 s, ~1% of a core), +20-35 MB PSS, the hot path's speed kept; start (first frame) unchanged. A JVM cannot raise
// TieredStopAtLevel later, so the choice is made per launch: auto takes C2 where memory and cores are plentiful (desktops), C1 on phones and
// small machines.
std::string jitMode() {
    std::string mode = getenvOr("APKLAYER_JIT", "auto");
    if (mode == "c1" || mode == "c2") return mode;
    long pages = sysconf(_SC_PHYS_PAGES), pageSize = sysconf(_SC_PAGESIZE), cpus = sysconf(_SC_NPROCESSORS_ONLN);
    long long ramMb = pages > 0 && pageSize > 0 ? static_cast<long long>(pages) * pageSize / (1 << 20) : 0;
    return ramMb >= 12 * 1024 - 512 && cpus >= 6 ? "c2" : "c1";  // a "12 GB" machine reports a little less
}

void jitArgs(std::vector<std::string>& jvm) {
    if (jitMode() != "c2") return;
    bool cache = false;
    for (size_t i = 0; i < jvm.size(); i++) {
        cache |= jvm[i].rfind("-XX:AOTCache=", 0) == 0;
        if (jvm[i] == "-XX:TieredStopAtLevel=1") {
            jvm[i] = "-XX:TieredStopAtLevel=4";
            jvm.insert(jvm.begin() + i + 1, {"-XX:Tier4InvocationThreshold=20000", "-XX:Tier4MinInvocationThreshold=2400", "-XX:Tier4CompileThreshold=60000",
                                             "-XX:Tier4BackEdgeThreshold=160000"});
            i += 4;
        }
    }
    // the AOT cache's training data (JEP 515) not replayed: from a C1-only training it pins every method the spare's preparation ran at C1 (hot
    // Java only 1.1-1.2x faster than C1 only); from a tiered one it compiled more and later (the scroll: +75% CPU instead of +40%, +17 MB PSS)
    // for the same speed. Diagnostic: after hostJvmArgs' -XX:+UnlockDiagnosticVMOptions
    if (cache) jvm.push_back("-XX:-AOTReplayTraining");
}

}  // namespace apklayer
