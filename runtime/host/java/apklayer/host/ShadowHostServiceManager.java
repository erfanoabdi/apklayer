package apklayer.host;

import android.os.IBinder;
import android.os.IInterface;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.lang.reflect.Proxy;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowServiceManager;
import org.robolectric.util.ReflectionHelpers;

/**
 * Robolectric's services of type NULL_PROXY / DEEP_PROXY answer every call with null/0: apps then "run but do not work". The binder handed out
 * for such a service gets a wrapper attached that reports the first call per method (FakeLog) and then answers like the fake did.
 */
@Implements(className = "android.os.ServiceManager", isInAndroidSdk = false)
public class ShadowHostServiceManager extends ShadowServiceManager {
    private static final Set<IBinder> wrapped = ConcurrentHashMap.newKeySet();
    /** Services Robolectric has no fake for that apps take for granted (Aurora Store's onboarding reads its link handling: getSystemService returned null). */
    static {
        addBinderService(binderServices, "domain_verification", android.content.pm.verify.domain.IDomainVerificationManager.class);
        // the tree's Settings: Utils.isBandwidthControlEnabled, LockPatternUtils.isSecure (no credential: CREDENTIAL_TYPE_NONE)
        addBinderService(binderServices, "network_management", android.os.INetworkManagementService.class);
        addBinderService(binderServices, "lock_settings", com.android.internal.widget.ILockSettings.class);
        addBinderService(binderServices, "print", android.print.IPrintManager.class);  // PrintManager exists; its jobs are ShadowHostPrintManager's
        addBinderService(binderServices, "system_update", android.os.ISystemUpdateManager.class);  // Settings' System page
        addBinderService(binderServices, "deviceidle", android.os.IDeviceIdleController.class);  // Settings' app page: battery optimisation
        addBinderService(binderServices, "app_hibernation", android.apphibernation.IAppHibernationService.class);
        addBinderService(binderServices, "task_continuity", android.companion.datatransfer.continuity.ITaskContinuityManager.class);
        addBinderService(binderServices, "ecm_enhanced_confirmation", android.app.ecm.IEnhancedConfirmationManager.class);  // nothing restricted
        addBinderService(binderServices, "uri_grants", android.app.IUriGrantsManager.class);  // Settings' app storage page: no persisted grants
        addBinderService(binderServices, "webviewupdate", android.webkit.IWebViewUpdateService.class);  // Settings' app battery page asks for the default provider: none named
        addBinderService(binderServices, "people", android.app.people.IPeopleManager.class);  // Settings' Conversations page: none
        addBinderService(binderServices, "device_state", android.hardware.devicestate.IDeviceStateManager.class);  // the tree's SystemUI: DeviceStateManager
    }

    @Implementation protected static IBinder getService(String name) {
        IBinder hub = hub(name);
        IBinder found = hub != null ? hub : orNative(name, report(name, ShadowServiceManager.getService(name)));
        // cameraserver starts on use (cli/stack.cpp): the lookup above asked for it, CameraManager takes a null as "no camera service". Each wait
        // asks again, as libbinder's waitForService does each second: a cameraserver that was just ending is started by the next ask.
        for (int i = 0; found == null && i < 10 && "media.camera".equals(name) && HostCameraShadows.declared(); i++) found = RealBinder.await(name, 1000);
        return found;
    }
    @Implementation protected static IBinder checkService(String name) { IBinder hub = hub(name); return hub != null ? hub : orNative(name, report(name, ShadowServiceManager.checkService(name))); }
    @Implementation protected static IBinder waitForService(String name) throws InterruptedException { IBinder hub = hub(name); return hub != null ? hub : orNative(name, report(name, ShadowServiceManager.waitForService(name))); }

    /**
     * A name Robolectric has no service for: the one the instance's own service manager has under it (the native stack's "SurfaceFlinger", "media.audio_policy"...), as on a device.
     * Not HAL instances ("android.hardware.vibrator.IVibrator/default": SELinux keeps them from apps on a device) nor apklayer's own ("apklayer.instance": the hub's, looked up through RealBinder),
     * nor the hint service that refuses everything (libandroid's: Java's getSystemService says there is none).
     */
    private static IBinder orNative(String name, IBinder fake) {
        if (fake != null || name == null || name.indexOf('/') >= 0 || name.startsWith("apklayer.") || HubPerformanceHint.SERVICE.equals(name)) return fake;
        try { return RealBinder.lookup(name); }
        catch (Throwable noBinder) { return null; }  // a JVM without the native runtime (no kernel binder) has only Robolectric's services
    }

