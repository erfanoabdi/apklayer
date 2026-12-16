package apklayer.host;

import java.io.FileDescriptor;
import java.io.PrintWriter;
import java.util.Arrays;
import java.util.List;

/**
 * `apklayer ui <command> <package> ...` in the hub: the CLI calls the hub's dump with {"ui", package, command, arguments...} (servicetool dump
 * apklayer.instance, cli/ui.cpp), the hub hands the command and the dump's fd to the package's window process (ENDPOINT_UI, HostUiAutomation),
 * which writes its text answer there itself: a dump of any size, no binder reply limit (about 1 MB). Same Linux user only, as RELAUNCH. A
 * failure is one line starting "ERROR: " (the CLI's exit status), also for a bad argument the hub reads (Binder.doDump would print a stack).
 */
final class HubUi {
    private HubUi() {}

    static void dump(HubDirectory directory, int callerPid, FileDescriptor fd, PrintWriter out, String[] args) {
        try { run(directory, callerPid, fd, out, args); }
        catch (RuntimeException failure) { out.println("ERROR: " + failure); }
    }

    private static void run(HubDirectory directory, int callerPid, FileDescriptor fd, PrintWriter out, String[] args) {
        if (!HubDirectory.sameUser(callerPid)) { out.println("ERROR: a caller of another user"); return; }
        if (args == null || args.length < 3 || !args[0].equals("ui")) { out.println("ERROR: usage: ui <package> <command> [arguments]"); return; }
        String name = args[1];
        List<String> command = Arrays.asList(args).subList(2, args.length);
        // apklayer patch: a process name (pkg:proc, what the CLI's window check takes) is the peer key pkg#pkg:proc
        String key = name.indexOf(':') > 0 && name.indexOf('#') < 0 ? name.substring(0, name.indexOf(':')) + "#" + name : name;
        HubDirectory.Peer target = directory.windowPeer(key);
        if (target == null) target = directory.windowPeer(name);
        if (target == null && command.get(0).equals("wait")) target = awaitWindow(directory, name, timeout(command));  // a CI job waits for its app's first screen
        if (target == null) { out.println("ERROR: " + name + " shows no window in this instance (apklayer run " + name + ")"); return; }
        try {
            HubProtocol.<Void>call(target.endpoint(), HubProtocol.ENDPOINT, HubProtocol.ENDPOINT_UI, request -> { request.writeStringList(command); request.writeFileDescriptor(fd); }, reply -> null);
        } catch (RuntimeException failure) {
            out.println("ERROR: " + name + " did not answer: " + failure.getMessage());
        }
    }

    private static long timeout(List<String> command) {
        return command.size() > 1 && command.get(1).startsWith("timeout=") ? Long.parseLong(command.get(1).substring(8)) : HostUiAutomation.DEFAULT_WAIT_MS;
    }

    private static HubDirectory.Peer awaitWindow(HubDirectory directory, String name, long ms) {
        long deadline = System.nanoTime() + ms * 1_000_000L;
        for (HubDirectory.Peer peer; System.nanoTime() < deadline; ) {
            if ((peer = directory.windowPeer(name)) != null) return peer;
            try { Thread.sleep(HostUiAutomation.POLL_MS); } catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); return null; }
        }
        return null;
    }
}
