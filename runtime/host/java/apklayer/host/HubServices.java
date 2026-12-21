package apklayer.host;

import android.app.IServiceConnection;
import android.app.LoadedApk;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Handler;
import android.os.Looper;
import java.util.IdentityHashMap;
import java.util.Map;
import java.util.concurrent.Executor;
import org.robolectric.util.ReflectionHelpers;

/** Route cross-package service lifecycle through the hub; reuse Android's own connection dispatcher. */
final class HubServices {
    private record Connection(LoadedApk loaded, Context outer, IServiceConnection binder, ServiceConnection used) {}

    /** -Dapklayer.logcat: prints every callback the app's ServiceConnection gets. */
    private static final class Traced implements ServiceConnection {
        private final ServiceConnection target;
        Traced(ServiceConnection target) { this.target = target; }
        @Override public void onServiceConnected(android.content.ComponentName name, android.os.IBinder service) { System.out.println("[apklayer] ServiceConnection.onServiceConnected " + target.getClass().getName() + " " + service); target.onServiceConnected(name, service); }
        @Override public void onServiceDisconnected(android.content.ComponentName name) { System.out.println("[apklayer] ServiceConnection.onServiceDisconnected " + target.getClass().getName()); target.onServiceDisconnected(name); }
        @Override public void onBindingDied(android.content.ComponentName name) { System.out.println("[apklayer] ServiceConnection.onBindingDied " + target.getClass().getName()); target.onBindingDied(name); }
        @Override public void onNullBinding(android.content.ComponentName name) { System.out.println("[apklayer] ServiceConnection.onNullBinding " + target.getClass().getName()); target.onNullBinding(name); }
    }
    private static final Map<ServiceConnection, Connection> connections = new IdentityHashMap<>();
    private HubServices() {}
    static boolean external(Context context, Intent intent) {
        intent = explicit(context, intent);
        String target = intent.getComponent() == null ? intent.getPackage() : intent.getComponent().getPackageName();
        if (target == null) return false;
        if (!target.equals(context.getPackageName())) return true;
        // a service of the app's own package that runs in another process (android:process, isolatedProcess: GeckoView's child processes) gets that process, hosted through the hub
        return ownProcess(context, intent) != null;
    }
    /** The intent with the component resolveService picks when it names none (an action and a package: microG binds its own ":unstable" DroidGuard so): Android resolves it before it picks the process. */
    static Intent explicit(Context context, Intent intent) {
        if (intent.getComponent() != null) return intent;
        android.content.pm.ResolveInfo found = context.getPackageManager().resolveService(intent, 0);
        return found == null || found.serviceInfo == null ? intent : new Intent(intent).setComponent(new android.content.ComponentName(found.serviceInfo.packageName, found.serviceInfo.name));
    }
    /** ownProcess: the package's main process, reached through the hub from another of its processes (the hub's key has no instance). */
    private static final String MAIN = "";

