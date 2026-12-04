package apklayer.host;

import android.app.Application;
import android.os.Looper;
import java.nio.file.Path;
import java.time.Duration;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.internal.AndroidSandbox;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowPausedLooper;
import org.robolectric.shadows.ShadowSystemClock;

/** Headless application process: service/provider lifecycle uses the normal sandbox main looper. */
public final class ComponentHost implements Runnable {
    private final AndroidSandbox sandbox;
    private final Path apk;
    public ComponentHost(AndroidSandbox sandbox, Path apk, Path ignored) { this.sandbox = sandbox; this.apk = apk; }
    @Override public void run() {
        Thread.currentThread().setContextClassLoader(AppClassLoader.app != null ? AppClassLoader.app : sandbox.getRobolectricClassLoader());  // the app's own loader, as on Android
        StartTrace.mark("componenthost run");
        AppEnvironment.setUpApplication(sandbox, apk, false);
        StartTrace.mark("application set up");
        AppEnvironment.nameProcessEarly();  // before the app's code, as Android's setArgV0
        HostProviders.installEarly();  // Android's security providers before the app's code (its onCreate may take a default trust manager)
        Application app = RuntimeEnvironment.getApplication();
        StartTrace.mark("application created (onCreate done)");
        AppEnvironment.startRuntime(app);
        StartTrace.mark("runtime started");
        AppEnvironment.installSystemPackage(app);
        HubClient client = HubClient.attach(app);
        StartTrace.mark("hub attached");
        System.out.println("[apklayer] component-host READY " + app.getPackageName() + " pid=" + android.os.Process.myPid());
        AppSpare.launchStarted();
        // no cached processes (the owner's rule; Android keeps them until memory runs short): a host that nothing keeps (status, HubTrim) and that was not
        // used for IDLE_EXIT_MS ends, as its last service's end does (Services.exitIfIdle); a provider's next client starts it again (RemoteProvider
        // retries a dead provider through the hub). What runs in system_server on a device (android:process="system": SettingsProvider, which every
        // start reads), uid 1000 and persistent apps stay.
        idleExitNs = Long.getLong("apklayer.hostidlems", 60_000) * 1_000_000L;
        android.content.pm.ApplicationInfo info = app.getApplicationInfo();
        resident = "system".equals(info.processName) || android.os.Process.myUid() == android.os.Process.SYSTEM_UID
                || (info.flags & android.content.pm.ApplicationInfo.FLAG_PERSISTENT) != 0;
        // whose started services may run on in the background: the push provider's (GMS, microG: in a device's power-save allowlist), and those of apps
        // from before Android 8's background limits
        exempt = "com.google.android.gms".equals(app.getPackageName()) || info.targetSdkVersion < android.os.Build.VERSION_CODES.O;
        System.out.println("[apklayer] component-host process " + info.processName + (resident ? ": resident" : ": ends when idle" + (exempt ? ", its started services keep it" : "")));
        // from here on SIGTERM is an orderly stop (the loop below ends, due work is saved); before, while the application is set up and attached to
        // the hub, the JVM's default exit: a stop that ends the hub meanwhile left the setup waiting for it and the host to the hub's SIGKILL
        sun.misc.Signal.handle(new sun.misc.Signal("TERM"), signal -> stopping = true);
        ShadowPausedLooper looper = Shadow.extract(Looper.getMainLooper());
        boolean[] told = {false};
        long[] askAt = {0};
        ready = true;
        loop(() -> {
            if (!client.alive()) return true;
            if (resident || idleExitNs <= 0) return false;
            long now = System.nanoTime(), next = looper.getNextScheduledTaskTime().toMillis();
            messageDue = next != 0 && next - android.os.SystemClock.uptimeMillis() <= idleExitNs / 1_000_000;
            if (now - lastUse() <= idleExitNs) { told[0] = false; return false; }
            if (now < askAt[0]) return false;
            int status = status();
            if ((status & HubTrim.NEEDED) == 0 && client.mayEnd(status)) { endUnneeded(); return true; }
            askAt[0] = now + idleExitNs / 4;
            if (!told[0]) {  // unused, yet kept: say once by what
                told[0] = true;
                System.out.println("[apklayer] component-host stays: " + ((status & HubTrim.NEEDED) == 0 ? "needed through its bindings or app" : "of its own") + ", "
                        + ShadowHostRealBinder.IN_FLIGHT.get() + " calls in flight, " + (HostJobs.running() ? "a job runs, " : "") + "services:" + Services.describe()
                        + (next == 0 ? "" : ", next message in " + (next - android.os.SystemClock.uptimeMillis()) + " ms"));
            }
            return false;
        });
        saveDueWork(app);
        NativeLoader.endWithoutNativeDestructors();
    }