    /** System services the instance hub serves for every app: "account" (HubAccounts); "package" and "user" from the app's own JVM (HostPackageService). Null for the others, or when no hub is running. */
    private static IBinder hub(String name) {
        IBinder own = HostPackageService.binder(name);
        if (own != null) return own;
        if (android.content.Context.VPN_MANAGEMENT_SERVICE.equals(name)) return RealBinder.lookup(HubVpn.SERVICE);
        if ("texttospeech".equals(name)) return HostTextToSpeech.binder();  // system engines (docs/TTS.md)
        if (HubCredentials.SERVICE.equals(name)) return HostConfiguration.credentialProvider() == null ? null : RealBinder.lookup(name);  // published by the hub before READY; only with a chosen provider
        if (HubNfc.SERVICE.equals(name)) return HostNfc.present() ? RealBinder.await(name, 5000) : null;  // the hub publishes it before READY; none on a host without a source
        if (!android.content.Context.ACCOUNT_SERVICE.equals(name)) return null;
        HubClient.attachEarly();  // the accounts service knows its callers by their registration (an app may ask from attachBaseContext)
        return RealBinder.lookup(HubAccounts.SERVICE);
    }

    private static IBinder report(String name, IBinder binder) {
        if (binder == null || wrapped.contains(binder)) return binder;
        try {
            Object entry = binderServices.get(name);
            String type = entry == null ? null : String.valueOf((Object) ReflectionHelpers.getField(entry, "binderType"));
            if ("NULL_PROXY".equals(type) || "DEEP_PROXY".equals(type) || "DELEGATING_PROXY".equals(type)) {  // delegating: media_router, whose delegate leaves methods at null
                String descriptor = binder.getInterfaceDescriptor();
                IInterface fake = binder.queryLocalInterface(descriptor);
                if (fake != null && binder instanceof android.os.Binder) ((android.os.Binder) binder).attachInterface(wrap(name, fake), descriptor);
            }
        } catch (Throwable e) {
            System.out.println("[apklayer] fake report for " + name + " failed: " + e);
        }
        wrapped.add(binder);
        return binder;
    }

