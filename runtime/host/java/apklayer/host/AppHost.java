package apklayer.host;

import static java.lang.Math.max;
import static apklayer.host.ActivityTask.setVisible;
import static apklayer.host.ActivityTask.stack;
import static java.lang.Math.min;

import android.app.Activity;
import android.app.Application;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Display;
import android.view.MotionEvent;
import android.view.View;
import androidx.test.platform.app.InstrumentationRegistry;
import java.io.IOException;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayList;
import java.util.List;
import java.util.TreeMap;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.internal.AndroidSandbox;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowChoreographer;
import org.robolectric.shadows.ShadowPausedLooper;
import org.robolectric.shadows.ShadowSystemClock;

/**
 * Runs an APK inside the sandbox (PLAN archive P1.5). Setup follows Robolectric's simulator
 * {@code AppLoader}; the main loop follows {@code Simulator.start()/loop()} (4.17), with
 * apklayer's host window instead of Swing. Activities started by the app are launched the way
 * the simulator launches its first one ({@code Robolectric.setupActivity}), on a back stack.
 *
 * <p>Debug/verification properties: {@code apklayer.script} ("ms:tap:x,y+ms:back+..."),
 * {@code apklayer.runms} (exit after). {@code apklayer.data} + {@code apklayer.package}:
 * persistent app data root for that package.
 */
public final class AppHost implements Runnable {

    private final AndroidSandbox sandbox;
    private final Path apk;
    private final Path describe;
    private Handler main;
    private boolean windowActive = true, stoppedByMinimize; // lifecycle driven by the window state
    private final ActivityTask task = new ActivityTask(() -> windowActive, o -> preOrient(o));
    private int logicalDpi; // 0: 160 x scale
    private int logicalW, logicalH, logicalScale = 100; // current window size in dp and scale %
    private int outputPxW, outputPxH;                    // the shell's output (screen) in pixels, 0: unknown
    private int imeShown;                                // the host keyboard's height the app was last told (px)
    private boolean mobile;                              // the shell's mobile window style (a phone: its turns are rotations)
    private int lastOrientation = -2;                    // top activity's requested orientation last applied
    private int forcedFrom;                              // the window's shape before a forced orientation (1 landscape, 2 portrait, 0: not forced)
    private boolean turnRequested;                       // that request turns the window: its configure is a rotation (hostResize)
    private final HostTextBridge text = new HostTextBridge();
    private ShellClient shell;
    private HostInput input;
    private ScriptRunner scriptRunner;

    /** @param describe if non-null, write the app's metadata there instead of running it */
    public AppHost(AndroidSandbox sandbox, Path apk, Path describe) {
        this.sandbox = sandbox;
        this.apk = apk;
        this.describe = describe;
    }

