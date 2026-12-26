package apklayer.host;

import android.app.Application;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.time.Duration;
import org.robolectric.Robolectric;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.ConscryptMode;
import org.robolectric.annotation.GraphicsMode;
import org.robolectric.annotation.LooperMode;
import org.robolectric.annotation.SQLiteMode;
import org.robolectric.annotation.ResourcesMode;
import org.robolectric.annotation.experimental.LazyApplication;
import org.robolectric.internal.AndroidSandbox;
import org.robolectric.manifest.AndroidManifest;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowChoreographer;
import org.robolectric.shadows.ShadowLog;
import org.robolectric.shadows.ShadowMediaPlayer;
import org.robolectric.shadows.ShadowView;
import org.robolectric.simulator.FixedConfiguration;

/** APK environment setup and startup services. */
final class AppEnvironment {
    private static boolean ownsMediaAuthority;
    static boolean installing;  // `apklayer install` reads the package's metadata: no stack, no hub


    /** Robolectric simulator AppLoader: application state straight from the APK. */
    static void setUpApplication(AndroidSandbox sandbox, Path apk, boolean describing) {
        installing = describing;
        if (Thread.getDefaultUncaughtExceptionHandler() == null) Thread.setDefaultUncaughtExceptionHandler((thread, failure) -> { System.out.println("FATAL EXCEPTION: " + thread.getName()); failure.printStackTrace(System.out); });  // like Android's RuntimeInit: an app's own handlers (ACRA, Gecko) still chain to it
        System.setProperty("java.vm.name", "Dalvik");  // libgdx, Netty ... pick their Android code path (native libraries through System.loadLibrary) by these names
        System.setProperty("java.runtime.name", "Android Runtime");
        System.setProperty("java.specification.vendor", "The Android Project");  // as ART reports it: J2V8 picks its Android library (System.loadLibrary) by this vendor
        System.setProperty("java.vendor", "The Android Project");
        HostCompat.install();  // behavior changes by the app's target SDK (PendingIntent mutability, ...)
        HostAlarms.install();  // PendingIntent alarms live in the hub, which fires them with no app process running (HubScheduler)
        org.robolectric.shadows.ShadowAlarmManager.setAutoSchedule(true);  // an alarm fires its PendingIntent or listener when its time comes (Robolectric only records it otherwise)
        // android.util.Log output: the terminal too with -Dapklayer.logcat=true (APKLAYER_LOGCAT=1), else only the launch's app log (`apklayer logs`)
        String appLog = System.getProperty("apklayer.applog");
        if (Boolean.getBoolean("apklayer.logcat")) org.robolectric.shadows.ShadowLog.stream = System.out;
        else if (appLog != null) {
            try {
                // the launcher's tee (cli/logs.cpp) caps the file: this second writer takes a line only while it fits, so nothing follows the cap note
                String capEnv = System.getenv("APKLAYER_APP_LOG_CAP");
                long cap = capEnv != null ? Long.parseLong(capEnv) : 256L << 20;
                java.io.FileOutputStream file = new java.io.FileOutputStream(appLog, true);
                org.robolectric.shadows.ShadowLog.stream = new java.io.PrintStream(new java.io.OutputStream() {
                    @Override public void write(int b) throws java.io.IOException { write(new byte[] {(byte) b}, 0, 1); }
                    @Override public void write(byte[] b, int off, int len) throws java.io.IOException {
                        if (file.getChannel().size() + len <= cap) file.write(b, off, len);
                    }
                }, true);
            }
            catch (java.io.IOException | NumberFormatException e) { System.out.println("[apklayer] app log " + appLog + ": " + e); }
        }
        AndroidManifest manifest = apk == null ? new AndroidManifest(null, null, null, "apklayer.hub")
                : new AndroidManifest(null, null, null, null, "", apk) {
                    @Override public int getTargetSdkVersion() {  // the APK's own (ApkSdk): Robolectric's default without a manifest file is 23
                        int target = ApkSdk.target(apk.toFile());
                        return target > 0 ? target : super.getTargetSdkVersion();
                    }
                };
        if (apk != null && !describing && !HubHost.hub) {  // an app process: Android-shaped traces, threads and reflection, the app's own target SDK
            Thread.currentThread().setName("main");  // the sandbox's "SDK 36 Main Thread", and its group "SDK 36"
            // as ActivityThread.handleBindApplication: the process's start on the app's clocks. Left at 0, Process.getStartElapsedRealtime() made
            // YouTube's startup trace "time out after" the host's whole uptime (2026-11-21); apps measure their cold start and defer work by it.
            // CLOCK_MONOTONIC (System.nanoTime on Linux): the clock the app's SystemClock is stepped to (AppHost), not yet here (Robolectric's 100 ms)
            long elapsed = System.nanoTime() / 1_000_000, uptime = elapsed;
            org.robolectric.util.ReflectionHelpers.callStaticMethod(android.os.Process.class, "setStartTimes",
                    org.robolectric.util.ReflectionHelpers.ClassParameter.from(long.class, elapsed), org.robolectric.util.ReflectionHelpers.ClassParameter.from(long.class, uptime),
                    org.robolectric.util.ReflectionHelpers.ClassParameter.from(long.class, elapsed), org.robolectric.util.ReflectionHelpers.ClassParameter.from(long.class, uptime));
            try {
                java.lang.reflect.Field groupName = ThreadGroup.class.getDeclaredField("name");
                groupName.setAccessible(true);  // (not through Unsafe: see AppClassLoader.dexElements)
                groupName.set(Thread.currentThread().getThreadGroup(), "main");
            } catch (ReflectiveOperationException | RuntimeException keep) { /* the group keeps its name */ }
            int target = ApkSdk.target(apk.toFile());
            if (target > 0) { dalvik.system.VMRuntime.getRuntime().setTargetSdkVersion(target); GuestHiddenApi.target(target); }
            GuestTraces.install();
        }
        // an app that is itself the MediaStore provider answers for "media": no stand-in (Robolectric's fake one, HostMediaStub) in front of it.
        // Robolectric parses the manifest's providers only when it creates the application, after deciding on its fake: the install recorded them (AppMetadata).
        ownsMediaAuthority = apk != null && java.util.Arrays.asList(installProperty(apk, "authorities").split(";")).contains("media");
        System.setProperty("robolectric.installFakeMediaProvider", "false");  // not Robolectric's fake MediaStore: HostMediaStub until the hub hands out the real one
        // each activity gets its own activity ContextImpl (ContextImpl.createActivityContext, a UI context: Context.isUiContext), not the
        // application's: StrictMode reported every activity and DecorContext as an "incorrect context use"
        System.setProperty("robolectric.createActivityContexts", "true");
        // ShadowAbsSpinner.setSelection fires onItemSelected() synchronously, inline; the real AbsSpinner posts the
        // SelectionNotifier to the next frame and fires only when the position changed. An app that calls setSelection
        // from inside onItemSelected (MJLauncher's AccountSpinner: onItemSelected -> createAccount -> setSelection)
        // then recurses forever -> StackOverflowError. This makes the shadow delegate to the real, async, guarded path.
        System.setProperty("robolectric.useRealSpinnerSelection", "true");
        StartTrace.mark("manifest and config read");
        sandbox.getTestEnvironment().setUpApplicationState("apklayer", configuration(describing), manifest);
        StartTrace.mark("robolectric application state set up");
        HostClock.alignToMonotonic();  // after the clock's reset by the state setup
        if (!describing) HostSharedLibraries.install(apk);  // before any class of the app loads: <uses-library> jars (org.apache.http.legacy) on its class path
        HostProcessName.install(apk);  // before the Application is attached: Application.onCreate runs in every process, and apps check which one they are in
        NativeProcess.install();
        // before any class of the app is initialised (the lazy Application among them): static initialisers read Build (OpenVPN returns from
        // Application.onCreate when FINGERPRINT is Robolectric's "robolectric")
        HostBuild.install();
        HostGmsIdentity.install();  // DroidGuard's process only: a certified device's fingerprint for Play Integrity and the check-in
        HostSystemConfigService.install();  // before the manifest providers (ShadowHostInstrumentation): SettingsProvider's first upgrade reads it
        StartTrace.mark("native process installed");
        persistDataDirs();
        provideExternalStorage();
        provideNativeLibraryDir();
        if (!describing) initAppOpsWithoutApplication();
        // MediaStore before any app code: initializing the nested MediaStore.Images.Media first crashed the JVM (SIGSEGV in ConstantPool::klass_at_impl
        // from Class.getDeclaringClass0, which Robolectric's ShadowMap calls while the outer class is not loaded yet)
        if (!describing) try { Class.forName("android.provider.MediaStore"); } catch (ClassNotFoundException | LinkageError e) { /* the app's first use then loads it */ }
        StartTrace.mark("data dirs, storage, library dir");
        // before the application exists: the hub attaches in Application.onCreate's place (ShadowHostInstrumentation) and replaces it with the installed MediaProvider
        if (!ownsMediaAuthority) org.robolectric.shadows.ShadowContentResolver.registerProviderInternal("media", new HostMediaStub());
        HostKeyStore.install();  // apps open it in Application.onCreate (a call into keystore2 may create the lazy application: after its data dirs are persistent); needs the sandbox's shadows
    }

