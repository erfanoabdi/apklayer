package apklayer.host;

import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.content.pm.ResolveInfo;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import java.util.HashMap;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import org.robolectric.Robolectric;
import org.robolectric.android.controller.ServiceController;
import org.robolectric.annotation.internal.DoNotInstrument;

/**
 * Runs the app's own services in-process (PLAN archive P6 groundwork). The converter output routes the app's
 * {@code startService / startForegroundService / stopService / bindService / unbindService} calls here
 * (DenyInstrument): Robolectric's stock {@code bindService} only reports a preconfigured binder, so
 * apps that cast the binder in {@code onServiceConnected} (Termux, music players...) failed. Services
 * the app does not declare itself go to the framework unchanged.
 */
@DoNotInstrument
public final class Services {
    private static final class Running {
        ServiceController<? extends Service> controller;
        Service service;
        /** As ActiveServices' IntentBindRecord: onBind once per distinct intent (Intent.filterEquals), onUnbind when its last client goes, onRebind when that returned true. */
        final Map<Intent.FilterComparison, Filter> filters = new HashMap<>();
        boolean started;
        /** onDestroy runs: a stopSelf/stopService/unbind from inside it finds the service gone, as ActiveServices does (Endfield's
         * HGDownloadService.onDestroy calls stopSelf: each call destroyed it again until the stack overflowed, 2026-11-21) */
        boolean destroying;
        int lastStartId, startResult;
        IBinder traced;
        int connections;
    }

    private static final class Filter { IBinder binder; int clients; boolean rebind, received; }

    private static final Map<String, Running> RUNNING = new java.util.concurrent.ConcurrentHashMap<>();  // read off the main thread too (stopSelf, stopService)
    /** The created services (HostTrimMemory's onTrimMemory goes to each). */
    static java.util.List<Service> running() {
        java.util.List<Service> services = new java.util.ArrayList<>();
        for (Running r : RUNNING.values()) if (r.service != null) services.add(r.service);
        return services;
    }
    /** The services each connection is bound to (one ServiceConnection may be bound to several, as on Android). */
    private record Bound(String service, Intent.FilterComparison filter) {}
    private static final Map<ServiceConnection, java.util.List<Bound>> CONNECTIONS = new IdentityHashMap<>();  // guarded by itself
    private static final Map<ServiceConnection, Integer> PENDING = new IdentityHashMap<>();  // binds posted to the main thread, not yet run (guarded by CONNECTIONS)
    private static int startId;
    /** ServiceController.create (and destroy) idles the main looper: a bind queued behind the one that creates a service would run inside it and create the service again. */
    private static boolean creating;
    /** An onStartCommand runs (main thread). */
    private static boolean delivering;
    private static final java.util.ArrayDeque<Runnable> DEFERRED = new java.util.ArrayDeque<>();
    /**
     * Application.onCreate has returned (ShadowHostInstrumentation). Before that a start waits in BEFORE_APPLICATION, as Android creates services only
     * after bindApplication: created inline, ServiceController.create idles the main looper, a queued receiver's handleReceiver makes a second
     * Application under the first one's attachBaseContext (Play services' first start regenerates its module config there and starts services: its
     * GmsApplication constructor throws, the process dies, and device check-in with it).
     */
    private static volatile boolean applicationReady;
    private static final java.util.ArrayDeque<Runnable> BEFORE_APPLICATION = new java.util.ArrayDeque<>();  // guarded by itself (the lazy Application may be made off the main thread)

    private Services() {}

    /** Application.onCreate returned: the starts made before it are delivered on the main thread, each as its own message. */
    static void applicationCreated() {
        java.util.List<Runnable> held;
        synchronized (BEFORE_APPLICATION) {
            if (applicationReady) return;
            applicationReady = true;
            held = new java.util.ArrayList<>(BEFORE_APPLICATION);
            BEFORE_APPLICATION.clear();
        }
        for (Runnable start : held) new Handler(Looper.getMainLooper()).post(() -> later(start));
    }

    /** A posted start (main thread): after the Application, and after a service being created. */
    private static void later(Runnable start) {
        synchronized (BEFORE_APPLICATION) { if (!applicationReady) { BEFORE_APPLICATION.add(start); return; } }
        if (creating) DEFERRED.add(start); else start.run();
    }

