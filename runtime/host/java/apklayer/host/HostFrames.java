package apklayer.host;

import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import org.robolectric.res.android.NativeObjRegistry;
import org.robolectric.shadows.ShadowChoreographer;
import org.robolectric.shadows.ShadowDisplayEventReceiver;
import org.robolectric.util.ReflectionHelpers;

/**
 * The main thread's Java Choreographer paced by the compositor, as SurfaceFlinger's vsync paces it on a device: a scheduled vsync asks the shell for
 * the window's next frame callback (the request the native Choreographer makes through HostVsync, under an id of its own) and is delivered when it
 * comes. The fixed timer of ShadowDisplayEventReceiver (patches/robolectric 0031: a grid of the refresh interval) ran on its own phase beside the
 * compositor's, so a frame now and then came twice in one refresh or not at all. The timer stays as the fallback: a frame that has no callback within
 * {@link #FALLBACK_FRAMES} intervals comes from it, and while the compositor has not answered for {@link #PACED_NS} (a window not mapped yet, hidden
 * or minimized, a frame source it does not paint) every frame does, as before. Other loopers'
 * Choreographers keep the timer (LoopWake's vsync clock). -Dapklayer.vsync.frames=false: the timer alone.
 */
final class HostFrames {
    private HostFrames() {}

    /** The id the shell echoes in its MSG_VSYNC for these requests (HostVsync's use the window's id, 1). */
    static final int REQUEST_ID = 0x4a46;
    private static final boolean ON = !"false".equals(System.getProperty("apklayer.vsync.frames"));
    private static final long FALLBACK_FRAMES = 2;
    /** A frame waits for the compositor only while it answered within this: otherwise the timer paces it, at the full rate. */
    private static final long PACED_NS = 250_000_000L;

    private static volatile ShellClient shell;
    private static final Map<Long, Object> PENDING = new ConcurrentHashMap<>();  // receiver pointer -> its NativeDisplayEventReceiver
    private static long requestedAt;  // System.nanoTime() of the request the shell has not answered, 0: none; guarded by HostFrames.class

    // -Dapklayer.perf: frames from the compositor and from the fallback, in 2 s windows (AppHost's clock line)
    static volatile int compositorFrames, fallbackFrames;

    /**
     * -Dapklayer.perf, also with the timer alone: while the main Choreographer has frames (in the last {@link #ACTIVE_NS}), the shell's frame callbacks
     * are asked for back to back, and each compositor refresh counts the Java frames delivered since the one before: 0 a frame skipped, 2 or more
     * doubled. With them how late after the compositor's frame a Java frame came (its phase), in microseconds.
     */
    private static final boolean PERF = Boolean.getBoolean("apklayer.perf");
    private static final long ACTIVE_NS = 100_000_000L;
    private static volatile ShellClient probe;
    private static volatile long lastJavaFrame, lastCompositorFrame;
    private static int javaFrames;  // since the last compositor frame; guarded by HostFrames.class
    static final int[] PERIODS = new int[3];  // compositor refreshes with 0, 1, 2+ Java frames; guarded by HostFrames.class
    private static long phaseSum, phaseSquares, phaseCount;  // guarded by HostFrames.class

    static void attach(ShellClient client) {
        if (ON) shell = client;
        if (PERF) probe = client;
    }

    /** The perf counters as one line, reset (AppHost's clock line). */
    static synchronized String perfLine() {
        double mean = phaseCount == 0 ? 0 : (double) phaseSum / phaseCount, sd = phaseCount == 0 ? 0 : Math.sqrt(Math.max(0, (double) phaseSquares / phaseCount - mean * mean));
        String line = String.format("frames compositor %d fallback %d, refreshes with 0/1/2+ Java frames %d/%d/%d, phase %.0f us sd %.0f",
                compositorFrames, fallbackFrames, PERIODS[0], PERIODS[1], PERIODS[2], mean, sd);
        compositorFrames = fallbackFrames = 0;
        PERIODS[0] = PERIODS[1] = PERIODS[2] = 0;
        phaseSum = phaseSquares = phaseCount = 0;
        return line;
    }

