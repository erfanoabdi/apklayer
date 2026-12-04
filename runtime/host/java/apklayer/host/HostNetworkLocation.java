package apklayer.host;

import java.io.IOException;
import java.util.concurrent.atomic.AtomicBoolean;
import org.robolectric.shadows.LocationRequests;
import org.robolectric.shadows.ShadowLocationManager;

/**
 * The network provider's GeoClue helper (bridge/portal/geoclue.py), running only while this app asks for it: from the provider's first request to
 * its last, or after the first getLastKnownLocation until its first fix (LocationRequests, robolectric 0018). An app that never asks starts no python3
 * and no GeoClue client, and its start does not wait for one.
 * shortcut: the first getLastKnownLocation of a process that asked for nothing yet returns null; a hub-owned client with a cached fix (as HubGnss
 * for gps) would answer it.
 */
final class HostNetworkLocation {
    private HostNetworkLocation() {}

    private static final java.util.concurrent.ExecutorService THREAD = java.util.concurrent.Executors.newSingleThreadExecutor(r -> {
        Thread t = new Thread(r, "apklayer-location-network-requests");
        t.setDaemon(true);
        return t;
    });
    private static final AtomicBoolean QUERIED = new AtomicBoolean();
    private static volatile Process helper;  // written on THREAD; read by the shutdown hook
    private static boolean requested;  // THREAD only

    static void install(ShadowLocationManager shadow) {
        Runtime.getRuntime().addShutdownHook(new Thread(HostNetworkLocation::stop));
        LocationRequests.queried = () -> {  // on the app's own thread: it must not block
            if (QUERIED.compareAndSet(false, true)) THREAD.execute(() -> start(shadow));
        };
    }

    /** The provider's first request came (true) or its last one went. Called with the provider's lock held: it must not block. */
    static void requests(ShadowLocationManager shadow, boolean active) {
        THREAD.execute(() -> {
            requested = active;
            if (active) start(shadow);
            else stop();
        });
    }

    private static void start(ShadowLocationManager shadow) {
        if (helper != null && helper.isAlive()) return;
        try {
            ProcessBuilder builder = new ProcessBuilder(HostLocation.helper("geoclue.py")).redirectError(ProcessBuilder.Redirect.INHERIT);
            // the app JVM's preload and bionic library path (cli/env.cpp) are not for the host's python3: it segfaulted (exit 139) with them, so no network provider
            builder.environment().keySet().removeAll(java.util.List.of("LD_PRELOAD", "LD_LIBRARY_PATH"));
            Process started = builder.start();
            helper = started;
            HostLocation.follow(shadow, android.location.LocationManager.NETWORK_PROVIDER, started.getInputStream(), started::destroy,
                    () -> THREAD.execute(() -> { if (!requested) stop(); }));  // started for getLastKnownLocation: one fix is enough
        } catch (IOException noHelper) {
            System.out.println("[apklayer] location: network: " + noHelper.getMessage() + ", provider removed");
            shadow.removeProvider(android.location.LocationManager.NETWORK_PROVIDER);
        }
    }

    private static void stop() {
        Process running = helper;
        if (running != null) running.destroy();
        helper = null;
    }
}