    /** When a service was last started, bound, unbound or destroyed here: a process's use of itself (ComponentHost). */
    static volatile long touched = System.nanoTime();
    /** The process ends as unneeded: its services' ends no longer end it on their own (saveDueWork runs first). */
    private static boolean ending;

    /** HubTrim's bits for the services running here (any thread): a foreground service; started services, which keep an exempt app. */
    static int status(boolean exempt) {
        int status = creating ? HubTrim.NEEDED : 0;
        for (Running r : RUNNING.values()) {
            if (foreground(r)) status |= HubTrim.NEEDED | HubTrim.FOREGROUND;
            else if (r.started) status |= exempt ? HubTrim.NEEDED : HubTrim.STARTED;
        }
        return status;
    }

    private static boolean foreground(Running r) {
        org.robolectric.shadows.ShadowService shadow = org.robolectric.shadow.api.Shadow.extract(r.service);
        return shadow.getLastForegroundNotification() != null && !shadow.isForegroundStopped();
    }

    /** The running services, for the log. */
    static String describe() {
        StringBuilder all = new StringBuilder();
        RUNNING.forEach((name, r) -> all.append(' ').append(name.substring(name.lastIndexOf('.') + 1))
                .append(foreground(r) ? "[foreground]" : r.started ? "[started]" : "[bound " + r.connections + "]"));
        return all.length() == 0 ? " none" : all.toString();
    }

    /** As ActiveServices.stopInBackgroundLocked: the started services of a process nothing keeps are stopped (onDestroy), then it ends (main thread). */
    static void stopInBackground() {
        ending = true;
        for (Map.Entry<String, Running> one : RUNNING.entrySet()) {
            Running r = one.getValue();
            if (!r.started) continue;
            r.started = false;
            if (r.connections > 0) continue;
            System.out.println("[apklayer] stopping background service " + one.getKey());
            try { destroy(one.getKey(), r); }
            catch (RuntimeException failure) { System.out.println("[apklayer] its onDestroy failed: " + failure); }
        }
    }

    /** The app's service class named by the intent, or null if it is not one of ours. */
    private static ComponentName resolve(Context ctx, Intent intent) {
        ComponentName cn = intent.getComponent();
        if (cn == null) {
            ResolveInfo ri = ctx.getPackageManager().resolveService(intent, 0);
            if (ri == null || ri.serviceInfo == null) return null;
            cn = new ComponentName(ri.serviceInfo.packageName, ri.serviceInfo.name);
        }
        if (!cn.getPackageName().equals(ctx.getPackageName())) return null;
        if (HubServices.external(ctx, new Intent(intent).setComponent(cn))) return null;  // declared in another process (android:process): the hub hosts it there
        try {
            Class.forName(className(cn), false, Services.class.getClassLoader()).asSubclass(Service.class);
            return cn;
        } catch (ClassNotFoundException | ClassCastException e) {
            return null;
        }
    }

    private static String className(ComponentName cn) {
        String n = cn.getClassName();
        return n.startsWith(".") ? cn.getPackageName() + n : n;
    }

    @SuppressWarnings("unchecked")
    private static Running instance(ComponentName cn, Intent intent) throws ClassNotFoundException {
        String key = className(cn);
        Running r = RUNNING.get(key);
        if (r == null) {
            r = new Running();
            Class<? extends Service> cls = (Class<? extends Service>) Class.forName(key, true, Services.class.getClassLoader());
            if (Boolean.getBoolean("apklayer.logcat")) System.out.println("[apklayer] creating service " + cls.getName() + " on " + Thread.currentThread().getName());
            Service made;
            // creating covers the AppComponentFactory too: Play services' factory (GmsAppComponentFactory.instantiateService) logs each
            // instantiation with a startService of its own, which waits (DEFERRED) instead of instantiating again under it, endlessly
            boolean nested = creating;
            creating = true;
            try {
                try { made = AppFactory.service(cls, intent); } catch (ReflectiveOperationException e) { throw new IllegalStateException(e); }
                r.controller = made == null ? Robolectric.buildService(cls, intent) : ServiceController.of(made, intent);
                r.controller.create();
            } finally { creating = nested; }
            r.service = r.controller.get();
            RUNNING.put(key, r);
            System.out.println("[apklayer] service created: " + cls.getSimpleName());
        }
        return r;
    }

