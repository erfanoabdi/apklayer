package apklayer.host;

import android.app.Activity;
import android.app.Application;
import android.content.ComponentCallbacks2;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.List;
import java.util.Set;

/**
 * onTrimMemory for the app, as ActivityThread.handleTrimMemory delivers it (no ActivityManager here to send it): the Application (and the callbacks
 * registered on it: WebView's AwContents, Chromium's MemoryPressureListener, Glide...), every live activity, the running services, then HWUI's caches
 * (WindowManagerGlobal.trimMemory). Levels as AppProfiler sends them: TRIM_MEMORY_UI_HIDDEN once the process's last started activity stops
 * (the window closed or minimized: a process that showed UI and now shows none); TRIM_MEMORY_BACKGROUND after it stayed hidden for
 * {@code apklayer.trimbackgroundms} (default 60 s; 0: never), as a cached process gets it under memory pressure, since a desktop's other programs
 * compete for the memory an idle app keeps: Chromium's moderate pressure (PartitionAlloc purge, V8 GC, its caches) answers only from that level on.
 * {@code -Dapklayer.trimlog=true}: each delivery is logged with the process's PSS before and after; {@code -Dapklayer.trimtest=<ms>}: both levels as if the
 * UI went away then (a check without a window manager).
 */
final class HostTrimMemory implements Application.ActivityLifecycleCallbacks {
    private static boolean installed;
    private final Application app;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final Set<Activity> live = Collections.newSetFromMap(new IdentityHashMap<>());
    private int started;
    private boolean hadUi;
    private final long backgroundMs = Long.getLong("apklayer.trimbackgroundms", 60_000);
    private final Runnable background = () -> deliver(ComponentCallbacks2.TRIM_MEMORY_BACKGROUND);
    private final Runnable hidden = () -> {
        if (started > 0 || !hadUi) return;
        hadUi = false;  // as ProcessProfileRecord.mPendingUiClean: once per time the UI went away
        deliver(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN);
        if (backgroundMs > 0) main.postDelayed(background, backgroundMs);
    };

    private HostTrimMemory(Application app) { this.app = app; }

    /** In every app process, before Application.onCreate (ShadowHostInstrumentation). */
    static void install(Application app) {
        if (installed || app == null) return;
        installed = true;
        HostTrimMemory trim = new HostTrimMemory(app);
        app.registerActivityLifecycleCallbacks(trim);
        long test = Long.getLong("apklayer.trimtest", 0);  // a check's shortcut: the levels as if the UI went away after that many ms
        if (test > 0) trim.main.postDelayed(() -> { trim.deliver(ComponentCallbacks2.TRIM_MEMORY_UI_HIDDEN); trim.main.postDelayed(trim.background, trim.backgroundMs); }, test);
    }

    @Override public void onActivityCreated(Activity a, Bundle state) { live.add(a); }
    @Override public void onActivityStarted(Activity a) {
        started++;
        hadUi = true;
        main.removeCallbacks(hidden);
        main.removeCallbacks(background);
    }
    @Override public void onActivityStopped(Activity a) {
        if (started > 0 && --started == 0) main.post(hidden);  // after the stop has finished, as the system's trim follows the state change
    }
    @Override public void onActivityDestroyed(Activity a) { live.remove(a); }
    @Override public void onActivityResumed(Activity a) {}
    @Override public void onActivityPaused(Activity a) {}
    @Override public void onActivitySaveInstanceState(Activity a, Bundle state) {}

    private void deliver(int level) {
        boolean log = Boolean.getBoolean("apklayer.trimlog");
        long before = log ? pssKb() : 0;
        List<ComponentCallbacks2> callbacks = new ArrayList<>();
        callbacks.add(app);  // Application.onTrimMemory dispatches to its registered callbacks
        for (Activity a : live) if (!a.isDestroyed()) callbacks.add(a);
        callbacks.addAll(Services.running());
        for (ComponentCallbacks2 c : callbacks) {
            try { c.onTrimMemory(level); } catch (RuntimeException failure) { System.out.println("[apklayer] onTrimMemory(" + level + ") of " + c.getClass().getName() + ": " + failure); }
        }
        try { android.view.WindowManagerGlobal.getInstance().trimMemory(level); } catch (RuntimeException | LinkageError failure) { System.out.println("[apklayer] HWUI trimMemory: " + failure); }
        if (!log) return;
        System.out.println("[apklayer] trim memory level=" + level + " callbacks=" + callbacks.size() + " pss_kb " + before + " -> " + pssKb());
        main.postDelayed(() -> System.out.println("[apklayer] trim memory level=" + level + " pss_kb 5 s later " + pssKb()), 5000);  // Chromium purges on its own threads
    }

    private static long pssKb() {
        try {
            for (String line : Files.readAllLines(Path.of("/proc/self/smaps_rollup")))
                if (line.startsWith("Pss:")) return Long.parseLong(line.replaceAll("[^0-9]", ""));
        } catch (Exception ignored) { /* no procfs */ }
        return -1;
    }
}
