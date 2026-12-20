package apklayer.host;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.ServiceConnection;
import android.os.Bundle;
import android.os.Handler;
import android.os.UserHandle;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;
import java.util.concurrent.Executor;
import org.robolectric.annotation.RealObject;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowContextImpl;

/**
 * Robolectric queues one delivery per matching registration, so a receiver that unregisters itself in onReceive
 * (the common one-shot pattern) can be called again after it is gone and then fails on unregistering twice.
 * Real Android never delivers to an unregistered receiver; unregistering a gone receiver is a no-op here.
 */
@Implements(className = "android.app.ContextImpl")
public class ShadowHostContextImpl extends ShadowContextImpl {
    @RealObject private Context real;
    private static final boolean NO_DUMMY_APP = !"false".equals(System.getProperty("apklayer.noDummyApp"));  // on unless -Dapklayer.noDummyApp=false
    /**
     * Until the app's own Application exists, ActivityThread.getApplication() is Robolectric's dummy initial application, whose base is the system
     * context (package "android"). Native code asking it for the package name (Tencent ACE at its static init: it caches the answer for good as its
     * own name, then cannot tell its own package from a virtual container's host) gets the app's package, as on a device. Null for native callers
     * (stalled the game's start) and null for Java callers (patch 0029: KrApplication's MMKV.initialize) were tried. On; -Dapklayer.noDummyApp=false turns it off.
     */
    @Implementation protected String getPackageName() {
        String name = Shadow.directlyOn(real, "android.app.ContextImpl", "getPackageName");
        if (NO_DUMMY_APP && "android".equals(name) && real == org.robolectric.RuntimeEnvironment.systemContext && fromNative()) {
            String app = System.getProperty("apklayer.package");
            if (app != null) return app;
        }
        return name;
    }
    /** The first frame that is not framework plumbing is a native method (a JNI call out of native code), or there is none (an attached native thread). */
    private static boolean fromNative() {
        return StackWalker.getInstance().walk(frames -> frames
                .filter(f -> !f.getClassName().startsWith("android.content.ContextWrapper") && !f.getClassName().startsWith("android.app.ContextImpl")
                        && !f.getClassName().startsWith("org.robolectric.") && !f.getClassName().startsWith("apklayer.host.ShadowHostContextImpl")
                        && !f.getClassName().startsWith("java.lang.invoke.") && !f.getClassName().startsWith("jdk.internal.") && !f.getClassName().startsWith("java.lang.reflect."))
                .findFirst().map(java.lang.StackWalker.StackFrame::isNativeMethod).orElse(true));
    }
    /** Application.getApplicationContext() is the application from the first line of its onCreate on Android; here the loaded package learns of it later (Wikipedia, Thunderbird pass it on and get null). */
    @Implementation protected Context getApplicationContext() {
        Context app = Shadow.directlyOn(real, "android.app.ContextImpl", "getApplicationContext");
        return app != null ? app : android.app.ActivityThread.currentApplication();
    }
    /** Keeps the process app loader for local contexts and uses the framework context flags for foreign code. */
    @Implementation @Override protected ClassLoader getClassLoader() {
        android.app.LoadedApk apk = ReflectionHelpers.getField(real, "mPackageInfo");
        if (ShadowHostLoadedApk.isForeign(apk)) {
            // An explicit split loader cannot override the foreign context authorization checks.
            ShadowHostLoadedApk shadow = Shadow.extract(apk);
            return shadow.classLoaderForContext(ReflectionHelpers.<Integer>getField(real, "mFlags"));
        }
        return AppClassLoader.app != null ? AppClassLoader.app : super.getClassLoader();
    }
    @Implementation protected Object getSystemService(String name) {
        // A manager whose Robolectric shadow holds the system service's state (providers and fixes, battery, power, roles ...: the host fills the
        // application's at start, HostLocation & co.) is one per process, as the one service behind it on Android: an activity's own ContextImpl
        // (robolectric.createActivityContexts) got a fresh manager, and an activity's gps listener never got the fixes
        android.app.Application app = android.app.ActivityThread.currentApplication();
        Context base = app == null ? null : app.getBaseContext();
        // an app that wraps its base context (attachBaseContext with a locale wrapper: MojoLauncher) would send the call back here forever
        while (base instanceof android.content.ContextWrapper) base = ((android.content.ContextWrapper) base).getBaseContext();
        if (name != null && SHADOW_STATE_SERVICES.contains(name) && base != null && base != real) return base.getSystemService(name);
        Object service = (Object) Shadow.directlyOn(real, "android.app.ContextImpl", "getSystemService", ClassParameter.from(String.class, name));
        if (service == null && Context.APP_FUNCTION_SERVICE.equals(name)) service = appFunctionManager(real);
        if (service == null && Context.NETWORK_STATS_SERVICE.equals(name)) service = HostNetworkStats.manager(real);
        if (service == null && Boolean.getBoolean("apklayer.logcat")) System.out.println("[apklayer] no system service " + name + " for " + real.getPackageName());
        if (name != null && fakeChecked.add(name)) reportFake(name, service);
        return service;
    }
    /** AppFunctionManager is registered only behind a flag that is off here: the class has no service name, and Play services' AppFunctionsInitIntentOperation took the null for a manager. */
    @Implementation protected String getSystemServiceName(Class<?> serviceClass) {
        String name = Shadow.directlyOn(real, "android.app.ContextImpl", "getSystemServiceName", ClassParameter.from(Class.class, serviceClass));
        return name == null && serviceClass == android.app.appfunctions.AppFunctionManager.class ? Context.APP_FUNCTION_SERVICE : name;
    }
    private static android.app.appfunctions.AppFunctionManager appFunctions;
    /** A manager over a service that has no app functions (its calls answer with defaults); one per process, as the service is. */
    private static synchronized android.app.appfunctions.AppFunctionManager appFunctionManager(Context context) {
        if (appFunctions == null) {
            android.app.appfunctions.IAppFunctionManager none = (android.app.appfunctions.IAppFunctionManager) java.lang.reflect.Proxy.newProxyInstance(
                    android.app.appfunctions.IAppFunctionManager.class.getClassLoader(), new Class<?>[] {android.app.appfunctions.IAppFunctionManager.class},
                    (proxy, method, args) -> method.getReturnType() == boolean.class ? Boolean.FALSE : method.getReturnType().isPrimitive() ? (Object) 0 : method.getName().equals("asBinder") ? null : null);
            appFunctions = new android.app.appfunctions.AppFunctionManager(none, context.getApplicationContext() != null ? context.getApplicationContext() : context);
        }
        return appFunctions;
    }
    private static final java.util.Set<String> SHADOW_STATE_SERVICES = java.util.Set.of(Context.LOCATION_SERVICE, Context.BATTERY_SERVICE, Context.POWER_SERVICE,
            Context.ROLE_SERVICE, Context.STORAGE_SERVICE, Context.CONNECTIVITY_SERVICE, Context.WIFI_SERVICE, Context.UI_MODE_SERVICE, Context.CLIPBOARD_SERVICE);
    private static final java.util.Set<String> fakeChecked =java.util.concurrent.ConcurrentHashMap.newKeySet();
    /** Once per service name: none at all, or a manager whose Robolectric shadow may answer without reaching any binder. */
    private static void reportFake(String name, Object service) {
        try {
            Object shadow = service == null ? null : Shadow.extract(service);
            if (service == null) FakeLog.hit(name, "getSystemService=null");
            else if (shadow != null && shadow.getClass().getName().startsWith("org.robolectric.shadows.")) FakeLog.hit(name, "getSystemService=" + shadow.getClass().getSimpleName());
        } catch (Throwable notShadowed) { /* not an instrumented manager */ }
    }
    /**
     * Activity.requestPermissions' short circuit asks this first (PermissionManagerService on a device; Robolectric's null binder answered GRANTED for
     * everything): GRANTED for a held permission, else REQUESTABLE, so the request reaches the prompt (HostPortals.requestPermissions), which knows the rest.
     */
    @Implementation protected int getPermissionRequestState(String permission) {
        return real.checkSelfPermission(permission) == android.content.pm.PackageManager.PERMISSION_GRANTED ? 0 : 1;  // Context.PERMISSION_REQUEST_STATE_GRANTED, _REQUESTABLE
    }
    /** An Activity's context is associated with the display; the contexts Robolectric builds for activities are not marked as such (libgdx apps ask the activity for its display). */
    @Implementation protected android.view.Display getDisplay() {
        // a display context (createDisplayContext, a Presentation's) of another display has its own Display (mDisplay)
        android.view.Display own = Shadow.directlyOn(real, "android.app.ContextImpl", "getDisplayNoVerify");
        if (own != null && own.getDisplayId() != android.view.Display.DEFAULT_DISPLAY) return own;
        return ((android.hardware.display.DisplayManager) real.getSystemService(Context.DISPLAY_SERVICE)).getDisplay(android.view.Display.DEFAULT_DISPLAY);
    }
    @Implementation @Override protected boolean bindService(Intent intent, ServiceConnection connection, int flags) {
        if (HubServices.external(real, intent)) return HubServices.bind(real, intent, flags, null, connection);
        return Services.bindHere(real, intent, connection, flags, null);
    }
    @Implementation @Override protected boolean bindService(Intent intent, int flags, Executor executor, ServiceConnection connection) {
        if (HubServices.external(real, intent)) return HubServices.bind(real, intent, flags, executor, connection);
        return Services.bindHere(real, intent, connection, flags, executor);
    }
    @Implementation @Override protected android.content.ComponentName startService(Intent intent) {
        if (HubServices.external(real, intent)) return HubServices.start(real, intent);
        android.content.ComponentName own = Services.startHere(real, intent);
        return own != null ? own : super.startService(intent);
    }
    @Implementation @Override protected android.content.ComponentName startForegroundService(Intent intent) {
        if (HubServices.external(real, intent)) return HubServices.start(real, intent);
        android.content.ComponentName own = Services.startHere(real, intent);
        return own != null ? own : super.startForegroundService(intent);
    }
    @Implementation @Override protected boolean stopService(Intent intent) {
        if (HubServices.external(real, intent)) return HubServices.stop(real, intent);
        Boolean own = Services.stopHere(real, intent);
        return own != null ? own : super.stopService(intent);
    }
    /** The hub does not rank processes: a binding it holds has nothing to update (the dispatcher lookup of ContextImpl does not know those bindings, and Gecko's priority changes must not throw). */
    @Implementation public void updateServiceGroup(ServiceConnection connection, int group, int importance) {
        if (HubServices.known(connection)) return;
        real("updateServiceGroup", ClassParameter.from(ServiceConnection.class, connection), ClassParameter.from(int.class, group), ClassParameter.from(int.class, importance));
    }
    @Implementation public boolean bindIsolatedService(Intent intent, int flags, String instanceName, Executor executor, ServiceConnection connection) {
        if (HubServices.external(real, intent)) return HubServices.bind(real, intent, flags, executor, connection, instanceName);
        return real("bindIsolatedService", ClassParameter.from(Intent.class, intent), ClassParameter.from(int.class, flags), ClassParameter.from(String.class, instanceName),
                ClassParameter.from(Executor.class, executor), ClassParameter.from(ServiceConnection.class, connection));
    }
    @Implementation public boolean bindIsolatedService(Intent intent, Context.BindServiceFlags flags, String instanceName, Executor executor, ServiceConnection connection) {
        if (HubServices.external(real, intent)) return HubServices.bind(real, intent, (int) flags.getValue(), executor, connection, instanceName);
        return real("bindIsolatedService", ClassParameter.from(Intent.class, intent), ClassParameter.from(Context.BindServiceFlags.class, flags), ClassParameter.from(String.class, instanceName),
                ClassParameter.from(Executor.class, executor), ClassParameter.from(ServiceConnection.class, connection));
    }
    @Implementation public boolean bindService(Intent intent, Context.BindServiceFlags flags, Executor executor, ServiceConnection connection) {
        if (HubServices.external(real, intent)) return HubServices.bind(real, intent, (int) flags.getValue(), executor, connection);
        return Services.bindHere(real, intent, connection, (int) flags.getValue(), executor);
    }
    @Implementation @Override protected void unbindService(ServiceConnection connection) {
        if (!HubServices.unbind(connection) && !Services.unbindHere(connection)) super.unbindService(connection);
    }