    /** The sandbox configuration of every apklayer process (the same for every package; an install's description runs no Application of the app). */
    private static FixedConfiguration configuration(boolean describing) {
        Config.Builder builder = new Config.Builder()
                .setSdk(36)
                .setQualifiers(HostConfiguration.initialQualifiers());
        // Install-time labels/icons need package resources, not the app's startup code.
        if (describing) builder.setApplication(Application.class);
        Config config = builder.build();
        return FixedConfiguration.newBuilder()
                .put(ConscryptMode.Mode.class, ConscryptMode.Mode.OFF)
                .put(LooperMode.Mode.class, LooperMode.Mode.PAUSED)
                // Lazy: the package and its storage are set up first, so the data dirs can be
                // made persistent before Application.onCreate runs (persistDataDirs).
                .put(LazyApplication.LazyLoad.class, LazyApplication.LazyLoad.ON)
                .put(GraphicsMode.Mode.class, GraphicsMode.Mode.NATIVE)
                .put(SQLiteMode.Mode.class, SQLiteMode.Mode.NATIVE)
                .put(ResourcesMode.Mode.class, ResourcesMode.Mode.NATIVE)
                .put(Config.class, config)
                .build();
    }

    /**
     * The native runtime (Robolectric's libandroid_runtime, fonts, hyphenation), which setUpApplicationState loads once per sandbox: a spare
     * loads it ahead (AppSpare), as zygote preloads. Its shadow pickers read the configuration, set here as the state setup sets it.
     */
    /**
     * A spare's dry run of the state setup, then Robolectric's own cleanup between two tests (tearDownApplication, resetState): what it loads and
     * initialises (the sandbox's Instrumentation, Looper and MessageQueue classes, the security providers: most of a spare-born process's setup)
     * is ready for the real one, as zygote preloads classes. The placeholder manifest has no package: no application is created.
     */
    static void preloadState(AndroidSandbox sandbox) {
        org.robolectric.internal.TestEnvironment environment = sandbox.getTestEnvironment();
        environment.setUpApplicationState("apklayer", configuration(false), new AndroidManifest(null, null, null, "apklayer.spare"));
        environment.tearDownApplication();
        environment.resetState();
    }

