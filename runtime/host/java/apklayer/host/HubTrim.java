package apklayer.host;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.stream.Collectors;

/**
 * Whether a component host may end, as ActivityManagerService's process priorities decide it: a bound service keeps its process only as much as its
 * client is kept. A host with nothing of its own (ComponentHost.status) may still be bound; the hub follows its bindings to the clients: a window, the
 * system or a client with a reason of its own keeps it. Otherwise it and its clients, which only each other or nothing keeps (Play Store's main and
 * ":background" process bind each other), end together: their bindings are removed first, so that no auto-create binding starts them again.
 */
final class HubTrim {
    /** A process's answer: a reason of its own to stay; a foreground service (its app is in the foreground); services started in the background. */
    static final int NEEDED = 1, FOREGROUND = 2, STARTED = 4;

    private final HubDirectory directory;
    HubTrim(HubDirectory directory) { this.directory = directory; }

    /** One decision at a time: two hosts of a cycle ask each other. */
    synchronized boolean mayEnd(HubDirectory.Peer asking, int status) {
        if (!asking.headless() || (status & NEEDED) != 0) return false;
        Map<HubDirectory.Peer, Integer> unneeded = new LinkedHashMap<>();
        unneeded.put(asking, status);
        List<HubDirectory.Peer> follow = new ArrayList<>(List.of(asking));
        for (int i = 0; i < follow.size(); i++) {
            HubDirectory.Peer one = follow.get(i);
            // services of an app in the foreground are not stopped (ActiveServices.stopInBackgroundLocked acts on an idle uid)
            if ((unneeded.get(one) & STARTED) != 0 && foreground(one)) return false;
            for (HubDirectory.Peer client : directory.bindings().clients(one)) {
                if (client.pid() <= 0 || client.pid() == android.os.Process.myPid() || !client.headless()) return false;  // the system, or a window
                if (unneeded.containsKey(client) || directory.peerByPid(client.pid()) == null) continue;
                Integer answer = ask(client);
                if (answer == null) continue;
                if ((answer & NEEDED) != 0) return false;
                unneeded.put(client, answer);
                follow.add(client);
            }
        }
        var pids = unneeded.keySet().stream().map(HubDirectory.Peer::pid).collect(Collectors.toSet());
        directory.bindings().drop(pids);
        directory.forgetStarted(pids);  // stopped for being in the background: no sticky restart
        for (HubDirectory.Peer other : follow.subList(1, follow.size())) {
            System.out.println("[apklayer-hub] ending " + HubDirectory.key(other) + " pid=" + other.pid() + ": bound only among unneeded processes");
            try { HubProtocol.call(other.endpoint(), HubProtocol.ENDPOINT, HubProtocol.ENDPOINT_END, request -> {}, reply -> null); }
            catch (IllegalStateException gone) { /* it ended meanwhile */ }
        }
        return true;
    }

    /** A window of the app is up, or another of its processes runs a foreground service. */
    private boolean foreground(HubDirectory.Peer one) {
        if (directory.windowsUp(one.name())) return true;
        for (HubDirectory.Peer other : directory.peersExcept(one)) {
            if (!other.name().equals(one.name()) || !other.headless() || other.pid() == android.os.Process.myPid()) continue;
            Integer answer = ask(other);
            if (answer != null && (answer & FOREGROUND) != 0) return true;
        }
        return false;
    }

    private static Integer ask(HubDirectory.Peer peer) {
        try { return HubProtocol.call(peer.endpoint(), HubProtocol.ENDPOINT, HubProtocol.ENDPOINT_STATUS, request -> {}, reply -> reply.readInt()); }
        catch (IllegalStateException gone) { return null; }  // it ended meanwhile
    }
}