    private static volatile long idleExitNs;
    private static volatile boolean ready, resident, exempt, messageDue;
    private static final int MESSAGE_PATIENCE = 5;  // idle windows

    private static long lastUse() { return Math.max(ShadowHostRealBinder.LAST_TRANSACTION, Services.touched); }

    /** What keeps this process, as HubTrim's bits (any thread): its own reasons, not its bindings, which the hub knows. Outgoing bindings keep nothing. */
    static int status() {
        if (!ready || resident || idleExitNs <= 0) return HubTrim.NEEDED;
        long unused = System.nanoTime() - lastUse();
        int status = Services.status(exempt);
        // a message due soon is work under way (delayed writes), for a while: an app's endless timer does not keep a process nobody uses
        if (ShadowHostRealBinder.IN_FLIGHT.get() > 0 || unused <= idleExitNs || HostJobs.running() || messageDue && unused <= MESSAGE_PATIENCE * idleExitNs) status |= HubTrim.NEEDED;
        return status;
    }

    /** The hub agreed that nothing needs this process (main thread): background services are stopped, then it ends as for a SIGTERM. */
    static void endUnneeded() {
        if (stopping) return;
        System.out.println("[apklayer] component-host idle for " + idleExitNs / 1_000_000 + " ms (nothing needs it): exiting");
        Services.stopInBackground();
        stop();
    }

    /** Runs the main looper until {@link #stop} (SIGTERM, an idle host) or {@code end} says so. */
    static void loop(java.util.function.BooleanSupplier end) {
        ShadowPausedLooper looper = Shadow.extract(Looper.getMainLooper());
        do step(looper); while (!stopping && !end.getAsBoolean());
    }
    static void stop() { stopping = true; }

    /** After a stop: the work due within STOP_WORK_MS runs first (pending writes; SharedPreferences.apply, SettingsState's), then the process may end. */
    static void saveDueWork(Application app) {
        if (!stopping) return;  // the hub went away: nothing asked for an orderly stop
        ShadowPausedLooper looper = Shadow.extract(Looper.getMainLooper());
        long due = android.os.SystemClock.uptimeMillis() + STOP_WORK_MS, deadline = System.nanoTime() + STOP_DEADLINE_MS * 1_000_000L;
        android.app.QueuedWork.waitToFinish();
        while (PendingWork.dueBefore(due) && System.nanoTime() < deadline) step(looper);
        PendingWork.awaitOtherLoopers(deadline);  // the settings provider saves on its own handler thread
        System.out.println("[apklayer] component-host stopped " + app.getPackageName() + " after " + ((System.nanoTime() - deadline) / 1_000_000 + STOP_DEADLINE_MS) + " ms of due work");
    }

    private static final long STOP_WORK_MS = 2000, STOP_DEADLINE_MS = 3500;  // SettingsState's longest write delay; under `stop`'s 5 s before SIGKILL
    private static volatile boolean stopping;

    private static final long IDLE_POLL_MS = 250;  // an idle host's check of the hub and of `stop`

    private static void step(ShadowPausedLooper looper) {
        // until the next message is due (a post wakes the queue at once): an 8 ms tick kept each idle host at ~20% of a phone core;
        // the main thread's native looper (no wake of its own here) keeps the short tick
        long next = looper.getNextScheduledTaskTime().toMillis();
        long wait = next == 0 ? IDLE_POLL_MS : Math.max(1, Math.min(IDLE_POLL_MS, next - android.os.SystemClock.uptimeMillis()));
        looper.poll(NativeLooper.forThread() != 0 ? Math.min(wait, 8) : wait);
        if (NativeLooper.forThread() != 0) NativeLooper.pollOnce(0);
        ShadowSystemClock.advanceBy(Duration.ofNanos(Math.max(0, System.nanoTime() - org.robolectric.shadows.ShadowSystem.nanoTime())));
        looper.idle();
    }
}