    static void loadNativeRuntime() {
        org.robolectric.config.ConfigurationRegistry.instance = new org.robolectric.config.ConfigurationRegistry(configuration(false).map());
        org.robolectric.nativeruntime.DefaultNativeRuntimeLoader.injectAndLoad();
    }

    /** A value of the install metadata next to the installed APK (info.properties, AppMetadata.describe); "" when there is none. */
    private static String installProperty(Path apk, String key) {
        java.util.Properties info = new java.util.Properties();
        try (java.io.Reader in = java.nio.file.Files.newBufferedReader(apk.resolveSibling("info.properties"))) { info.load(in); }
        catch (java.io.IOException notInstalled) { return ""; }
        return info.getProperty(key, "");
    }

    /**
     * AppOpsManager's static initializer asks ActivityThread.currentApplication() (getSystemAlertWindowDefault), which creates the lazy
     * application: Application.onCreate would run inside the class initializer of the first binder call (the keystore2 probe below), and
     * app threads that reach AppOpsManager then deadlock against it (Nextcloud's WorkManager holding the hub's activity manager).
     * Initialized while the sandbox hands out no application, it takes the default mode, as on a device before any app ran.
     */
    private static void initAppOpsWithoutApplication() {
        com.google.common.base.Supplier<Application> lazy = org.robolectric.util.ReflectionHelpers.getStaticField(RuntimeEnvironment.class, "applicationSupplier");
        RuntimeEnvironment.setApplicationSupplier(null);
        try {
            Class.forName("android.app.AppOpsManager");
        } catch (ClassNotFoundException e) {
            throw new IllegalStateException(e);
        } finally {
            RuntimeEnvironment.setApplicationSupplier(lazy);
        }
    }