    /** A service in a process of its own (GeckoView children) dies with its last service, as Android kills that process: the next bind starts a fresh one (their static state forbids reuse). */
    private static void destroy(String key, Running r) {
        // ServiceController.destroy idles the main looper too: a bind queued meanwhile (the hub's next client) would bind this dying instance and the
        // process would exit under it; it waits (DEFERRED) and binds a fresh instance once this one is gone
        if (r.destroying) return;
        r.destroying = true;
        boolean nested = creating;
        creating = true;
        try { r.controller.destroy(); } finally { creating = nested; }
        RUNNING.remove(key);
        touched = System.nanoTime();
        if (!nested) for (Runnable next; (next = DEFERRED.poll()) != null; ) next.run();
        if (HUB_CALLS.get() == 0) exitIfIdle();  // inside a hub request the reply goes first: the hub asks again once it has it
    }

    /** Hub requests (start, stop) being served: a host never exits inside one, or the hub would get no reply. */
    static final java.util.concurrent.atomic.AtomicInteger HUB_CALLS = new java.util.concurrent.atomic.AtomicInteger();

    /** No service runs in this process and none is being created. */
    static boolean none() { return RUNNING.isEmpty() && !creating; }

    /**
     * A component host with no service left ends (main thread); not while a job it planned to run at once has yet to start (WorkManager schedules a
     * chain's next work before the last one's job finishes, and runs it in this process meanwhile): that job's end asks again, or the idle rule ends it.
     * In a process that schedules jobs the check is made EXIT_GRACE_MS later: work a service's last call enqueued (MediaProvider's volume scan)
     * schedules its job from another thread.
     */
    static void exitIfIdle() {
        if (!Boolean.getBoolean("apklayer.componenthost") || !RUNNING.isEmpty() || creating || ending) return;
        // a client handed a callback binder to a service of this process: its answer may come after the last service is gone (microG's LicensingService
        // answers a game's checkLicense seconds later from a worker thread); Android keeps the process until memory runs short, not for seconds
        long callbackLeft = ShadowHostRealBinder.CALLBACK_HELD_MS - (System.nanoTime() - ShadowHostRealBinder.LAST_CALLBACK) / 1_000_000;
        if (callbackLeft > 0) {
            new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(Services::exitIfIdle, callbackLeft + 100);
            return;
        }
        if (!HostJobs.scheduled) { exit(); return; }
        new android.os.Handler(android.os.Looper.getMainLooper()).postDelayed(() -> {
            // a service came meanwhile, or a client's call runs (a provider's): the next service end or the idle rule decides
            if (!RUNNING.isEmpty() || creating || ShadowHostRealBinder.IN_FLIGHT.get() > 0) return;
            if (HostJobs.due()) { System.out.println("[apklayer] last service of this process destroyed: a job is due, staying"); return; }
            exit();
        }, EXIT_GRACE_MS);
    }
    private static void exit() {
        System.out.println("[apklayer] last service of this process destroyed: exiting"); System.out.flush(); NativeLoader.endWithoutNativeDestructors(); Runtime.getRuntime().halt(0);
    }
    private static final long EXIT_GRACE_MS = 500;

