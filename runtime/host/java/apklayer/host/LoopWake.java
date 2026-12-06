package apklayer.host;

import java.time.Duration;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.locks.LockSupport;
import java.util.concurrent.locks.ReentrantLock;
import org.robolectric.shadows.ShadowSystemClock;

/**
 * The window run loop's sleep (AppHost.step): until the next time anything in the sandbox waits for, or until a host source wakes it. The paused clock
 * moves only when the run loop advances it, and with it the timed waits of the other loopers (ShadowHostMessageQueue) and their vsyncs
 * (ShadowHostDisplayEventReceiver): those register here. Deadlines are CLOCK_MONOTONIC nanoseconds, which the paused clock is advanced to.
 */
final class LoopWake {
    private LoopWake() {}

    /** The longest sleep: what the loop still only polls for (a finish() or a start off the main thread, a dp-less host's answers) waits at most this. */
    static final long CAP_NS = 100_000_000L;
    private static final long TICK_NS = 8_000_000L, MS = 1_000_000L, STALE_NS = 1_000_000_000L;
    private static final int POLL_TIMEOUT = -3;  // ALOOPER_POLL_TIMEOUT
    /** The looper counts whole milliseconds (rounded up: a vsync came 0 to 1 ms late): the rest of one is parked. -Dapklayer.loop.precise=false: rounded up. */
    private static final boolean PRECISE = !"false".equals(System.getProperty("apklayer.loop.precise"));

    private static final Object LOCK = new Object();
    private static boolean pending;  // a wake that no sleep has taken yet; guarded by LOCK
    private static volatile boolean sleeping;
    private static volatile long nativeLooper;  // the main thread's, 0: none
    private static volatile Thread parked;  // the run loop's thread while it parks the end of a sleep
    /** The sleep's deadline; MIN_VALUE while the loop runs (it reads the registrations before it sleeps), MAX_VALUE while it computes one. */
    private static volatile long target = Long.MIN_VALUE;
    private static final Map<Object, Long> WAITS = new ConcurrentHashMap<>();  // a looper thread's timed wait, until that thread removes it
    private static final Map<Long, Long> VSYNCS = new ConcurrentHashMap<>();   // a receiver's pending vsync: the advance that passes it delivers it

    /**
     * A host source has something for the run loop (any thread). Kept until a sleep takes it, whenever it comes: that sleep's pass runs the looper and
     * the follow-ups after it, and what a host queue holds is drained at the start of the next pass, before its sleep.
     */
    static void wake() {
        synchronized (LOCK) { pending = true; LOCK.notifyAll(); }
        Thread end = parked;
        if (end != null) LockSupport.unpark(end);
        long looper = nativeLooper;
        if (sleeping && looper != 0) NativeLooper.wake(looper);
    }

    /** Before the run loop starts (AppHost's wait for the shell's configure): until a host source wakes it or {@code nanos} pass; takes the wake. */
    static void awaitWake(long nanos) throws InterruptedException {
        synchronized (LOCK) {
            if (!pending && nanos > 0) LOCK.wait(nanos / MS, (int) (nanos % MS));
            pending = false;
        }
    }

    /** The run loop is in its sleep: native callbacks on the main thread run now, with a clock that has not been advanced (ShadowHostSystemClock). */
    static boolean sleeping() { return sleeping; }

    static void waiting(Object queue, long deadline) { WAITS.put(queue, deadline); if (deadline < target) wake(); }
    static void done(Object queue) { WAITS.remove(queue); }

    /**
     * A receiver's scheduled vsync. The main thread's Choreographers are the run loop's (it sleeps until their frame). Another looper's (Unity's
     * UnityChoreographer) is delivered by a thread of its own at its time: from the run loop it came only when the main thread finished what it was
     * running (input, layout, an app's message) and the main thread woke at every one of its frames. -Dapklayer.vsync.offmain=false: the run loop's.
     */
    static void vsync(long receiver, long deadline, boolean mainThread) {
        if (!mainThread && OFF_MAIN_THREAD) {
            OFF_MAIN.put(receiver, deadline);
            Thread clock = vsyncClock;
            if (clock == null) clock = startVsyncClock();
            LockSupport.unpark(clock);
            return;
        }
        VSYNCS.put(receiver, deadline);
        if (deadline < target) wake();
    }

    private static final boolean OFF_MAIN_THREAD = !"false".equals(System.getProperty("apklayer.vsync.offmain"));
    private static final Map<Long, Long> OFF_MAIN = new ConcurrentHashMap<>();  // another looper's receiver: its pending vsync
    private static volatile Thread vsyncClock;
    private static final ReentrantLock ADVANCE = new ReentrantLock();

    private static synchronized Thread startVsyncClock() {
        if (vsyncClock != null) return vsyncClock;
        Thread t = new Thread(LoopWake::vsyncClock, "apklayer-vsync-clock");
        t.setDaemon(true);
        vsyncClock = t;
        t.start();
        return t;
    }