    /** The app's ApplicationInfo names the directory of its extracted native libraries (SoLoader, ReLinker and others read it): where `apklayer install` put the arm64 ones. */
    private static void provideNativeLibraryDir() {
        String libdir = System.getProperty("apklayer.libdir");
        if (libdir == null) return;
        try {
            Object bound = org.robolectric.util.ReflectionHelpers.getField(RuntimeEnvironment.getActivityThread(), "mBoundApplication");
            android.content.pm.ApplicationInfo info = org.robolectric.util.ReflectionHelpers.getField(bound, "appInfo");
            info.nativeLibraryDir = libdir;
            info.primaryCpuAbi = HostBuild.appAbi();
            markSystem(info);
            ShadowHostPackageManager.installedPaths(info);  // its splits, before LoadedApk reads them for the app's resources
        } catch (RuntimeException notBoundYet) { /* the context path (ShadowHostContextImpl.getApplicationInfo) covers it */ }
    }

    /**
     * Android always has a primary external volume; the sandbox's current-user environment has none
     * (apps index getExternalDirs()[0], e.g. Environment.isExternalStorageManager()).
     */
    private static void provideExternalStorage() {
        android.os.Environment.UserEnvironment userEnv = new android.os.Environment.UserEnvironment(0) {
            @Override
            public java.io.File[] getExternalDirs() {
                return new java.io.File[] {android.os.Environment.getExternalStorageDirectory()};
            }
        };
        org.robolectric.util.ReflectionHelpers.setStaticField(android.os.Environment.class, "sCurrentUser", userEnv);
        if (System.getProperty("apklayer.package") != null) HostStorage.directories();
    }

    /**
     * PLAN archive D20: Robolectric creates the app's data dirs ({@code <package>-dataDir}, {@code
     * userDataDir}, {@code deviceDataDir}) in its per-run temp directory when the (lazy)
     * Application is created, and deletes them at exit. They are pre-created here as links into
     * the persistent per-app tree ({@code apklayer.data}); TempDirectory.createIfNotExists keeps
     * an existing entry, and the exit cleanup does not follow links.
     */
    private static void persistDataDirs() {
        String root = System.getProperty("apklayer.data");
        String pkg = System.getProperty("apklayer.package");
        if (root == null || pkg == null) return; // ephemeral (headless checks)
        Path temp = RuntimeEnvironment.getTempDirectory().getBasePath();
        String[][] links = {{pkg + "-dataDir", "app"}, {"userDataDir", "user"}, {"deviceDataDir", "device"}};
        try {
            for (String[] link : links) {
                Path dir = temp.resolve(link[0]);
                if (Files.exists(dir, LinkOption.NOFOLLOW_LINKS)) continue;
                Files.createSymbolicLink(dir, Files.createDirectories(Path.of(root, link[1])));
            }
            // the app's hard-coded /data/data/<pkg> ... (the links above created app/ and device/); not in the hub (HubHost): every program it starts
            // would inherit the mapping (APKLAYER_OWN_DATA), the spare and component hosts too, whose key then matches no launch
            if (!HubHost.hub) NativeLoader.mapOwnDataDirs(pkg, root);
        } catch (IOException e) {
            throw new UncheckedIOException(e);
        }
    }