    @Implementation
    @Override
    protected void unregisterReceiver(BroadcastReceiver receiver) {
        if (hub()) { real("unregisterReceiver", ClassParameter.from(BroadcastReceiver.class, receiver)); return; }
        try {
            super.unregisterReceiver(receiver);
        } catch (IllegalArgumentException e) {
            // already unregistered
        }
    }

    // A provider (or any service) in this process asking about its caller: with the hub the caller's package decides, not this app's own grants.
    @Implementation @Override protected int checkPermission(String permission, int pid, int uid) {
        if (HubHost.hub && pid == android.os.Process.myPid()) return android.content.pm.PackageManager.PERMISSION_GRANTED;  // system_server holds every permission
        if (hub() && HubClient.connected() && pid != android.os.Process.myPid()) return HubClient.current().checkPermission(pid, uid, permission);
        int result = super.checkPermission(permission, pid, uid);
        if (result != android.content.pm.PackageManager.PERMISSION_GRANTED && permission != null && pid == android.os.Process.myPid()) {
            // an app holds the permissions it declares itself (microG's UnifiedNlp checks its own SERVICE_ADMIN for a call from its own client)
            try {
                if (real.getPackageManager().getPermissionInfo(permission, 0).packageName != null && real.getPackageManager().getPermissionInfo(permission, 0).packageName.equals(real.getPackageName())) return android.content.pm.PackageManager.PERMISSION_GRANTED;
            } catch (android.content.pm.PackageManager.NameNotFoundException undeclared) { /* not a declared permission */ }
        }
        return result;
    }

