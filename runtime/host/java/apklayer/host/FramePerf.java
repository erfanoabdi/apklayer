package apklayer.host;

import android.app.Activity;
import android.os.Handler;
import android.os.HandlerThread;
import android.view.FrameMetrics;
import android.view.Window;
import java.util.Arrays;

/**
 * -Dapklayer.perf=true: HWUI's own frame metrics of an activity's window, one line every 2 s of drawn frames: where a frame's time went, UI thread
 * (input, animation, layout, draw: building the display list) against RenderThread (sync, command issue, swap) and the GPU. Medians and p90 in ms.
 */
final class FramePerf implements Window.OnFrameMetricsAvailableListener {
    private static Handler handler;
    private static final int[] FIELDS = {FrameMetrics.UNKNOWN_DELAY_DURATION, FrameMetrics.INPUT_HANDLING_DURATION, FrameMetrics.ANIMATION_DURATION,
            FrameMetrics.LAYOUT_MEASURE_DURATION, FrameMetrics.DRAW_DURATION, FrameMetrics.SYNC_DURATION, FrameMetrics.COMMAND_ISSUE_DURATION,
            FrameMetrics.SWAP_BUFFERS_DURATION, FrameMetrics.GPU_DURATION, FrameMetrics.TOTAL_DURATION};
    private static final String[] NAMES = {"delay", "input", "anim", "layout", "draw", "sync", "issue", "swap", "gpu", "total"};
    private final String name;
    private final long[][] samples = new long[FIELDS.length][256];
    private int count;
    private long since = System.nanoTime();

    private FramePerf(String name) { this.name = name; }

    static synchronized void watch(Activity a) {
        if (handler == null) {
            HandlerThread t = new HandlerThread("apklayer-frameperf");
            t.setDaemon(true);
            t.start();
            handler = new Handler(t.getLooper());
        }
        a.getWindow().addOnFrameMetricsAvailableListener(new FramePerf(a.getClass().getSimpleName()), handler);
    }

    @Override
    public void onFrameMetricsAvailable(Window window, FrameMetrics m, int dropCountSinceLastInvocation) {
        if (count == samples[0].length) for (int i = 0; i < FIELDS.length; i++) samples[i] = Arrays.copyOf(samples[i], count * 2);
        for (int i = 0; i < FIELDS.length; i++) samples[i][count] = m.getMetric(FIELDS[i]);
        count++;
        long now = System.nanoTime();
        if (now - since < 2_000_000_000L) return;
        StringBuilder line = new StringBuilder("[apklayer] frames " + name + ": " + count + " in " + (now - since) / 1_000_000 + " ms;");
        for (int i = 0; i < FIELDS.length; i++) {
            long[] v = Arrays.copyOf(samples[i], count);
            Arrays.sort(v);
            line.append(' ').append(NAMES[i]).append(' ').append(ms(v[count / 2])).append('/').append(ms(v[count * 9 / 10]));
        }
        System.out.println(line);
        System.out.println("[apklayer] threads cpu ms: " + threadCpu());
        count = 0;
        since = now;
    }

    private static final java.util.Map<String, Long> lastCpu = new java.util.HashMap<>();

    /** CPU time (utime+stime, ms) per thread name since the last report, the busiest first: the process's whole cost, Java or not. */
    private static String threadCpu() {
        java.util.Map<String, Long> now = new java.util.HashMap<>();
        java.io.File[] tasks = new java.io.File("/proc/self/task").listFiles();
        for (java.io.File t : tasks == null ? new java.io.File[0] : tasks) {
            try {
                String stat = new String(java.nio.file.Files.readAllBytes(new java.io.File(t, "stat").toPath()));
                int open = stat.indexOf('('), close = stat.lastIndexOf(')');
                String[] f = stat.substring(close + 2).split(" ");
                long ticks = Long.parseLong(f[11]) + Long.parseLong(f[12]);
                now.merge(stat.substring(open + 1, close).replaceAll("[0-9]+$", "#"), ticks * 10, Long::sum);
            } catch (java.io.IOException | RuntimeException gone) { }
        }
        StringBuilder out = new StringBuilder();
        now.entrySet().stream().map(e -> java.util.Map.entry(e.getKey(), e.getValue() - lastCpu.getOrDefault(e.getKey(), 0L)))
                .filter(e -> e.getValue() > 0).sorted((a, b) -> Long.compare(b.getValue(), a.getValue())).limit(10)
                .forEach(e -> out.append(e.getKey()).append('=').append(e.getValue()).append(' '));
        lastCpu.clear();
        lastCpu.putAll(now);
        return out.toString();
    }

    private static String ms(long ns) { return String.format(java.util.Locale.ROOT, "%.1f", ns / 1e6); }
}