    private static final java.util.concurrent.ConcurrentHashMap<String, String> stablePaths = new java.util.concurrent.ConcurrentHashMap<>();

    /**
     * A data directory of the app by its real path: Robolectric names the links persistDataDirs made in its per-run temp directory
     * (robolectric-apklayer<random>/<package>-dataDir), a path that is gone at the next launch. Apps keep absolute paths in their own
     * databases and preferences (JW Library: its MEPS database's path), as /data/user/0/<package> stays the same on Android.
     */
    static String stableDataPath(String path) {
        if (path == null || System.getProperty("apklayer.data") == null) return path;
        return androidSpelling(stablePaths.computeIfAbsent(path, p -> {
            try {
                Path temp = RuntimeEnvironment.getTempDirectory().getBasePath();
                Path dir = Path.of(p);
                return dir.startsWith(temp) && Files.exists(dir) ? dir.toRealPath().toString() : p;
            } catch (IOException | RuntimeException unknown) { return p; }
        }));
    }

    /**
     * apklayer patch: the app's own data directories under Android's names (/data/user/0/<package>, /data/user_de/0/<package>) once the path layer maps
     * them (NativeLoader.mapOwnDataDirs: an app process that knows its package, never the hub), as getDataDir and ApplicationInfo.dataDir read on a
     * device. The host path of the same directory (root/app, root/device) stayed in every path the app built from getFilesDir(): Unity, ACE and
     * others walk it and see /home and the user's name. Not mapped (the hub, a spare before its package): the real path, as before.
     */
    private static volatile String[] ownDirs;  // {real root/app, real root/device}, resolved once

    private static String androidSpelling(String path) {
        String root = System.getProperty("apklayer.data"), pkg = System.getProperty("apklayer.package");
        if (path == null || root == null || pkg == null || !NativeLoader.ownDataMapped()) return path;
        try {
            String[] dirs = ownDirs;
            if (dirs == null) ownDirs = dirs = new String[] {Path.of(root, "app").toRealPath().toString(), Path.of(root, "device").toRealPath().toString()};
            if (path.equals(dirs[0])) return "/data/user/0/" + pkg;
            if (path.equals(dirs[1])) return "/data/user_de/0/" + pkg;
        } catch (IOException | RuntimeException unknown) { /* not one of the app's directories */ }
        return path;
    }

    /**
     * The ApplicationInfo an app is shown, with its installed code under Android's names (/data/app/~~Zl3q8XvKc0bYtqN2dHkP5Q==/<package>-Zl3q8XvKc0bYtqN2dHkP5Q==/base.apk, split_*.apk, lib/<abi>), which the
     * path layer maps back (bridge/native/paths.c own_apk_path). A copy: the framework's own ApplicationInfo keeps the host paths it opens resources and classes by. On (APKLAYER_APK_PATHS=host turns it off), and only in a process whose own-data mapping is set.
     */
    static android.content.pm.ApplicationInfo androidApkPaths(android.content.pm.ApplicationInfo info) {
        if (info == null || info.packageName == null || "host".equals(System.getenv("APKLAYER_APK_PATHS")) || !NativeLoader.ownDataMapped()) return info;
        String apps = System.getProperty("apklayer.apps"), pkg = System.getProperty("apklayer.package");
        if (apps == null || !info.packageName.equals(pkg) || info.sourceDir == null) return info;  // sourceDir may be Android's already (PackageManager's copy): nativeLibraryDir still gets set
        if (info.nativeLibraryDir != null && info.nativeLibraryDir.startsWith("/data/app/")) return info;
        String dir = "/data/app/~~Zl3q8XvKc0bYtqN2dHkP5Q==/" + pkg + "-Zl3q8XvKc0bYtqN2dHkP5Q==";
        android.content.pm.ApplicationInfo copy = new android.content.pm.ApplicationInfo(info);
        copy.sourceDir = copy.publicSourceDir = dir + "/base.apk";
        if (info.splitSourceDirs != null) {
            copy.splitSourceDirs = java.util.Arrays.stream(info.splitSourceDirs).map(f -> dir + "/" + new java.io.File(f).getName()).toArray(String[]::new);
            copy.splitPublicSourceDirs = copy.splitSourceDirs;
        }
        copy.nativeLibraryDir = dir + "/lib/" + switch (HostBuild.appAbi()) { case "arm64-v8a" -> "arm64"; case "armeabi-v7a" -> "arm"; default -> "x86_64"; };
        return copy;
    }