    /** Parks until the next vsync of another looper's receiver and delivers it by advancing the clock (which delivers every receiver due then). */
    private static void vsyncClock() {
        while (true) {
            long clock = org.robolectric.shadows.ShadowSystem.nanoTime();
            OFF_MAIN.values().removeIf(at -> at <= clock);  // delivered by an advance (this thread's or the run loop's)
            long next = Long.MAX_VALUE;
            for (long at : OFF_MAIN.values()) next = Math.min(next, at);
            if (next == Long.MAX_VALUE) { LockSupport.park(); continue; }
            long left = next - System.nanoTime();
            if (left > 0) LockSupport.parkNanos(left);
            else if (!advance()) LockSupport.parkNanos(MS / 10);  // another thread is advancing: its advance delivers this one too
        }
    }

    /**
     * Sleeps until {@code deadline} (the main looper's, the script's), an earlier registered one, {@link #CAP_NS} or a wake, then runs what is ready on
     * the main thread's native looper (Chromium's pump, native app code) and advances the clock to CLOCK_MONOTONIC. A native looper is also what the
     * sleep waits on: its file descriptors and ALooper_wake end it. {@code tick}: at most 8 ms (an app's own Looper.loop() runs the follow-ups late).
     */
    static void sleep(long deadline, boolean tick) {
        sleep(deadline, tick ? TICK_NS : CAP_NS);
    }

    /** -Dapklayer.perf: native looper results that were a descriptor's identifier (its owner reads it), and the waits they cost. */
    static volatile int identifiers, identifierWaits;
    private static int lastIdentifier = -1;  // the previous sleep's result when it was an identifier (the run loop's thread)

    /** The same with another longest sleep (ComponentHost: its idle check of the hub). */
    static void sleep(long deadline, long capNs) {
        long looper = NativeLooper.forThread();
        nativeLooper = looper;
        target = Long.MAX_VALUE;
        long now = System.nanoTime(), until = Math.min(deadline, now + capNs);
        long clock = org.robolectric.shadows.ShadowSystem.nanoTime();  // the paused clock
        VSYNCS.values().removeIf(at -> at <= clock);
        for (long at : VSYNCS.values()) until = Math.min(until, at);
        for (Map.Entry<Object, Long> wait : WAITS.entrySet()) {
            long at = wait.getValue();
            if (at > clock) until = Math.min(until, at);
            // advanced past it and the thread still waits: it began its wait after the advance that should have counted, a little more ends it
            else if (clock - at < STALE_NS) until = Math.min(until, now + MS);
            else WAITS.remove(wait.getKey(), at);
        }
        target = until;
        sleeping = true;
        try {
            long left = until - System.nanoTime();
            synchronized (LOCK) {
                if (pending) left = 0;
                else if (looper == 0 && left > 0) LOCK.wait(left / MS, (int) (left % MS));
            }
            if (looper != 0) {
                int result = NativeLooper.pollOnce((int) Math.max(0, (PRECISE ? left : left + MS - 1) / MS));
                // the rest of the last millisecond; a descriptor that gets ready in it waits for the next pass, a wake() ends it
                if (PRECISE && left > 0 && result == POLL_TIMEOUT) park(until);
                // ALOOPER_POLL_* results are negative; an identifier is a descriptor its owner reads itself (ALooper_addFd without a callback): the
                // pass runs the follow-ups, where its owner may read it, at once. Only when the same one is still ready a pass later (nobody reads it) the
                // loop waits a tick (or a host wake) instead of spinning on it, as before for every identifier
                if (result >= 0) {
                    identifiers++;
                    if (result == lastIdentifier && left > 0) {
                        identifierWaits++;
                        synchronized (LOCK) { if (!pending) LOCK.wait(Math.min(TICK_NS, left) / MS, (int) (Math.min(TICK_NS, left) % MS)); }
                    }
                }
                lastIdentifier = result >= 0 ? result : -1;
            }
        } catch (InterruptedException interrupted) {
            Thread.currentThread().interrupt();
        } finally {
            synchronized (LOCK) { pending = false; }  // taken: the looper and the follow-ups come after this
            sleeping = false;
            target = Long.MIN_VALUE;
        }
        // to the monotonic clock, which native code (Gecko's vsync) reads too. Wall time since the previous advance, not since this pass began: time
        // spent running the looper and the follow-ups was dropped, so the app's clock ran at a third of real time under load (ExoPlayer at 8 fps)
        advance();
    }

    private static void park(long until) {
        parked = Thread.currentThread();
        try {
            for (long left; (left = until - System.nanoTime()) > 0 && !Thread.currentThread().isInterrupted(); ) {
                synchronized (LOCK) { if (pending) return; }
                LockSupport.parkNanos(left);
            }
        } finally {
            parked = null;
        }
    }

    /**
     * Advances the paused clock to CLOCK_MONOTONIC. One advance at a time: two threads that read the same paused clock would both add the lag, and the
     * clock would run ahead of real time. Never waits: Robolectric calls the clock's listeners (each receiver's vsync, which posts to its looper's queue)
     * outside its own lock, and a thread holding a MessageQueue's monitor reads the clock (MessageQueue.next), so a blocking lock here could deadlock
     * with the thread delivering a vsync to that queue. A thread that finds an advance running returns false: that advance brings the clock to now.
     */
    static boolean advance() {
        if (!ADVANCE.tryLock()) return false;
        try {
            ShadowSystemClock.advanceBy(Duration.ofNanos(Math.max(0, System.nanoTime() - org.robolectric.shadows.ShadowSystem.nanoTime())));
            return true;
        } finally {
            ADVANCE.unlock();
        }
    }
}