    /**
     * The main thread's receiver scheduled a vsync, which the timer put at {@code timerAt}: it waits for the compositor's frame instead, the timer
     * moved to the fallback. Returns the deadline the run loop sleeps to, {@code timerAt} when there is no shell.
     */
    static long schedule(long receiver, long timerAt) {
        ShellClient client = shell;
        if (client == null) {
            if (probe != null) ask(probe, System.nanoTime(), ShadowChoreographer.getFrameDelay().toNanos());
            return timerAt;
        }
        long interval = ShadowChoreographer.getFrameDelay().toNanos(), now = System.nanoTime();
        if (now - lastCompositorFrame > PACED_NS) {
            // no frame callback lately (none yet, a hidden window, a shell whose frame source the compositor does not paint): the timer's frame,
            // as before; the request goes out, so the frames follow the compositor's as soon as it answers
            ask(client, now, interval);
            return timerAt;
        }
        Object nativeReceiver = registry().getNativeObject(receiver);
        long fallback;
        synchronized (nativeReceiver) {
            long at = ReflectionHelpers.getField(nativeReceiver, "vsyncAt");
            if (at == 0) return timerAt;  // delivered meanwhile
            if (PENDING.putIfAbsent(receiver, nativeReceiver) != null) return at;  // already waits (the fallback is set)
            fallback = Math.max(at, now + FALLBACK_FRAMES * interval);
            ReflectionHelpers.setField(nativeReceiver, "vsyncAt", fallback);
        }
        nextVsync(fallback, timerAt);
        ask(client, now, interval);
        return fallback;
    }

    private static void ask(ShellClient client, long now, long interval) {
        boolean ask;
        synchronized (HostFrames.class) {
            // the shell keeps one request per id until a frame answers it; asked again only when it may have been lost (a minimized window keeps it)
            ask = requestedAt == 0 || now - requestedAt > FALLBACK_FRAMES * interval;
            if (ask) requestedAt = now;
        }
        if (ask) client.sendVsyncRequest(REQUEST_ID);
    }

    /** The compositor's frame callback (the shell reader's thread): every waiting receiver's vsync is now; the run loop wakes for it. */
    static void frame() {
        long now = System.nanoTime();
        synchronized (HostFrames.class) {
            requestedAt = 0;
            if (PERF && now - lastJavaFrame < ACTIVE_NS) PERIODS[Math.min(2, javaFrames)]++;
            javaFrames = 0;
        }
        lastCompositorFrame = now;
        ShellClient client = probe;
        if (client != null && now - lastJavaFrame < ACTIVE_NS) ask(client, now, ShadowChoreographer.getFrameDelay().toNanos());
        boolean any = false;
        for (Map.Entry<Long, Object> e : PENDING.entrySet()) {
            Object nativeReceiver = e.getValue();
            PENDING.remove(e.getKey(), nativeReceiver);
            synchronized (nativeReceiver) {
                long at = ReflectionHelpers.getField(nativeReceiver, "vsyncAt");
                if (at == 0) continue;  // the fallback delivered it
                ReflectionHelpers.setField(nativeReceiver, "vsyncAt", Math.min(at, now));
            }
            any = true;
            LoopWake.vsync(e.getKey(), now, true);
        }
        if (any) {
            compositorFrames++;
            nextVsync(now, 0);
            LoopWake.wake();
        }
    }

    /** The fallback delivered a receiver's vsync (the clock advance passed it): it no longer waits for the compositor. */
    static void delivered(long receiver) {
        if (PENDING.remove(receiver) != null) fallbackFrames++;
        if (!PERF || !android.os.Looper.getMainLooper().isCurrentThread()) return;
        long now = System.nanoTime(), phase = (now - lastCompositorFrame) / 1000;
        lastJavaFrame = now;
        synchronized (HostFrames.class) {
            javaFrames++;
            if (phase < 100_000) { phaseSum += phase; phaseSquares += phase * phase; phaseCount++; }
        }
    }

    private static NativeObjRegistry<?> registry() {
        return ReflectionHelpers.getStaticField(ShadowDisplayEventReceiver.class, "nativeObjRegistry");
    }

    /** ShadowChoreographer's one next vsync, which the run loop sleeps to (AppHost.deadline): {@code at} when it is earlier, or in place of {@code replaces}. */
    private static void nextVsync(long at, long replaces) {
        long next = ShadowChoreographer.getNextVsyncTimeNanos();
        if (next == 0 || next == replaces || next <= org.robolectric.shadows.ShadowSystem.nanoTime() || at < next)
            ReflectionHelpers.callStaticMethod(ShadowChoreographer.class, "setNextVsyncTimeNanos", ReflectionHelpers.ClassParameter.from(long.class, at));
    }
}
