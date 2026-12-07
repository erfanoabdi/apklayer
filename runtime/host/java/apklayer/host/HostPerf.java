package apklayer.host;

/** -Dapklayer.perf helpers: how often a run loop's thread slept and woke. */
final class HostPerf {
    private HostPerf() {}

    private static final ThreadLocal<long[]> LAST = ThreadLocal.withInitial(() -> new long[1]);

    /** The calling thread's voluntary context switches (its wake-ups from a sleep) since its previous call; -1 if unknown. */
    static long switches() {
        try {
            for (String line : java.nio.file.Files.readAllLines(java.nio.file.Path.of("/proc/thread-self/status"))) {
                if (!line.startsWith("voluntary_ctxt_switches:")) continue;
                long now = Long.parseLong(line.substring(line.indexOf(':') + 1).trim()), before = LAST.get()[0];
                LAST.get()[0] = now;
                return now - before;
            }
        } catch (java.io.IOException | RuntimeException e) {
            // not Linux
        }
        return -1;
    }
}