    /**
     * The hub instance of the process an own-package service runs in, as ActivityManagerService picks it: its android:process by name (services that
     * share one, as Play services' ".persistent" brokers, share one process; each GeckoView child names its own), MAIN for the package's main process when
     * this is another of its processes (Play services' ".ui" binding its account backend), the service itself for an android:isolatedProcess one.
     * Null: this process.
     */
    private static String ownProcess(Context context, Intent intent) {
        if (intent.getComponent() == null || !intent.getComponent().getPackageName().equals(context.getPackageName())) return null;
        try {
            android.content.pm.ServiceInfo info = context.getPackageManager().getServiceInfo(intent.getComponent(), 0);
            // as ActivityManagerService: the service runs here only when its process is this one (a component host is the process of its own
            // service: GeckoView's tab process binds MediaManager of ":media", which must not run inside the tab)
            if (info.name.equals(System.getProperty("apklayer.isolated"))) return null;  // the service this component host was started for runs here
            String hosting = System.getProperty("apklayer.isolated", "");
            // so does the service of a named instance's process (the '+' above): forwarded, every renderer would end up in one shared process
            // shortcut: every own isolated service then runs here, not only the bound one; compare the name when an app uses two
            String here = System.getProperty("apklayer.processname", context.getPackageName());
            String process = info.processName != null ? info.processName : context.getPackageName();
            if ((info.flags & android.content.pm.ServiceInfo.FLAG_ISOLATED_PROCESS) != 0) return hosting.indexOf('+') >= 0 ? null : info.name;  // one process per instance
            if (process.equals(here)) return null;
            return process.equals(context.getPackageName()) ? MAIN : process;
        } catch (android.content.pm.PackageManager.NameNotFoundException | RuntimeException unknown) { return null; }
    }
    /** One handler, as ContextImpl passes the main thread's: LoadedApk refuses a connection bound again with another one. */
    private static Handler main;
    private static synchronized Handler main() { if (main == null) main = new Handler(Looper.getMainLooper()); return main; }
    static boolean bind(Context context, Intent intent, int flags, Executor executor, ServiceConnection connection) { return bind(context, intent, flags, executor, connection, null); }
    static boolean bind(Context context, Intent requestedIntent, int flags, Executor executor, ServiceConnection connection, String requested) {
        java.util.Objects.requireNonNull(connection);
        Intent intent = explicit(context, requestedIntent);
        // Android scopes a bindIsolatedService name by its caller: two apps' WebView renderers are both named "0" and must not share a process
        final String instance = requested != null ? context.getPackageName() + "+" + requested : ownProcess(context, intent);
        LoadedApk loaded = ReflectionHelpers.getField(context, "mPackageInfo");
        if (loaded == null) throw new IllegalStateException("No package dispatcher in this context");
        Context outer = ReflectionHelpers.callInstanceMethod(context, "getOuterContext");
        ServiceConnection used = connection;
        synchronized (connections) {
            Connection existing = connections.get(connection);
            if (existing != null) used = existing.used();
            else if (Boolean.getBoolean("apklayer.logcat")) used = new Traced(connection);
        }
        IServiceConnection dispatcher = executor == null
                ? loaded.getServiceDispatcher(used, outer, main(), flags)
                : loaded.getServiceDispatcher(used, outer, executor, flags);
        HubClient client = HubClient.attach(context);
        boolean known;
        synchronized (connections) { known = connections.containsKey(connection); }
        boolean accepted;
        try {
            accepted = HubProtocol.call(client.binder(), HubProtocol.DESCRIPTOR, HubProtocol.BIND, request -> {
                request.writeTypedObject(intent, 0); request.writeStrongBinder(dispatcher.asBinder()); request.writeInt(flags); request.writeString(MAIN.equals(instance) ? null : instance);
            }, reply -> reply.readBoolean());
        } catch (RuntimeException failure) {
            if (!known) loaded.forgetServiceDispatcher(outer, used);
            throw failure;
        }
        if (Boolean.getBoolean("apklayer.logcat")) System.out.println("[apklayer] bindService " + intent.getComponent() + " flags=0x" + Integer.toHexString(flags) + " instance=" + instance + " -> " + accepted + " known=" + known);
        if (!accepted && !known) loaded.forgetServiceDispatcher(outer, used);
        if (accepted) synchronized (connections) { connections.put(connection, new Connection(loaded, outer, dispatcher, used)); }
        return accepted;
    }
    static android.content.ComponentName start(Context context, Intent intent) {
        return HubProtocol.call(HubClient.attach(context).binder(), HubProtocol.DESCRIPTOR, HubProtocol.START_SERVICE, request -> request.writeTypedObject(intent, 0),
                reply -> reply.readTypedObject(android.content.ComponentName.CREATOR));
    }
    static boolean stop(Context context, Intent intent) {
        return HubProtocol.call(HubClient.attach(context).binder(), HubProtocol.DESCRIPTOR, HubProtocol.STOP_SERVICE, request -> request.writeTypedObject(intent, 0), reply -> reply.readBoolean());
    }
    /** Service.stopSelf in this process: the service stops here, the hub forgets it. */
    static boolean stopSelf(android.content.ComponentName name, int startId) {
        boolean stopped = Services.stopSelf(name, startId);
        if (stopped) HubProtocol.call(HubClient.current().binder(), HubProtocol.DESCRIPTOR, HubProtocol.SERVICE_STOPPED, request -> request.writeTypedObject(name, 0), reply -> null);
        return stopped;
    }
    /** This process holds a binding to a service elsewhere (WebView's component host binds each renderer for the app): it is not idle, or its end takes that service down. */
    static boolean holdsBinding() { synchronized (connections) { return !connections.isEmpty(); } }
    static boolean known(ServiceConnection connection) { synchronized (connections) { return connections.containsKey(connection); } }
    static boolean unbind(ServiceConnection connection) {
        Connection old;
        synchronized (connections) { old = connections.remove(connection); }
        if (old == null) return false;
        IServiceConnection dispatcher = old.loaded.forgetServiceDispatcher(old.outer, old.used());
        HubProtocol.call(HubClient.current().binder(), HubProtocol.DESCRIPTOR, HubProtocol.UNBIND,
                request -> request.writeStrongBinder(dispatcher.asBinder()), reply -> null);
        return true;
    }
}