    // Android's own: the binder caller's pid and uid, not this app's (Robolectric checks the app itself, so every caller of a service held its permissions).
    @Implementation @Override protected int checkCallingPermission(String permission) { return real("checkCallingPermission", ClassParameter.from(String.class, permission)); }
    @Implementation @Override protected int checkCallingOrSelfPermission(String permission) { return real("checkCallingOrSelfPermission", ClassParameter.from(String.class, permission)); }

    // With the instance hub, broadcasts and receiver registrations run Android's own ContextImpl code (LoadedApk.ReceiverDispatcher, PendingResult...), which ends
    // in the hub-backed activity manager (HubActivityManager): Robolectric's in-process queue would only reach this app's own receivers.
    private static boolean hub() { return true; }
    @SuppressWarnings("unchecked")
    private <T> T real(String name, ClassParameter<?>... parameters) {
        return (T) ReflectionHelpers.callInstanceMethod(real, Shadow.directMethodName("android.app.ContextImpl", name), parameters);
    }
    /** The app's ApplicationInfo names its extracted native libraries (SoLoader, ReLinker...): where `apklayer install` put the arm64 ones. */
    @Implementation protected android.content.pm.ApplicationInfo getApplicationInfo() {
        android.content.pm.ApplicationInfo info = real("getApplicationInfo");
        if (info != null && info.splitNames != null && info.splitNames.length != 0 && info.splitSourceDirs == null) {
            ShadowHostPackageManager.installedPaths(info);
        }
        String libdir = System.getProperty("apklayer.libdir");
        if (info != null && libdir != null && info.packageName != null && info.packageName.equals(real.getPackageName()) && info.nativeLibraryDir == null) {
            info.nativeLibraryDir = libdir;
            info.primaryCpuAbi = HostBuild.appAbi();
        }
        if (info != null && real.getPackageName().equals(info.packageName)) { AppEnvironment.markSystem(info); HostSharedLibraries.record(info); AppEnvironment.stableDataDirs(info); }
        return AppEnvironment.androidApkPaths(info);  // a copy with Android's names for the code paths when APKLAYER_APK_PATHS=android
    }
    /** The app's APK and resource paths as getApplicationInfo shows them: Android's names with APKLAYER_APK_PATHS=android, otherwise exactly the framework's own value. */
    @Implementation protected String getPackageCodePath() {
        String own = real("getPackageCodePath");
        android.content.pm.ApplicationInfo info = getApplicationInfo(), shown = AppEnvironment.androidApkPaths(info);
        return shown != info && shown.sourceDir != null ? shown.sourceDir : own;
    }
    @Implementation protected String getPackageResourcePath() {
        String own = real("getPackageResourcePath");
        android.content.pm.ApplicationInfo info = getApplicationInfo(), shown = AppEnvironment.androidApkPaths(info);
        return shown != info && shown.publicSourceDir != null ? shown.publicSourceDir : own;
    }
    /** The app's data directory by its real path (AppEnvironment.stableDataPath): its files, databases and caches keep their paths from launch to launch. */
    @Implementation protected java.io.File getDataDir() {
        java.io.File dir = real("getDataDir");
        String stable = dir == null ? null : AppEnvironment.stableDataPath(dir.getPath());
        return dir == null || stable.equals(dir.getPath()) ? dir : new java.io.File(stable);
    }
    /** Android's app-specific external directories (Environment.buildExternalStorageAppFilesDirs, ...CacheDirs): <external>/Android/data/<pkg>/files[/type] and .../cache. */
    @Implementation @Override protected java.io.File getExternalFilesDir(String type) { return externalAppDir("files", type); }
    @Implementation @Override protected java.io.File[] getExternalFilesDirs(String type) { return externalAppDirs("files", type); }
    @Implementation protected java.io.File[] getExternalCacheDirs() { return externalAppDirs("cache", null); }
    /** Environment.buildExternalStorageAppFilesDirs: the primary volume's directory, then one on every other mounted writable volume (a drive); null for one that cannot be made. */
    private java.io.File[] externalAppDirs(String kind, String type) {
        java.util.List<java.io.File> dirs = new java.util.ArrayList<>();
        dirs.add(externalAppDir(kind, type));
        android.os.storage.StorageManager storage = real.getSystemService(android.os.storage.StorageManager.class);
        if (storage != null) for (android.os.storage.StorageVolume volume : storage.getStorageVolumes()) {
            if (volume.isPrimary() || !android.os.Environment.MEDIA_MOUNTED.equals(volume.getState()) || volume.getDirectory() == null) continue;
            java.io.File dir = new java.io.File(volume.getDirectory(), "Android/data/" + real.getPackageName() + "/" + kind);
            if (type != null) dir = new java.io.File(dir, type);
            dirs.add(dir.isDirectory() || dir.mkdirs() ? dir : null);
        }
        return dirs.toArray(new java.io.File[0]);
    }
    private java.io.File externalAppDir(String kind, String type) {
        java.io.File dir = new java.io.File(android.os.Environment.getExternalStorageDirectory(), "Android/data/" + real.getPackageName() + "/" + kind);
        if (type != null) dir = new java.io.File(dir, type);
        dir.mkdirs();
        return dir;
    }
    @Implementation @Override protected void sendBroadcast(Intent intent) {
        if (hub()) real("sendBroadcast", ClassParameter.from(Intent.class, intent)); else super.sendBroadcast(intent);
    }
    @Implementation @Override protected void sendBroadcast(Intent intent, String permission) {
        if (hub()) real("sendBroadcast", ClassParameter.from(Intent.class, intent), ClassParameter.from(String.class, permission)); else super.sendBroadcast(intent, permission);
    }
    @Implementation @Override protected void sendBroadcast(Intent intent, String permission, Bundle options) {
        if (hub()) real("sendBroadcast", ClassParameter.from(Intent.class, intent), ClassParameter.from(String.class, permission), ClassParameter.from(Bundle.class, options));
        else super.sendBroadcast(intent, permission, options);
    }
    @Implementation @Override protected void sendBroadcastAsUser(Intent intent, UserHandle user) {
        if (hub()) real("sendBroadcastAsUser", ClassParameter.from(Intent.class, intent), ClassParameter.from(UserHandle.class, user)); else super.sendBroadcastAsUser(intent, user);
    }
    @Implementation @Override protected void sendBroadcastAsUser(Intent intent, UserHandle user, String permission) {
        if (hub()) real("sendBroadcastAsUser", ClassParameter.from(Intent.class, intent), ClassParameter.from(UserHandle.class, user), ClassParameter.from(String.class, permission));
        else super.sendBroadcastAsUser(intent, user, permission);
    }
    @Implementation @Override protected void sendOrderedBroadcast(Intent intent, String permission) {
        if (hub()) real("sendOrderedBroadcast", ClassParameter.from(Intent.class, intent), ClassParameter.from(String.class, permission)); else super.sendOrderedBroadcast(intent, permission);
    }
    @Implementation @Override protected void sendOrderedBroadcast(Intent intent, String permission, BroadcastReceiver resultReceiver, Handler scheduler, int initialCode,
            String initialData, Bundle initialExtras) {
        if (hub()) real("sendOrderedBroadcast", ClassParameter.from(Intent.class, intent), ClassParameter.from(String.class, permission), ClassParameter.from(BroadcastReceiver.class, resultReceiver),
                ClassParameter.from(Handler.class, scheduler), ClassParameter.from(int.class, initialCode), ClassParameter.from(String.class, initialData), ClassParameter.from(Bundle.class, initialExtras));
        else super.sendOrderedBroadcast(intent, permission, resultReceiver, scheduler, initialCode, initialData, initialExtras);
    }
    @Implementation @Override protected void sendOrderedBroadcastAsUser(Intent intent, UserHandle user, String permission, BroadcastReceiver resultReceiver, Handler scheduler,
            int initialCode, String initialData, Bundle initialExtras) {
        if (hub()) real("sendOrderedBroadcastAsUser", ClassParameter.from(Intent.class, intent), ClassParameter.from(UserHandle.class, user), ClassParameter.from(String.class, permission),
                ClassParameter.from(BroadcastReceiver.class, resultReceiver), ClassParameter.from(Handler.class, scheduler), ClassParameter.from(int.class, initialCode),
                ClassParameter.from(String.class, initialData), ClassParameter.from(Bundle.class, initialExtras));
        else super.sendOrderedBroadcastAsUser(intent, user, permission, resultReceiver, scheduler, initialCode, initialData, initialExtras);
    }
    @Implementation @Override protected void sendOrderedBroadcastAsUser(Intent intent, UserHandle user, String permission, int appOp, Bundle options, BroadcastReceiver resultReceiver,
            Handler scheduler, int initialCode, String initialData, Bundle initialExtras) {
        if (hub()) real("sendOrderedBroadcastAsUser", ClassParameter.from(Intent.class, intent), ClassParameter.from(UserHandle.class, user), ClassParameter.from(String.class, permission),
                ClassParameter.from(int.class, appOp), ClassParameter.from(Bundle.class, options), ClassParameter.from(BroadcastReceiver.class, resultReceiver),
                ClassParameter.from(Handler.class, scheduler), ClassParameter.from(int.class, initialCode), ClassParameter.from(String.class, initialData), ClassParameter.from(Bundle.class, initialExtras));
        else super.sendOrderedBroadcastAsUser(intent, user, permission, appOp, options, resultReceiver, scheduler, initialCode, initialData, initialExtras);
    }
    @Implementation @Override protected void sendStickyBroadcast(Intent intent) {
        if (hub()) real("sendStickyBroadcast", ClassParameter.from(Intent.class, intent)); else super.sendStickyBroadcast(intent);
    }
    @Implementation @Override protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter) {
        return hub() ? real("registerReceiver", ClassParameter.from(BroadcastReceiver.class, receiver), ClassParameter.from(IntentFilter.class, filter)) : super.registerReceiver(receiver, filter);
    }
    @Implementation @Override protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, int flags) {
        return hub() ? real("registerReceiver", ClassParameter.from(BroadcastReceiver.class, receiver), ClassParameter.from(IntentFilter.class, filter), ClassParameter.from(int.class, flags))
                : super.registerReceiver(receiver, filter, flags);
    }
    @Implementation @Override protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String permission, Handler scheduler) {
        return hub() ? real("registerReceiver", ClassParameter.from(BroadcastReceiver.class, receiver), ClassParameter.from(IntentFilter.class, filter), ClassParameter.from(String.class, permission),
                ClassParameter.from(Handler.class, scheduler)) : super.registerReceiver(receiver, filter, permission, scheduler);
    }
    @Implementation @Override protected Intent registerReceiver(BroadcastReceiver receiver, IntentFilter filter, String permission, Handler scheduler, int flags) {
        return hub() ? real("registerReceiver", ClassParameter.from(BroadcastReceiver.class, receiver), ClassParameter.from(IntentFilter.class, filter), ClassParameter.from(String.class, permission),
                ClassParameter.from(Handler.class, scheduler), ClassParameter.from(int.class, flags)) : super.registerReceiver(receiver, filter, permission, scheduler, flags);
    }
    @Implementation @Override protected Intent registerReceiverAsUser(BroadcastReceiver receiver, UserHandle user, IntentFilter filter, String permission, Handler scheduler) {
        return hub() ? real("registerReceiverAsUser", ClassParameter.from(BroadcastReceiver.class, receiver), ClassParameter.from(UserHandle.class, user), ClassParameter.from(IntentFilter.class, filter),
                ClassParameter.from(String.class, permission), ClassParameter.from(Handler.class, scheduler)) : super.registerReceiverAsUser(receiver, user, filter, permission, scheduler);
    }
}