    /** The data directories an ApplicationInfo of the app names, by their real paths (stableDataPath). */
    static void stableDataDirs(android.content.pm.ApplicationInfo info) {
        if (info == null) return;
        info.dataDir = stableDataPath(info.dataDir);
        info.credentialProtectedDataDir = stableDataPath(info.credentialProtectedDataDir);
        info.deviceProtectedDataDir = stableDataPath(info.deviceProtectedDataDir);
    }

    /** A system app's own ApplicationInfo carries FLAG_SYSTEM (`apklayer install --system`, passed as -Dapklayer.system), as other apps see it from the hub. */
    static void markSystem(android.content.pm.ApplicationInfo info) {
        if (info != null && Boolean.getBoolean("apklayer.system")) info.flags |= android.content.pm.ApplicationInfo.FLAG_SYSTEM;
    }

    /** Every Android device has the package "android" (the framework); androidx.media and others look it up. */
    static void installSystemPackage(Application app) {
        // ShadowSigningInfo parcels the signers its own way and sets SigningInfo.CREATOR to its reader only when it writes: a JVM that reads a SigningInfo before it
        // ever wrote one (a credential provider's request, an activity's intent extras) read the real format and lost the signers and the rest of the parcel
        org.robolectric.util.ReflectionHelpers.setStaticField(android.content.pm.SigningInfo.class, "CREATOR", org.robolectric.shadows.ShadowSigningInfo.CREATOR);
        android.content.pm.PackageInfo info = new android.content.pm.PackageInfo();
        info.packageName = "android";
        android.content.pm.Signature[] platformCert = HostCertificate.signatures();
        info.signatures = platformCert;
        info.signingInfo = new android.content.pm.SigningInfo(new android.content.pm.SigningDetails(platformCert, 2, new android.util.ArraySet<>(), null));
        info.applicationInfo = new android.content.pm.ApplicationInfo();
        info.applicationInfo.packageName = "android";
        info.applicationInfo.flags = android.content.pm.ApplicationInfo.FLAG_SYSTEM;
        info.applicationInfo.uid = android.os.Process.SYSTEM_UID;  // a provider checks that a caller naming "android" is uid 1000 (the hub, HubBootSettings)
        org.robolectric.shadows.ShadowPackageManager pm = Shadow.extract(app.getPackageManager());
        pm.installPackage(info);
        // the app's own package carries its APK's certificate (apps compare their own and callers' signing certificates)
        android.content.pm.PackageInfo own = pm.getInternalMutablePackageInfo(app.getPackageName());
        if (own != null) {
            markSystem(own.applicationInfo);
            long[] times = HubPackages.installTimes(own.applicationInfo == null ? null : own.applicationInfo.sourceDir);
            if (own.firstInstallTime == 0) { own.firstInstallTime = times[0]; own.lastUpdateTime = times[1]; }
            android.content.pm.Signature[] ownCert = HostCertificate.of(own.packageName);
            if (own.signatures == null) own.signatures = HostCertificate.legacy(HostCertificate.details(own.packageName));
            if (own.signingInfo == null) own.signingInfo = new android.content.pm.SigningInfo(new android.content.pm.SigningDetails(ownCert, 2, new android.util.ArraySet<>(), null));
        }
    }