    /** Runs a task on the main thread and waits for it (services are created and called there). */
    private static <T> T onMain(java.util.function.Supplier<T> task) {
        if (Looper.myLooper() == Looper.getMainLooper()) return task.get();
        Object[] out = new Object[1];
        RuntimeException[] error = new RuntimeException[1];
        CountDownLatch done = new CountDownLatch(1);
        new Handler(Looper.getMainLooper()).post(() -> {
            try {
                out[0] = task.get();
            } catch (RuntimeException e) {
                error[0] = e;
            } finally {
                done.countDown();
            }
        });
        try {
            done.await();
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        if (error[0] != null) throw error[0];
        @SuppressWarnings("unchecked") T t = (T) out[0];
        return t;
    }

    // ---- entry points the converter routes the app's calls to ----

    public static ComponentName startService(Context ctx, Intent intent) {
        ComponentName cn = resolve(ctx, intent);
        if (cn == null) return ctx.startService(intent);
        if (Looper.myLooper() != Looper.getMainLooper() || delivering || !applicationReady) {
            // Android's startService returns before onCreate runs: a caller that holds a lock the service's onCreate takes (WorkManager's
            // Processor starting SystemForegroundService) would otherwise deadlock with the main thread. A start from inside onStartCommand
            // is posted too: delivered inline, Play Integrity's start of itself recursed until StackOverflowError. One made before the
            // Application exists waits for it (applicationReady).
            Runnable start = () -> {
                try { deliver(cn, intent, intent); }
                catch (ClassNotFoundException e) { System.out.println("[apklayer] service class missing: " + cn); }
            };
            new Handler(Looper.getMainLooper()).post(() -> later(start));
            return cn;
        }
        if (creating) {  // a start from inside a service's creation (its factory, its onCreate): later, as Android's startService returns at once
            DEFERRED.add(() -> {
                try { deliver(cn, intent, intent); }
                catch (ClassNotFoundException e) { System.out.println("[apklayer] service class missing: " + cn); }
            });
            return cn;
        }
        return onMain(() -> {
            try {
                deliver(cn, intent, intent);
                return cn;
            } catch (ClassNotFoundException e) {
                return null;
            }
        });
    }

    /** Creates the service when needed and delivers one start command (this call's intent: the controller would resend the creation one); {start id, onStartCommand's result}. */
    private static int[] deliver(ComponentName cn, Intent created, Intent delivered) throws ClassNotFoundException {
        Running r = instance(cn, created);
        touched = System.nanoTime();
        r.started = true;
        r.lastStartId = ++startId;
        boolean nested = delivering;
        delivering = true;
        try { r.startResult = r.service.onStartCommand(delivered, 0, r.lastStartId); } finally { delivering = nested; }
        for (Runnable next; (next = DEFERRED.poll()) != null; ) next.run();  // binds that arrived while the service was being created
        return new int[] {r.lastStartId, r.startResult};
    }

    /** The hub starts one of this app's services on behalf of another app (a null delivered intent is the redelivery after a restart); null when it is not ours. */
    static int[] startFromHub(Context ctx, Intent explicit, Intent delivered) {
        if (resolve(ctx, explicit) == null) return null;
        // apklayer patch: creating a service lets the main looper run other posted work; a start that arrives meanwhile would create a second
        // instance (the first is not in RUNNING yet), so it waits like a bind does (DEFERRED) and runs when the creation is done
        java.util.concurrent.CompletableFuture<int[]> result = new java.util.concurrent.CompletableFuture<>();
        Runnable start = () -> {
            try { result.complete(deliver(explicit.getComponent(), explicit, delivered)); }
            catch (ClassNotFoundException e) { result.complete(null); }
            catch (RuntimeException failure) { result.completeExceptionally(failure); }
        };
        new Handler(Looper.getMainLooper()).post(() -> { if (creating) DEFERRED.add(start); else start.run(); });
        try { return result.get(); }
        catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); throw new IllegalStateException(interrupted); }
        catch (java.util.concurrent.ExecutionException failure) { throw failure.getCause() instanceof RuntimeException r ? r : new IllegalStateException(failure.getCause()); }
    }

    /** Service.stopSelf / stopSelfResult: stops when no newer start command arrived (start id -1 always stops) and nothing is bound. */
    static boolean stopSelf(ComponentName cn, int id) {
        // As ActivityManager: the answer now, onDestroy later on the main thread. A caller off the main thread never waits for it (it may hold a lock
        // that the service's onDestroy takes: Meet's background thread stopped a service whose onDestroy waited for that thread's lock).
        Running seen = RUNNING.get(className(cn));
        boolean stops = seen != null && !seen.destroying && (id < 0 || id == seen.lastStartId);
        Runnable stop = () -> {
            Running r = RUNNING.get(className(cn));
            if (r == null || r.destroying || (id >= 0 && id != r.lastStartId)) return;
            r.started = false;
            if (r.connections == 0) destroy(className(cn), r);
        };
        if (Looper.myLooper() == Looper.getMainLooper()) stop.run(); else new Handler(Looper.getMainLooper()).post(stop);
        return stops;
    }

    public static ComponentName startForegroundService(Context ctx, Intent intent) {
        return startService(ctx, intent);
    }

    public static boolean stopService(Context ctx, Intent intent) {
        ComponentName cn = resolve(ctx, intent);
        if (cn == null) return ctx.stopService(intent);
        boolean running = RUNNING.get(className(cn)) != null;  // the answer now, the destroy on the main thread (stopSelf above says why)
        Runnable stop = () -> {
            Running r = RUNNING.get(className(cn));
            if (r == null) return;
            r.started = false;
            if (r.connections == 0) destroy(className(cn), r);
        };
        if (Looper.myLooper() == Looper.getMainLooper()) stop.run(); else new Handler(Looper.getMainLooper()).post(stop);
        return running;
    }

    public static boolean bindService(Context ctx, Intent intent, ServiceConnection conn, int flags) {
        ComponentName cn = resolve(ctx, intent);
        if (cn == null) return ctx.bindService(intent, conn, flags);
        return bind(ctx, cn, intent, conn, flags, null);
    }

    /** Binds to our service; onServiceConnected runs on the executor when there is one (bindService(Intent, int, Executor, ServiceConnection)), else on the main thread. */
    private static boolean bind(Context ctx, ComponentName cn, Intent intent, ServiceConnection conn, int flags, java.util.concurrent.Executor executor) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            // Android's bindService returns before onBind runs: a caller that holds a lock its onServiceConnected also takes (Play services'
            // GmsClientSupervisor binding under its connection map while the main thread delivers an earlier connection) would deadlock
            try { Class.forName(className(cn), false, Services.class.getClassLoader()); } catch (ClassNotFoundException e) { return false; }
            synchronized (CONNECTIONS) { PENDING.merge(conn, 1, Integer::sum); }
            new Handler(Looper.getMainLooper()).post(() -> {
                try { bindOnMain(ctx, cn, intent, conn, flags, executor); }
                catch (RuntimeException failure) { System.out.println("[apklayer] bind " + cn + " failed: " + failure); failure.printStackTrace(System.out); }
                finally { synchronized (CONNECTIONS) { PENDING.computeIfPresent(conn, (c, n) -> n > 1 ? n - 1 : null); } }
            });
            return true;
        }
        return bindOnMain(ctx, cn, intent, conn, flags, executor);
    }

    private static boolean bindOnMain(Context ctx, ComponentName cn, Intent intent, ServiceConnection conn, int flags, java.util.concurrent.Executor executor) {
        return onMain(() -> {
            if (creating) { DEFERRED.add(() -> bind(ctx, cn, intent, conn, flags, executor)); return true; }
            try {
                Running r = instance(cn, intent);
                touched = System.nanoTime();
                Bound pair = new Bound(className(cn), new Intent.FilterComparison(new Intent(intent)));
                java.util.List<Bound> bound;
                synchronized (CONNECTIONS) { bound = CONNECTIONS.computeIfAbsent(conn, c -> new java.util.ArrayList<>()); }
                Filter filter = r.filters.computeIfAbsent(pair.filter(), f -> new Filter());
                if (!bound.contains(pair)) {  // the same connection and intent again only changes flags on Android: still one binding
                    r.connections++; // before onBind: a service that calls stopSelf() there (Chromium's ChildProcessService) stays while it is bound
                    try {
                        if (!filter.received) { filter.binder = r.service.onBind(intent); filter.received = true; }
                        else if (filter.clients == 0 && filter.rebind) r.service.onRebind(intent);
                    } catch (RuntimeException failure) { r.connections--; throw failure; }
                    filter.clients++;
                    bound.add(pair);
                }
                if (Boolean.getBoolean("apklayer.logcat")) System.out.println("[apklayer] bind " + className(cn) + ": onBind gave " + filter.binder + " (service " + r.service.getClass().getName() + ")");
                IBinder shown = filter.binder;
                if (Boolean.getBoolean("apklayer.tracebind") && shown != null) { if (r.traced == null) r.traced = traced(shown); shown = r.traced; } // one IBinder for every connection, as on Android
                IBinder binder = shown;
                Runnable connected = () -> conn.onServiceConnected(cn, binder);
                if (executor != null) executor.execute(connected); else new Handler(Looper.getMainLooper()).post(connected);
                for (Runnable next; (next = DEFERRED.poll()) != null; ) next.run();
                return true;
            } catch (ClassNotFoundException e) {
                return false;
            }
        });
    }

    /** Debugging (-Dapklayer.tracebind=true): a Binder in front of the service's that prints every transaction it gets and how it ended. */
    private static IBinder traced(IBinder original) {
        if (original == null) return null;
        return new android.os.Binder() {
            @Override public String getInterfaceDescriptor() { try { return original.getInterfaceDescriptor(); } catch (RuntimeException | android.os.RemoteException e) { return null; } }
            @Override protected boolean onTransact(int code, android.os.Parcel data, android.os.Parcel reply, int flags) throws android.os.RemoteException {
                System.out.println("[apklayer] binder " + original.getClass().getSimpleName() + " transaction " + code + " from pid " + android.os.Binder.getCallingPid());
                try { boolean ok = original.transact(code, data, reply, flags); String note = "";
                    if (reply != null && reply.dataSize() > 0) { int at = reply.dataPosition(); reply.setDataPosition(0); int status = reply.readInt(); note = " exception code " + status + (status != 0 ? " " + reply.readString() : " string? " + (code == 2 ? reply.readString() : "")); reply.setDataPosition(at); }
                    System.out.println("[apklayer] binder transaction " + code + " -> " + ok + " reply " + (reply == null ? -1 : reply.dataSize()) + " bytes" + note); return ok; }
                catch (RuntimeException | android.os.RemoteException failure) { failure.printStackTrace(System.out); throw failure; }
            }
        };
    }

    /** A bind made through the context (framework code, which the converter does not route here): our service, or false, as Android answers a bind nothing resolves (Robolectric's own would connect a null binder). */
    static boolean bindHere(Context ctx, Intent intent, ServiceConnection conn, int flags, java.util.concurrent.Executor executor) {
        ComponentName cn = resolve(ctx, intent);
        return cn != null && bind(ctx, cn, intent, conn, flags, executor);
    }

    /** A start or stop made through the context (framework code, which the converter does not route here): our service's answer, or null when it is not ours. */
    static ComponentName startHere(Context ctx, Intent intent) { return resolve(ctx, intent) != null ? startService(ctx, intent) : null; }
    static Boolean stopHere(Context ctx, Intent intent) { return resolve(ctx, intent) != null ? stopService(ctx, intent) : null; }

    public static void unbindService(Context ctx, ServiceConnection conn) {
        if (!unbindHere(conn)) ctx.unbindService(conn);
    }

    /** Ends the connection's bindings to services of this process; false when it has none. */
    static boolean unbindHere(ServiceConnection conn) {
        if (Looper.myLooper() != Looper.getMainLooper()) {
            // returns at once, as Android's: the unbind runs on the main thread after any bind of this connection posted before it
            synchronized (CONNECTIONS) { if (!CONNECTIONS.containsKey(conn) && !PENDING.containsKey(conn)) return false; }
            new Handler(Looper.getMainLooper()).post(() -> unbindOnMain(conn));
            return true;
        }
        return unbindOnMain(conn);
    }

    private static boolean unbindOnMain(ServiceConnection conn) {
        java.util.List<Bound> pairs;
        synchronized (CONNECTIONS) { pairs = CONNECTIONS.remove(conn); }
        if (pairs == null) return false;
        touched = System.nanoTime();
        for (Bound pair : pairs) onMain(() -> {
            Running r = RUNNING.get(pair.service());
            if (r == null) return null;
            if (Boolean.getBoolean("apklayer.logcat")) System.out.println("[apklayer] unbind: " + (r.connections - 1) + " connections left of " + pair.service());
            Filter filter = r.filters.get(pair.filter());
            if (filter != null && --filter.clients == 0) filter.rebind = r.service.onUnbind(pair.filter().getIntent());
            if (--r.connections == 0 && !r.started) destroy(pair.service(), r);
            return null;
        });
        return true;
    }
}