    @Override
    public void run() {
        Thread.currentThread().setContextClassLoader(AppClassLoader.app != null ? AppClassLoader.app : sandbox.getRobolectricClassLoader());  // the app's own loader, as on Android
        StartTrace.mark("apphost run");
        AppEnvironment.setUpApplication(sandbox, apk, describe != null);
        StartTrace.mark("application set up");
        // apklayer patch: Android prepares the UI thread's native Looper before
        // native activity initialization; the paused Java queue alone does not.
        if (describe == null && NativeLooper.prepareForThread() == 0)
            throw new IllegalStateException("Cannot prepare the main native looper");
        // ActivityThread's launch transaction is queued right behind bindApplication, before Application.onCreate posts anything: its message first,
        // filled in once the window is set up (beforeFirstLaunch runs ahead of it, as bindApplication's configuration does)
        if (describe == null) {
            synchronized (AppHost.class) { firstLaunchQueued = true; }
            new Handler(Looper.getMainLooper()).post(AppHost::firstLaunchMessage);
        }
        if (describe == null) AppEnvironment.nameProcessEarly();  // before the app's code, as Android's setArgV0
        HostProviders.installEarly();  // Android's security providers before the app's code (its onCreate may take a default trust manager)
        ShellClient earlyShell = describe == null ? startBesideOnCreate() : null;
        Application app = RuntimeEnvironment.getApplication(); // created here (lazy), on persistent dirs
        if (describe != null) {
            AppMetadata.describe(app, describe);
            return;
        }
        StartTrace.mark("application created (onCreate done)");
        HostRendererPreload.start(app.getApplicationInfo());  // the GPU driver loads beside the rest of the start (when that could not start earlier)
        AppEnvironment.startRuntime(app);
        StartTrace.mark("runtime started");
        HubClient.attach(app);
        StartTrace.mark("hub attached");

        Display display = app.getSystemService(DisplayManager.class).getDisplay(Display.DEFAULT_DISPLAY);
        int width = display.getWidth(), height = display.getHeight();
        float density = HostConfiguration.global().getDisplayMetrics().density;
        logicalW = Math.round(width / density);
        logicalH = Math.round(height / density);
        logicalScale = Math.round(density * 100);
        main = new Handler(Looper.getMainLooper());
        HostInputDevices.install(width, height);  // the device injected events come from (Unity looks it up)
        input = new HostInput(main, InstrumentationRegistry.getInstrumentation().getUiAutomation(), new HostInput.WindowEvents() {
            @Override
            public void configure(int w, int h, int scalePct, int dpi, int navPx, int outputW, int outputH, int imePx, boolean mobileStyle) {
                outputPxW = outputW;
                outputPxH = outputH;
                mobile = HostImeWindow.phone = mobileStyle;
                hostResize(w, h, scalePct, dpi, navPx);
                // the host's on-screen keyboard (the phones' Maliit): the IME's insets, apart from the bar; softInputMode does the rest
                if (imePx != imeShown) System.out.println("[apklayer] host keyboard " + (imeShown = imePx) + " px");
                org.robolectric.shadows.NavigationBarInset.setIme(Math.max(imePx, HostImeWindow.height()));
            }

            @Override
            public void state(int flags) {
                hostState(flags);
            }
        });
        input.textCommit = s -> { // characters without an Android keycode go to the focused field as IME text (Chromium takes no ACTION_MULTIPLE)
            if (HostWindows.focusedEditor() == null) return false;
            text.ime(0, 0, s, "");
            return true;
        };
        scriptRunner = new ScriptRunner(input, java.util.Map.of(
                "clipin", text::clipboardIn, // the system selection changed
                "clipcopy", text::clipboardCopy, // the app copies text itself
                "ime", arg -> { // ime:<commit>|<preedit>: as the compositor's input method would
                    String[] parts = arg.split("\\|", -1);
                    text.ime(0, 0, parts[0], parts.length > 1 ? parts[1] : "");
                },
                "view", u -> RuntimeEnvironment.getApplication().startActivity( // view:<uri>: as if the app fired ACTION_VIEW
                        new Intent(Intent.ACTION_VIEW, android.net.Uri.parse(u)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)),
                "pick", a -> stack.peek().get().startActivityForResult( // pick:<ACTION_*>: as if the app opened a document picker
                        new Intent(a).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), 7),
                "click", c -> { // click:<x>,<y>: a pointer press + release through the shell's event path
                    String[] p = c.split(",");
                    input.onHostEvent(new int[] {0, Integer.parseInt(p[0]), Integer.parseInt(p[1])});
                    input.onHostEvent(new int[] {1, Integer.parseInt(p[0]), Integer.parseInt(p[1])});
                },
                // uchar:<code point>: a key press the shell sends without an Android keycode (a non-US character)
                "uchar", c -> input.onHostEvent(new int[] {12, 0, 0, Integer.parseInt(c), 0}),
                "notify", t -> { // notify:<title>[,<id>[,<importance>[,ongoing]]]: as if the app posted a notification
                    String[] p = t.split(",");
                    int id = p.length > 1 ? Integer.parseInt(p[1]) : 1, importance = p.length > 2 ? Integer.parseInt(p[2]) : android.app.NotificationManager.IMPORTANCE_DEFAULT;
                    android.app.Application ctx = RuntimeEnvironment.getApplication();
                    android.app.NotificationManager nm = ctx.getSystemService(android.app.NotificationManager.class);
                    nm.createNotificationChannel(new android.app.NotificationChannel("ch" + importance, "test " + importance, importance));
                    android.app.Notification.Builder nb = new android.app.Notification.Builder(ctx, "ch" + importance)
                            .setSmallIcon(android.R.drawable.ic_dialog_info).setContentTitle(p[0]).setContentText("from apklayer");
                    if (p.length > 3) nb.setOngoing(true);
                    nm.notify(id, nb.build());
                },
                "orient", o -> { // orient:<ActivityInfo.SCREEN_ORIENTATION_* value>
                    Activity top = stack.peek().get();
                    top.setRequestedOrientation(Integer.parseInt(o));
                }));