    /**
     * Android creates the ContentProviders the manifest declares for a process (highest initOrder first) before Application.onCreate, in each process
     * of the app (ActivityManagerService.generateApplicationProvidersLocked: the provider's process name, or multiprocess); libraries like androidx.startup
     * (WorkManager, emoji2, ProcessLifecycleOwner) initialise through them. Here the package's process hosts all of them (the hub sends every provider
     * of the package there: MediaProvider's "android.process.media" too); a service's process of its own (HostProcessName) hosts only its own and the
     * multiprocess ones, an isolated process (android:isolatedProcess) none.
     */
    static void installProviders(Application app) {
        // the package's process, a service's own (an isolated instance: apklayer.isolated; its process name from HostProcessName, if it has one), or an
        // activity's android:process (HostProcessName.windowProcess)
        String process = System.getProperty("apklayer.isolated") == null ? HostProcessName.windowProcess() : System.getProperty("apklayer.processname", "");
        try {
            if (!HostProcessName.isolated) HostOpenedFiles.register(app);  // the host files opened with this app (`apklayer open`)
            android.content.pm.ProviderInfo[] providers = app.getPackageManager()
                    .getPackageInfo(app.getPackageName(), android.content.pm.PackageManager.GET_PROVIDERS).providers;
            if (providers == null || HostProcessName.isolated) return;
            java.util.Arrays.sort(providers, java.util.Comparator.comparingInt((android.content.pm.ProviderInfo p) -> p.initOrder).reversed());
            for (android.content.pm.ProviderInfo info : providers) {
                if (process != null && !info.multiprocess && !process.equals(info.processName)) continue;
                try {
                    // as ContentProviderController.create, but attached to the Application itself: ActivityThread.installProvider gives a provider of the
                    // app's own package mInitialApplication (apps cast getContext() to their Application class), Robolectric its base ContextImpl
                    Class<? extends android.content.ContentProvider> cls = Class.forName(info.name).asSubclass(android.content.ContentProvider.class);
                    android.content.ContentProvider provider = AppFactory.provider(cls);
                    if (provider == null) provider = cls.getDeclaredConstructor().newInstance();
                    app.getPackageManager().setComponentEnabledSetting(new android.content.ComponentName(app, info.name),
                            PackageManager.COMPONENT_ENABLED_STATE_ENABLED, 0);
                    // registered before attach: a provider reading its own authority in onCreate (SettingsProvider) must get itself, not a second
                    // instance the resolver makes on the spot, which Settings' cache then keeps (a first start's boot settings went to it)
                    for (String authority : info.authority.split(";")) org.robolectric.shadows.ShadowContentResolver.registerProviderInternal(authority, provider);
                    provider.attachInfo(app, info);
                    for (String authority : info.authority.split(";")) HubEndpoint.INSTALLED.put(authority, provider);
                } catch (ReflectiveOperationException | RuntimeException | LinkageError e) {
                    for (String authority : info.authority.split(";")) org.robolectric.shadows.ShadowContentResolver.registerProviderInternal(authority, null);
                    System.out.println("[apklayer] provider " + info.name + " not started: " + e);
                }
            }
        } catch (android.content.pm.PackageManager.NameNotFoundException e) {
            throw new IllegalStateException(e);
        }
    }

    /** Settings.Secure.ANDROID_ID: a stable 64-bit id per app and desktop user (Jellyfin's SDK asserts it is there). */
    static void androidId(Application app) {
        android.content.ContentResolver resolver = app.getContentResolver();
        if (android.provider.Settings.Secure.getString(resolver, android.provider.Settings.Secure.ANDROID_ID) != null) return;
        String seed = app.getPackageName() + System.getProperty("user.name", "") + System.getProperty("user.home", "");
        android.provider.Settings.Secure.putString(resolver, android.provider.Settings.Secure.ANDROID_ID, String.format("%016x", seed.hashCode() * 0x9E3779B97F4A7C15L));
    }

    /** As ActivityThread.handleBindApplication: Process.setArgV0(processName) before any of the app's code runs (its Application class,
     *  attachBaseContext, static initializers, the libraries they load). Native code reads /proc/self/cmdline that early: Tencent ACE (PGR)
     *  read the JVM's command line there, took it for a host app's package and probed a virtual container's paths. startRuntime names the
     *  process again (the same name). */
    static void nameProcessEarly() {
        String pkg = System.getProperty("apklayer.package");
        if (pkg != null) NativeLoader.nameProcess(System.getProperty("apklayer.processname", pkg));
    }

