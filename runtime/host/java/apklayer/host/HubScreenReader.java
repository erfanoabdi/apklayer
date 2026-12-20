package apklayer.host;

import java.io.IOException;
import java.util.HashMap;
import java.util.Map;

/**
 * A desktop screen reader (Orca) is on (org.a11y.Status ScreenReaderEnabled, HubHostSettings "screenReader"): while it is, every app of the instance
 * that shows a window has a bridge/portal/atspi.py helper exporting its tree on the accessibility bus; when it is switched off the helpers end.
 * A thread scans the instance's window processes once a second (a new app gets its helper within that); a helper whose app ended is ended too.
 */
final class HubScreenReader {
    private final HubDirectory directory;
    private final Map<String, Process> helpers = new HashMap<>();
    private Thread scanner;

    HubScreenReader(HubDirectory directory) { this.directory = directory; }

    synchronized void enable(boolean on) {
        if (on == (scanner != null)) return;
        if (!on) {
            scanner.interrupt();
            scanner = null;
            helpers.values().forEach(Process::destroy);
            helpers.clear();
            System.out.println("[apklayer-hub] screen reader off: atspi helpers ended");
            return;
        }
        System.out.println("[apklayer-hub] screen reader on: atspi helpers for the apps' windows");
        Thread mine = Thread.ofPlatform().daemon().name("hub-screen-reader").unstarted(this::scan);
        scanner = mine;
        mine.start();
    }

    private void scan() {
        while (!Thread.currentThread().isInterrupted()) {
            Map<String, Boolean> shown = new HashMap<>();
            for (HubDirectory.Peer peer : directory.peersExcept(null)) if (!peer.headless() && peer.instance() == null) shown.put(peer.name(), true);
            synchronized (this) {
                if (scanner != Thread.currentThread()) return;
                helpers.entrySet().removeIf(e -> {
                    boolean gone = !shown.containsKey(e.getKey()) || !e.getValue().isAlive();
                    if (gone) e.getValue().destroy();
                    return gone;
                });
                for (String name : shown.keySet()) if (!helpers.containsKey(name)) start(name);
            }
            try { Thread.sleep(1000); } catch (InterruptedException ended) { return; }
        }
    }

    private void start(String name) {
        try {
            ProcessBuilder builder = new ProcessBuilder(HostLocation.helper("atspi.py", "--auto", name)).redirectErrorStream(true).redirectOutput(ProcessBuilder.Redirect.DISCARD);
            if (System.getenv("DBUS_SESSION_BUS_ADDRESS") == null && System.getenv("XDG_RUNTIME_DIR") != null)
                builder.environment().put("DBUS_SESSION_BUS_ADDRESS", "unix:path=" + System.getenv("XDG_RUNTIME_DIR") + "/bus");
            builder.environment().put("APKLAYER_CLI", System.getProperty("apklayer.cli", ""));
            helpers.put(name, builder.start());
            System.out.println("[apklayer-hub] atspi helper for " + name);
        } catch (IOException noPython) {
            System.out.println("[apklayer-hub] atspi helper for " + name + " not started: " + noPython.getMessage());
        }
    }
}