        ShellClient shell = earlyShell != null ? earlyShell : ShellClient.connect(app.getPackageName());
        if (shell == null) {
            System.out.println("[apklayer] no apklayer-shell: headless");
        } else if (earlyShell == null) {
            try {
                shell.createWindow(width, height, AppMetadata.label(app));
            } catch (java.io.IOException e) {
                throw new RuntimeException(e);
            }
        }
        if (shell != null) {
            // The shell answers the window with its logical size and the output scale (HiDPI):
            // apply it before the first activity so the app starts at its final density.
            long deadline = System.nanoTime() + 1_500_000_000L;
            boolean configured = false;
            while (!configured && System.nanoTime() < deadline) {
                int[] ev = shell.poll();
                if (ev == null) {
                    try {
                        LoopWake.awaitWake(deadline - System.nanoTime());  // the shell reader wakes it for each message
                    } catch (InterruptedException e) {
                        break;
                    }
                } else if (ev[0] == 18) {  // a gamepad that was there before the app connected
                    input.onHostEvent(ev);
                } else if (ev[0] == 14) {
                    outputPxW = ev.length > 7 ? ev[6] : 0;
                    outputPxH = ev.length > 7 ? ev[7] : 0;
                    mobile = ev.length > 9 && ev[9] != 0;
                    hostResize(ev[1], ev[2], ev[3], ev.length > 5 ? ev[4] : 0, ev.length > 5 ? ev[5] : 0);
                    width = display.getWidth();
                    height = display.getHeight();
                    configured = true;
                }
            }
            HostConfiguration.setRefreshRate(shell.refreshMhz());
        }
        StartTrace.mark("window configured by the shell");
        this.shell = shell;
        if (shell != null) HostFrames.attach(shell);  // the main Choreographer's frames from now on follow the compositor's
        input.gamepad.shell = shell;
        HostMouse.shell = shell;
        if (shell != null) org.robolectric.shadows.NavigationBarInset.onVisibility(shell::sendNavigationBar);  // immersive mode: the shell hides its bar
        if (shell != null) org.robolectric.shadows.NavigationBarInset.onFullscreen(on -> fullscreen(shell, on));
        if (shell != null) org.robolectric.shadows.NavigationBarInset.onSystemUiVisibility(AppHost::layoutNow);  // the shell makes the window fullscreen
        if (shell != null && HostConfiguration.night() != null) shell.sendDecorDark(HostConfiguration.night());
        text.shell = shell;
        text.clipboard.shell = shell;
        text.primary.shell = shell;
        text.followShowRequests();
        if (shell != null) HostDrag.toDesktop = text.clipboard::dragOut;
        app.getSystemService(android.content.ClipboardManager.class).addPrimaryClipChangedListener(text::onAppClipboardChanged);
        HostKeyStore.install();
        HostDrag.install();
        AppEnvironment.installSystemPackage(app);
        // the manifest providers were created before Application.onCreate (ShadowHostInstrumentation)
        if (System.getProperty("apklayer.webviewprovider") != null) { // Android's RuntimeInit installs a handler that logs and kills the process; Chromium's JniAndroid calls it
            Thread.setDefaultUncaughtExceptionHandler((thread, failure) -> { System.out.println("FATAL EXCEPTION: " + thread.getName()); failure.printStackTrace(System.out); System.out.flush(); Runtime.getRuntime().halt(10); });
        }
        if (System.getProperty("apklayer.webviewprovider") != null) org.robolectric.Shadows.shadowOf(app.getPackageManager()).setSystemFeature(android.content.pm.PackageManager.FEATURE_WEBVIEW, true);
        StartTrace.mark("system package installed");
        // this launch's own intent file (`apklayer run --intent`, PLAN archive P6) or what another app started it with through the hub; with both, the file's
        // came first (the hub queued its one while this process started: `apklayer run` again, HubActivities.relaunch) and the hub's follows it
        Intent own = HostApps.incoming(), hub = HubActivityClient.incoming(), incoming = own != null ? own : hub;
        if (own != null && hub != null) HubActivityClient.deliver(hub, HubActivityClient.takeReceiver());  // kept until the first activity is up (setStarter)
        // a message, as Android's launch transaction is: an app whose Application.onCreate posted its own Looper.loop() (a crash guard: SimpleX) runs it from there
        final Intent first = incoming;
        final int moveX = width, moveY = height;
        Runnable launch = () -> {
            if (HostInstrumentation.enabled()) HostInstrumentation.start(app);  // am instrument: the runner instead of the launcher activity
            else task.launchFirst(first != null ? first : AppMetadata.launcherIntent(app), first != null);
            HubActivityClient.setStarter(task::startForHub);
            // Like Simulator.postMotionEvent: an off-screen move so the first frame is drawn.
            input.inject(MotionEvent.obtain(0, SystemClock.uptimeMillis(), MotionEvent.ACTION_MOVE, moveX, moveY, 0));
            input.motion.flush();  // now, not at the next frame
            launched = true;
        };
        synchronized (AppHost.class) {
            if (firstLaunchRan) new Handler(Looper.getMainLooper()).post(launch);  // something ran the looper before the window was ready
            else firstLaunch = launch;
        }
        loop(shell);
    }

    /**
     * Before Application.onCreate, as a device has them by then (bindApplication's configuration; HWUI starts its RenderThread at the first
     * activity): the shell's window is asked for, so its configure is usually there when onCreate returns, and HWUI loads the GPU driver while the
     * app's code runs. Null without the launch's package or a shell: run() does both after onCreate as before.
     */
    private ShellClient startBesideOnCreate() {
        // the Application (and Robolectric's bound ApplicationInfo with it) is created lazily by onCreate: the launch names the package, the APK its
        // target SDK; apps from API 14 on are hardware accelerated unless their manifest says otherwise (then the preload is spent for nothing)
        String pkg = System.getProperty("apklayer.package");
        if (pkg == null || apk == null) return null;
        int target = ApkSdk.target(apk.toFile());
        if (target >= 14) {
            android.content.pm.ApplicationInfo info = new android.content.pm.ApplicationInfo();
            info.flags = android.content.pm.ApplicationInfo.FLAG_HARDWARE_ACCELERATED;
            HostRendererPreload.start(info);
        }
        ShellClient shell = ShellClient.connect(pkg);
        if (shell == null) return null;
        try {
            shell.createWindow(0, 0, null);
        } catch (IOException e) {
            throw new RuntimeException(e);
        }
        StartTrace.mark("window asked for (before onCreate)");
        return shell;
    }

    /** Simulator.loop(), plus host input, navigation and the verification hooks. */
    private void loop(ShellClient shell) {
        looper = Shadow.extract(Looper.myLooper());
        loopShell = shell;

        // a window process of another android:process (it gets the launch's options through the hub) runs only its own steps: -Dapklayer.script.<suffix>
        String process = HostProcessName.windowProcess();
        for (String step : System.getProperty(process == null ? "apklayer.script" : "apklayer.script." + process.substring(process.indexOf(':') + 1), "").split("[+;]")) {
            if (step.isEmpty()) continue;
            String[] kv = step.split(":", 2);
            long ms = Long.parseLong(kv[0]);
            // allow multiple steps at the same time, separated by ','
            script.merge(ms, kv[1], (a, b) -> a + ";" + b);
        }
        // runms holds in headless mode too, on the sandbox clock step() advances (Simulator's advanceTo + idleFor); with a window real time drives it
        pausedMode = shell == null;
        runMs = Long.getLong("apklayer.runms", pausedMode ? 3000 : Long.MAX_VALUE);
        perfAt = System.nanoTime();
        perfUptime = SystemClock.uptimeMillis();
        loopStart = pausedMode ? SystemClock.uptimeMillis() : System.nanoTime() / 1_000_000;
        running = this;
        looper.idle();  // the first launch
        while (step(false)) {}
        end();
    }

    private static Runnable firstLaunch;
    private static boolean firstLaunchQueued, firstLaunchRan;
    private static final List<Runnable> beforeFirstLaunch = new ArrayList<>();

    /** Main-thread work that must come before the first launch (the hub's configuration: bindApplication's); otherwise (after it, a component host) a message. */
    static void beforeFirstLaunch(Runnable work) {
        synchronized (AppHost.class) { if (firstLaunchQueued && !firstLaunchRan) { beforeFirstLaunch.add(work); return; } }
        new Handler(Looper.getMainLooper()).post(work);
    }

    private static void firstLaunchMessage() {
        List<Runnable> before;
        Runnable launch;
        synchronized (AppHost.class) { firstLaunchRan = true; before = new ArrayList<>(beforeFirstLaunch); beforeFirstLaunch.clear(); launch = firstLaunch; firstLaunch = null; }
        for (Runnable work : before) work.run();
        if (launch != null) launch.run();
    }

    private ShadowPausedLooper looper;
    private ShellClient loopShell;
    private final TreeMap<Long, String> script = new TreeMap<>();
    private boolean pausedMode, launched;
    private long runMs, loopStart;
    private static AppHost running;

    /** Another activity start reached this running app: its window comes forward, as Android brings the task (it stayed behind the caller's). */
    static void raise() { AppHost host = running; if (host != null && host.loopShell != null) host.loopShell.sendActivate(); }

    /** The window process's input path (`apklayer ui`, HostUiAutomation); null before the app's window is set up. */
    static HostInput input() { AppHost host = running; return host == null ? null : host.input; }

    /** An app's own Looper.loop() on the main thread waits here for its next message (ShadowHostMessageQueue.nativePollOnce): the run loop goes on inside it.
     * False before the run loop started (the caller waits as usual). The app's loop is never left (a crash guard calls it again), so the run ends here. */
    static boolean stepInAppLoop() {
        AppHost host = running;
        if (host == null) return false;
        if (!host.step(true)) { host.end(); System.exit(0); }
        return true;
    }

    /** One pass of the run loop; false when the app ends. inAppLoop: the app's own Looper.loop() dispatches the messages, this pass only waits for them. */
    private boolean step(boolean inAppLoop) {
        ShellClient shell = loopShell;
        if (launched && stack.isEmpty() && !HostInstrumentation.active && System.nanoTime() / 1_000_000 >= task.graceUntilMs && HubActivityClient.end()) return false;
        long now = System.nanoTime();
        long elapsed = (pausedMode ? SystemClock.uptimeMillis() : System.nanoTime() / 1_000_000) - loopStart;
        // exit when the run time is up (or the window closed) and every scheduled script step has fired
        if (script.isEmpty() && (elapsed >= runMs || (shell != null && shell.closed()))) {
            System.out.println("[apklayer] ending: " + (elapsed >= runMs ? "run time " + runMs + " ms is up" : "window closed"));
            return false;
        }

        boolean took = false;  // this pass took something from the host: its follow-ups run before a sleep
        if (shell != null) HostConfiguration.setRefreshRate(shell.refreshMhz());
        for (int[] ev; shell != null && (ev = shell.poll()) != null; took = true) input.onHostEvent(ev);
        for (Object[] ime; shell != null && (ime = shell.pollIme()) != null; took = true) text.ime((int) ime[0], (int) ime[1], (String) ime[2], (String) ime[3]);
        for (String tag; shell != null && (tag = shell.pollLayout()) != null; took = true) HostInputMethods.layout(tag);
        for (String clip; shell != null && (clip = shell.pollClipboard()) != null; took = true) text.clipboardIn(clip);
        for (ShellClient.ClipRich rich; shell != null && (rich = shell.pollClipboardRich()) != null; took = true) text.clipboard.in(rich);
        for (ShellClient.Paste p; shell != null && (p = shell.pollPaste()) != null; took = true) text.primary.paste(text, p.x(), p.y(), p.text());
        for (ShellClient.Hover h; shell != null && (h = shell.pollHover()) != null; took = true) HostDrop.hover(h);  // before the drop, as sent
        for (ShellClient.Drop d; shell != null && (d = shell.pollDrop()) != null; took = true) HostDrop.drop(text.clipboard.read(d.clip(), true), d.x(), d.y());
        for (; !script.isEmpty() && script.firstKey() <= elapsed; took = true) scriptRunner.runStep(script.pollFirstEntry().getValue());

        long nextTask = looper.getNextScheduledTaskTime().toMillis();
        long nextVsync = ShadowChoreographer.getNextVsyncTime();
        long timeout = nextTask == 0 || nextVsync == 0 ? max(nextTask, nextVsync) : min(nextTask, nextVsync);
        if (pausedMode) {
            // PAUSED looper mode: the clock steps to the next deadline (scripted ms are scheduler time, a "6 s" run takes well under a second)
            if (timeout != 0) {
                ShadowSystemClock.advanceBy(Duration.ofMillis(max(1, timeout - SystemClock.uptimeMillis())));
            } else {
                ShadowSystemClock.advanceBy(Duration.ofMillis(8));
            }
            if (!inAppLoop) looper.idle();
        } else {
            // Shell mode: a live window; real time drives everything. The loop sleeps to the next deadline; host input and the other sources wake it
            LoopWake.sleep(took ? 0 : deadline(nextTask, ShadowChoreographer.getNextVsyncTimeNanos()), inAppLoop);
            long clockNow = System.nanoTime();
            if (Boolean.getBoolean("apklayer.perf") && clockNow - perfAt > 2_000_000_000L) { // app clock against wall time, and the loop's pace
                System.out.println("[apklayer] clock: app " + (SystemClock.uptimeMillis() - perfUptime) + " ms, wall " + (clockNow - perfAt) / 1_000_000 + " ms, loops " + perfLoops
                        + ", " + HostFrames.perfLine() + ", switches " + HostPerf.switches()
                        + ", identifiers " + LoopWake.identifiers + " (" + LoopWake.identifierWaits + " waits), input moves " + HostMotionBatch.moves
                        + " dispatched " + HostMotionBatch.dispatches);
                LoopWake.identifiers = LoopWake.identifierWaits = HostMotionBatch.moves = HostMotionBatch.dispatches = 0;
                perfAt = clockNow; perfUptime = SystemClock.uptimeMillis(); perfLoops = 0;
            }
            perfLoops++;
            if (!inAppLoop) looper.idle();
        }
        if (TRACE_ROOTS && now - lastRootTrace > 1_000_000_000L) { lastRootTrace = now; HostWindows.traceRoots(); }
        task.followNavigation();
        if (stack.isEmpty()) return true;  // the grace period after a launcher activity finished itself
        followOrientation();
        text.followTextInput();
        task.deliverCrossAppResults();
        if (task.navigationWaits()) LoopWake.wake();
        return true;
    }

    /** When the run loop has something of its own to do next (CLOCK_MONOTONIC ns): the main looper's next message (ms) and frame (ns), 0: none. */
    private long deadline(long nextTaskMs, long vsyncNanos) {
        long now = System.nanoTime(), soon = now + 1_000_000L;  // due already, or behind a barrier that waits for its frame
        long next = Math.min(nextTaskMs == 0 ? Long.MAX_VALUE : nextTaskMs * 1_000_000L, vsyncNanos == 0 ? Long.MAX_VALUE : vsyncNanos);
        next = Math.max(next, soon);
        if (!script.isEmpty()) next = Math.min(next, Math.max(soon, (loopStart + script.firstKey()) * 1_000_000L));
        else if (runMs != Long.MAX_VALUE) next = Math.min(next, Math.max(soon, (loopStart + runMs) * 1_000_000L));
        if (stack.isEmpty() && task.graceUntilMs * 1_000_000L > now) next = Math.min(next, task.graceUntilMs * 1_000_000L);
        return next;
    }

    private void end() {
        running = null;
        System.out.println("[apklayer] exit: depth=" + stack.size());
        NativeLoader.endWithoutNativeDestructors();
        if (Boolean.getBoolean("apklayer.threads")) { // -Dapklayer.threads=true: what every thread is doing at the end (stalls)
            Thread.getAllStackTraces().forEach((t, st) -> {
                if (st.length == 0 || t.isDaemon() && !t.getName().contains("Main") && !t.getName().contains("Render")) return;
                System.out.println("[apklayer] thread " + t.getName() + " " + t.getState());
                for (int i = 0; i < Math.min(st.length, 14); i++) System.out.println("[apklayer]     at " + st[i]);
            });
        }
    }

    private long perfAt = System.nanoTime(), perfUptime;
    private int perfLoops;

    private static final boolean TRACE_ROOTS = Boolean.getBoolean("apklayer.traceroots");
    private long lastRootTrace;

    /**
     * PLAN archive P2.3: a portrait/landscape request from the top activity (manifest screenOrientation or
     * setRequestedOrientation) reshapes the window. Other values keep the current shape.
     */
    /** The first activity's manifest orientation turns the window (size and configuration) before its onCreate; followOrientation then finds nothing to turn. */
    private void preOrient(int req) {
        if (logicalW == 0 || !stack.isEmpty()) return;
        boolean turn = ((req == 0 || req == 6 || req == 11) && logicalW < logicalH) || ((req == 1 || req == 7 || req == 12) && logicalW > logicalH);
        if (!turn) return;
        System.out.println("[apklayer] orientation " + (logicalW < logicalH ? "landscape" : "portrait") + " before onCreate");
        hostResize(logicalH, logicalW, logicalScale, logicalDpi, 0);
    }

    private void followOrientation() {
        if (stack.isEmpty() || logicalW == 0) return;
        int req = stack.peek().get().getRequestedOrientation();
        if (req == lastOrientation) return;
        lastOrientation = req;
        boolean landscape = req == 0 || req == 6 || req == 11, portrait = req == 1 || req == 7 || req == 12;
        // Leaving a forced shape (YouTube's fullscreen exit asks UNSPECIFIED/USER/SENSOR...): the window goes back to the shape it had before
        // the force, then the shape lock ends (0 x 0).
        boolean back = !landscape && !portrait && forcedFrom != 0;
        if (landscape || portrait) { if (forcedFrom == 0) forcedFrom = logicalW > logicalH ? 1 : 2; }
        else if (back) { landscape = forcedFrom == 1; portrait = forcedFrom == 2; forcedFrom = 0; }
        boolean turn = (landscape && logicalW < logicalH) || (portrait && logicalW > logicalH);
        turnRequested = turn;
        if (turn) System.out.println("[apklayer] orientation " + (landscape ? "landscape" : "portrait") + (back ? " restored" : " requested"));
        // the shell keeps a fixed orientation's shape through drag resizes too (0 x 0: none), turns the window when it has the other shape and
        // answers with a configure
        int longer = Math.max(logicalW, logicalH), shorter = Math.min(logicalW, logicalH);
        if (shell != null) {
            shell.sendWindowSize(landscape ? longer : portrait ? shorter : 0, landscape ? shorter : portrait ? longer : 0);
            if (back) shell.sendWindowSize(0, 0);
        } else if (turn) hostResize(logicalH, logicalW, logicalScale, logicalDpi, 0);
    }


    /** A host settings change (HostConfiguration.update, on the main thread) in the running app: its activities, and the shell's title bar. */
    static void configurationChanged(int changes) {
        AppHost host = running;
        if (host == null) return;  // before the first launch: the activities start with it
        if (host.shell != null && HostConfiguration.night() != null) host.shell.sendDecorDark(HostConfiguration.night());
        if (host.shell != null && HostConfiguration.car() != host.lastCar && host.rawDpi != 0) host.hostResize(host.logicalW, host.logicalH, host.rawScale, host.rawDpi, host.rawNav);  // car mode: the density bump
        host.lastCar = HostConfiguration.car();
        if (host.shell != null) host.shell.sendWindowMode(HostConfiguration.windowMode(), HostConfiguration.navbar());  // live: the shell restyles the window (bridge/shell/mobile.c)
        host.dispatchConfiguration(changes);
    }

    /** The application's new configuration to the activities: those that do not handle the changes themselves are recreated (HostConfiguration.dispatch). */
    private void dispatchConfiguration(int changes) {
        HostConfiguration.dispatch(new ArrayList<>(stack), this::asleep, changes, this::relaunched);
        if (changes != 0) ResizeRelaunch.forget();
    }

    private boolean asleep(Activity a) {
        ActivityController<? extends Activity> top = stack.peek();
        return task.stopped.contains(a) || (stoppedByMinimize && top != null && a == top.get());
    }

    /** A configuration change (settings, rotation, a settled resize) replaced old with the controller's activity. */
    private void relaunched(ActivityController<? extends Activity> c, Activity old) {
        c.get().setRequestedOrientation(old.getRequestedOrientation());  // kept across a relaunch, as Android's ActivityRecord keeps it
        task.recreated(old, c.get());
        setVisible(c.visible(), true);  // ActivityController's recreation leaves the new window unattached
        HostWindows.focus(c, c == stack.peek() && windowActive);  // Robolectric's recreation focuses it: only the top window has focus
    }

    /** Activity.recreate() from the app (NewPipe's onResume): the configuration-change relaunch with every change unhandled; Robolectric's own leaves the new window unattached and NPEs in windowFocusChanged. */
    static void recreate(Activity a) {
        AppHost host = running;
        if (host == null || a.isDestroyed()) return;
        for (ActivityController<? extends Activity> c : stack) {
            if (c.get() != a) continue;
            ActivityController<? extends Activity> top = stack.peek();
            if (host.task.stopped.contains(a)) return;  // a stopped activity is relaunched at its restart: not modelled
            android.content.res.Resources res = HostConfiguration.global();
            c.configurationChange(new android.content.res.Configuration(res.getConfiguration()), res.getDisplayMetrics(), ~android.content.pm.ActivityInfo.CONFIG_WINDOW_CONFIGURATION);
            c.get().setRequestedOrientation(a.getRequestedOrientation());
            host.task.recreated(a, c.get());
            setVisible(c.visible(), true);
            HostWindows.focus(c, c == top && host.windowActive);
            System.out.println("[apklayer] Activity.recreate(): " + a.getClass().getName());
            return;
        }
        // asked while the activity is still launching (onResume runs before ActivityTask pushes it): ActivityThread runs it after the resume
        new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(() -> recreate(a), 50);
    }

    /**
     * Window state from the shell (PLAN archive P2.9), as in Android's freeform multi-window: an inactive window stays resumed and only
     * loses window focus and top-resumed (SDL and game loops pause on onPause); a minimized one is stopped, restored it restarts.
     */
    private void hostState(int flags) {
        boolean active = (flags & 1) != 0, minimized = (flags & 2) != 0;
        windowActive = active && !minimized;
        ActivityController<? extends Activity> top = stack.peek();
        if (top == null) return;
        System.out.println("[apklayer] window state active=" + active + " minimized=" + minimized);
        if (minimized && !stoppedByMinimize) {
            setVisible(top.pause().stop(), false);
            stoppedByMinimize = true;
            System.out.println("[apklayer] lifecycle: stopped (minimized)");
        } else if (!minimized && stoppedByMinimize) {
            task.restart(top);
            stoppedByMinimize = false;
            System.out.println("[apklayer] lifecycle: resumed");
        }
        HostWindows.focus(top, windowActive);
    }

    /** The dp size whose pixels (Robolectric truncates dp x density / 160) come nearest to px at this density. */
    private static int dp(int px, int dpi) {
        int dp = Math.max(1, Math.round(px * 160f / dpi)), best = dp;
        for (int c = dp - 1; c <= dp + 1; c++)
            if (c >= 1 && Math.abs((int) (c * (dpi / 160f)) - px) < Math.abs((int) (best * (dpi / 160f)) - px)) best = c;
        return best;
    }

    /**
     * Resize / DPI (PLAN archive P2): logical size and output scale -> sandbox qualifiers. The density is the shell's (a handheld's physical density
     * bucket, bridge/shell/mobile.c) or, on a desktop (dpi 0), 160 x scale; the size in dp is the window's pixels at that density, so the
     * screen capture comes out at the pixel size w x scale and the shell client rebuffers the window to match (ShellClient.present).
     * navPx: the shell's navigation bar over the window's bottom (mobile style), the display's navigation bar inset.
     */
    /** The app's render scale (`apklayer settings` render-scale, 30..200 percent for every filter; cli/run.cpp puts it in the launch's environment): the app's display is that
     *  share of the window's pixels with the density scaled alike (the dp size and layout stay); the shell shows it over the whole window. */
    private static int renderScalePct = 0;  // read at the first resize of a launch: a spare JVM is up before the launch that carries the setting

    private static int renderScale() {
        if (renderScalePct != 0) return renderScalePct;
        return renderScalePct = readRenderScale();
    }

    private static int readRenderScale() {
        try {
            String p = System.getProperty("apklayer.renderscale");  // the launch's own option (a spare's environment is older than the launch)
            int v = Integer.parseInt(p != null ? p : System.getenv("APKLAYER_RENDER_SCALE"));
            return v > 200 || v <= 0 ? 100 : Math.max(v, 30);  // 30: the minimum for every filter (cli/run.cpp)
        } catch (RuntimeException e) {
            return 100;
        }
    }

    private static int scaled(int value) {
        int r = renderScale();
        return r == 100 ? value : (int) (((long) value * r + 50) / 100);
    }

    /**
     * The app hid (on) or showed the status bar: the shell makes the window fullscreen. On Android the window is already as large as the
     * hidden bars leave it when the call returns, and an app reads decorView.getHeight() right after it (NewPipe's player stayed as high as
     * the old window), so a hide waits briefly for the compositor's configure and lays out at that size before returning.
     */
    /** View.setSystemUiVisibility (patch 0032): the layout it asked for runs now, so a hide reaches fullscreen() before the app's next call. */
    private static void layoutNow(View v) {
        android.view.ViewRootImpl root = v.getViewRootImpl();
        if (root == null || Looper.myLooper() != Looper.getMainLooper()) return;
        try {
            if (!(boolean) org.robolectric.util.ReflectionHelpers.getField(root, "mIsInTraversal")
                    && (boolean) org.robolectric.util.ReflectionHelpers.getField(root, "mTraversalScheduled"))
                org.robolectric.util.ReflectionHelpers.callInstanceMethod(android.view.ViewRootImpl.class, root, "doTraversal",
                        org.robolectric.util.ReflectionHelpers.ClassParameter.from(long.class, System.nanoTime()));
        } catch (Throwable e) { System.out.println("[apklayer] system ui layout failed: " + e); }
    }

    private void fullscreen(ShellClient shell, boolean on) {
        ResizeRelaunch.immersive(on);
        shell.sendFullscreen(on);
        if (!on || Looper.myLooper() != Looper.getMainLooper() || input == null) return;
        long deadline = System.nanoTime() + 300_000_000L;  // shortcut: bounded wait, a slow compositor falls back to the later resize
        while (System.nanoTime() < deadline) {
            int[] ev = shell.poll();
            if (ev == null) {
                try { LoopWake.awaitWake(deadline - System.nanoTime()); } catch (InterruptedException e) { return; }
                continue;
            }
            input.onHostEvent(ev);
            if (ev[0] != 14) continue;
            List<android.view.ViewRootImpl> roots = org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mRoots");
            for (android.view.ViewRootImpl root : new ArrayList<>(roots)) {
                try { if (!(boolean) org.robolectric.util.ReflectionHelpers.getField(root, "mIsInTraversal")) org.robolectric.util.ReflectionHelpers.callInstanceMethod(android.view.ViewRootImpl.class, root, "doTraversal", org.robolectric.util.ReflectionHelpers.ClassParameter.from(long.class, System.nanoTime())); }
                catch (Throwable e) { System.out.println("[apklayer] fullscreen layout failed: " + e); }
            }
            return;
        }
    }

    private boolean lastCar;
    private int rawScale, rawDpi, rawNav;  // hostResize's arguments as the shell sent them, for a car mode change

    private void hostResize(int w, int h, int scalePct, int dpi, int navPx) {
        rawScale = scalePct; rawDpi = dpi == 0 ? 160 * scalePct / 100 : dpi; rawNav = navPx;
        if (renderScale() != 100) {
            scalePct = Math.max(1, scaled(scalePct));
            // the frame budget of the display sink (bridge/hals/graphics/display.c, the same rule): at most 7680x4320 px
            int fitted = scalePct;
            while (fitted > 1 && (long) w * fitted / 100 * ((long) h * fitted / 100) > 7680L * 4320) fitted--;
            if (fitted != scalePct) System.out.println("[apklayer] render scale: " + scalePct + "% -> " + fitted + "% (at most 7680x4320 px)");
            if (dpi > 0) dpi = Math.max(1, (int) (((long) scaled(dpi) * fitted + scalePct / 2) / scalePct));  // the density follows the fitted scale
            scalePct = fitted;
            navPx = scaled(navPx);
        }
        if (dpi <= 0) dpi = 160 * scalePct / 100;
        if (HostConfiguration.car()) dpi = dpi * HostConfiguration.carDensityPct() / 100;  // larger touch targets while driving
        int pw = w * scalePct / 100, ph = h * scalePct / 100;
        int wdp = dp(pw, dpi), hdp = dp(ph, dpi);
        HostInputDevices.install(pw, ph);  // its motion ranges are the window's pixels
        // a rotation: the window turned as the app asked (setRequestedOrientation) or the phone turned (mobile style); other shape changes
        // (a drag, maximize) are resizes in place, with a relaunch after (ResizeRelaunch)
        boolean turned = (turnRequested || mobile) && !stack.isEmpty() && logicalW > 0 && (w > h) != (logicalW > logicalH);
        if (turned) turnRequested = false;
        logicalW = w;
        logicalH = h;
        logicalScale = scalePct;
        logicalDpi = dpi;
        System.out.println("[apklayer] configure " + w + "x" + h + " @" + scalePct + "% -> " + wdp
                + "x" + hdp + "dp @" + dpi + "dpi (" + pw + "x" + ph + " px), navigation bar " + navPx + " px");
        org.robolectric.shadows.NavigationBarInset.set(HostImeWindow.navBar = navPx);
        NativeWindowResize.resizing(new ArrayList<>(stack));
        // before the app sees the new shape: a Camera1 app opens or sets its display orientation from onConfigurationChanged or the view's size
        HostCameraShadows.windowShape(h > w);
        // the screen (WindowConfiguration max bounds: Display.getRealSize, WindowManager.getMaximumWindowMetrics, ViewConfiguration's drawing
        // cache limit) is the output, turned like the window as a phone's display turns with it; the window stays the app's bounds
        int outW = scaled(outputPxW), outH = scaled(outputPxH);  // the screen at the render scale too
        int longer = Math.max(Math.max(outW, outH), Math.max(pw, ph)), shorter = Math.max(Math.min(outW, outH), Math.min(pw, ph));
        HostConfiguration.setScreen(outputPxW > 0 && outputPxH > 0 ? (pw >= ph ? new android.graphics.Rect(0, 0, longer, shorter) : new android.graphics.Rect(0, 0, shorter, longer)) : null);
        String qualifiers = "w" + wdp + "dp-h" + hdp + "dp-" + dpi + "dpi";
        // as a rotation on Android: activities that do not handle orientation|screenSize relaunch, so they take their -land/-port layouts
        // (NewPipe's player goes fullscreen from its recreated VideoDetailFragment)
        if (turned) configurationChanged(HostConfiguration.turn(qualifiers));
        else {
            ResizeRelaunch.resizing(stack);
            HostConfiguration.resize(qualifiers, new ArrayList<>(stack));
            ResizeRelaunch.settle(stack, this::asleep, this::relaunched);
        }
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        for (View v : views) { // force a fresh frame at the new size
            v.requestLayout();
            v.invalidate();
        }
    }

}