    static void startRuntime(Application app) {
        // as ActivityThread.handleBindApplication: Process.setArgV0(processName); a secondary process has its own name (HostProcessName)
        NativeLoader.nameProcess(System.getProperty("apklayer.processname", app.getPackageName()));
        NativeLoader.killIfExitStalls();
        if (Boolean.getBoolean("apklayer.logcat")) for (String name : new String[] {"alarm", "jobscheduler", "notification", "connectivity"}) System.out.println("[apklayer] service " + name + " = " + app.getSystemService(name));
        HostContentService.install(); StartTrace.mark("runtime: HostContentService");
        HostVirtualDisplays.install();  // DisplayManager.createVirtualDisplay makes a SurfaceFlinger virtual display into the app's Surface
        HostNetwork.install(app); StartTrace.mark("runtime: HostNetwork");
        HostBattery.install(app); StartTrace.mark("runtime: HostBattery");
        // no doze on the desktop: an app is never held back by battery optimization
        org.robolectric.Shadows.shadowOf((android.os.PowerManager) app.getSystemService(android.content.Context.POWER_SERVICE)).setIgnoringBatteryOptimizations(app.getPackageName(), true);
        if ((app.getApplicationInfo().flags & android.content.pm.ApplicationInfo.FLAG_SYSTEM) != 0) {
            HostIconMask.install(app);
            // Settings entries that lead nowhere here, hidden by the device's own switches: Wallpaper (the desktop's; its picker activity disabled)
            // and "Unused apps" (no permission controller hibernates apps: app_hibernation's flag). Settings only: others may not write either
            if (app.getPackageName().equals("com.android.settings")) {
                app.getPackageManager().setComponentEnabledSetting(new android.content.ComponentName(app, "com.android.settings.Settings$WallpaperSettingsActivity"),
                        PackageManager.COMPONENT_ENABLED_STATE_DISABLED, PackageManager.DONT_KILL_APP);
                android.provider.DeviceConfig.setProperty("app_hibernation", "app_hibernation_enabled", "false", false);
                // no screen saver is shipped: off, or Settings' Display page reads "On / null"
                android.provider.Settings.Secure.putInt(app.getContentResolver(), "screensaver_enabled", 0);
            }
            // Robolectric's TimeManager throws until a configuration is set (Settings' Date & time page)
            if (app.getSystemService(android.app.time.TimeManager.class) instanceof android.app.time.TimeManager time)
                time.updateTimeZoneConfiguration(new android.app.time.TimeZoneConfiguration.Builder().setAutoDetectionEnabled(true).setGeoDetectionEnabled(false)
                        .setNotificationsEnabled(true).setTimeZoneOffsetChangeNotificationsEnabled(true).build());
        }
        HostStorage.install(app); StartTrace.mark("runtime: HostStorage");
        HostProviders.install(app);  // Android's security providers and TLS (Conscrypt); without it HostTrust's host-aware default trust manager (Chromium, X509TrustManagerExtensions)
        StartTrace.mark("runtime: HostProviders");
        HostLocation.install(app); StartTrace.mark("runtime: HostLocation");
        HostSystemConfig.cached().apply(app);  // features, privileged-permission allowlist and default grants of the build StartTrace.mark("runtime: system config");

        // Simulator.start(): real draws and animations, a paused Choreographer driven by the loop.
        ShadowView.setUseRealViewAnimations(true);
        ShadowView.setUseRealDrawTraversals(true);
        ShadowChoreographer.setPaused(true);
        ShadowChoreographer.setFrameDelay(Duration.ofMillis(15));
        ShadowLog.setCaptureLogsEnabled(false);
        if (Boolean.getBoolean("apklayer.logcat")) ShadowLog.stream = System.out; // debug: the app's android.util.Log lines
        NativeMedia.ensureInitialized(); StartTrace.mark("runtime: NativeMedia");
    }

    private AppEnvironment() {}
}