    private static IInterface wrap(String name, IInterface fake) {
        Set<Method> seen = ConcurrentHashMap.newKeySet();
        Class<?>[] types = fake.getClass().getInterfaces();
        String iface = types.length > 0 ? types[0].getSimpleName() : fake.getClass().getSimpleName();
        return (IInterface) Proxy.newProxyInstance(fake.getClass().getClassLoader(), types, (proxy, method, args) -> {
            if (method.getDeclaringClass() != Object.class && !method.getName().equals("asBinder") && seen.add(method)) FakeLog.hit(name, iface + "." + method.getName());
            // WindowManagerService attaches a window context (an InputMethodService, a WindowProviderService) to its display area or window token and
            // answers its configuration: null means "not attached", and an IME's initializeInternal throws on it
            if (android.content.Context.WINDOW_SERVICE.equals(name) && method.getName().startsWith("attachWindowContextTo")) {
                int display = method.getName().endsWith("ToDisplayArea") ? (Integer) args[3] : method.getName().endsWith("ToDisplayContent") ? (Integer) args[2] : android.view.Display.DEFAULT_DISPLAY;  // the display asked for
                android.content.Context context = org.robolectric.RuntimeEnvironment.getApplication();
                // another display's configuration is its own: a Presentation on a car's 160 dpi display was laid out at the phone's density
                android.view.Display other = display == android.view.Display.DEFAULT_DISPLAY ? null : context.getSystemService(android.hardware.display.DisplayManager.class).getDisplay(display);
                if (other != null) context = context.createDisplayContext(other);
                return new android.window.WindowContextInfo(new android.content.res.Configuration(context.getResources().getConfiguration()), display);
            }
            // a window context's WindowMetrics: the insets of the app's windows (bars, IME), not an empty state
            if (android.content.Context.WINDOW_SERVICE.equals(name) && method.getName().equals("getWindowInsets") && args.length == 3 && args[2] instanceof android.view.InsetsState state) {
                org.robolectric.shadows.NavigationBarInset.windowInsets(state);
                return null;
            }
            // the display's density without the user's display-size setting (getInitialDisplayDensity, getBaseDisplayDensity): the window's own, which
            // is the display's here. 0 (the fake's answer) made KuroSDK lay its login dialog out at density 0: PGR showed only the dialog's dim
            if (android.content.Context.WINDOW_SERVICE.equals(name) && (method.getName().equals("getInitialDisplayDensity") || method.getName().equals("getBaseDisplayDensity")))
                return org.robolectric.RuntimeEnvironment.getApplication().getResources().getConfiguration().densityDpi;
            // an app's own link handling (Settings' "Open by default"): its web hosts, none verified
            if ("domain_verification".equals(name) && method.getName().equals("getDomainVerificationUserState")) return HostDomainVerification.userState((String) args[0], (Integer) args[1]);
            // no screen lock set: CREDENTIAL_TYPE_NONE; the fake's 0 is no type at all (Settings' Security page threw on it)
            if ("lock_settings".equals(name) && method.getName().equals("getCredentialType")) return -1;
            // every device runs a credential manager, with or without a provider: false sent Settings' Passwords & accounts page into an upstream crash
            if ("credential".equals(name) && method.getName().equals("isServiceEnabled")) return true;
            // one empty usage report per query: BatteryStatsManager takes the first of the list (Settings' battery and app pages)
            if ("batterystats".equals(name) && method.getName().equals("getBatteryUsageStats"))
                return new java.util.ArrayList<>(java.util.List.of(new android.os.BatteryUsageStats.Builder(new String[0]).build()));
            // tethering answers through a listener, and TetheringManager waits for it (ConditionVariable.block(60 s) on the app's clock, which stands
            // while the main thread waits): Play services' main thread hung in isTetheringSupported, its providers with it, and the hub's binder threads
            // that asked them; nothing started any more. A device without tethering answers TETHER_ERROR_UNSUPPORTED (3).
            if (args != null) for (Object arg : args) if (arg instanceof android.net.IIntResultListener listener) listener.onResult(3);
            // and every registration gets its "started" first: getTetherableWifiRegexs blocked a binder thread for ever in Settings' search index query
            if (args != null) for (Object arg : args) if (arg instanceof android.net.ITetheringEventCallback callback && method.getName().equals("registerTetheringEventCallback")) {
                var started = new android.net.TetheringCallbackStartedParcel();
                started.config = emptyArrays(new android.net.TetheringConfigurationParcel());
                started.states = emptyArrays(new android.net.TetherStatesParcel());
                started.tetheredClients = new java.util.ArrayList<>();
                callback.onCallbackStarted(started);
            }
            // content capture answers through a receiver too: none answered, the main thread waited 5 s per question (Settings' Privacy page)
            if ("content_capture".equals(name) && args != null) for (Object arg : args) if (arg instanceof com.android.internal.os.IResultReceiver result) result.send(0, null);
            try {
                Object answer = method.invoke(fake, args);
                if (answer != null) return answer;
                if (method.getReturnType() == android.media.RoutingSessionInfo.class)  // the device's own route, which Settings' Sound page reads
                    return new android.media.RoutingSessionInfo.Builder("SYSTEM_SESSION", args != null && args.length > 0 && args[0] instanceof String caller ? caller : "android")
                            .addSelectedRoute("DEVICE_ROUTE").setSystemSession(true).build();
                if (method.getName().equals("retrieveSystemUpdateInfo")) return new android.os.Bundle();  // no update known
                if (method.getName().equals("getNotificationHistory")) return new android.app.NotificationHistory();  // none kept
                if (method.getName().equals("getZenModeConfig")) return new android.service.notification.ZenModeConfig();  // Settings reads its manual rule
                if (method.getReturnType() == java.util.Map.class) return new java.util.HashMap<>();  // MediaRouter2 iterates the router's system routes
                // a list is empty, not the fake's null: Play services ended iterating domain_verification's pending packages, Settings' Notifications page
                // (getConversations) and Sound page (getAudioProductStrategies) theirs
                if (method.getReturnType() == java.util.List.class) return new java.util.ArrayList<>();
                Class<?> element = method.getReturnType().getComponentType();  // and an empty array (deviceidle's power allowlist, Settings' app battery page)
                if (element != null && element != byte.class) return java.lang.reflect.Array.newInstance(element, 0);
                // a mainline module has its own jarjar'd ParceledListSlice (wifi's: Settings' Internet page)
                return method.getReturnType().getSimpleName().equals("ParceledListSlice") ? method.getReturnType().getMethod("emptyList").invoke(null) : null;
            } catch (InvocationTargetException e) {
                throw e.getCause();
            }
        });
    }

    private static <T> T emptyArrays(T parcel) throws IllegalAccessException {
        for (java.lang.reflect.Field field : parcel.getClass().getFields())
            if (field.getType().isArray() && !java.lang.reflect.Modifier.isStatic(field.getModifiers()))
                field.set(parcel, java.lang.reflect.Array.newInstance(field.getType().getComponentType(), 0));
        return parcel;
    }
}
