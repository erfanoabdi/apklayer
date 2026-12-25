package apklayer.host;

import android.content.pm.ProviderInfo;
import android.os.IBinder;
import java.util.List;

/** Content providers across apps: which authority lives in which package, and the real IContentProvider binder of a provider in its own process. */
final class HubProviders {
    private final HubDirectory directory;
    private final HubPackages packages;
    private final HubBroadcasts processes;
    HubProviders(HubDirectory directory, HubPackages packages, HubBroadcasts processes) { this.directory = directory; this.packages = packages; this.processes = processes; }

    List<ProviderInfo> list() { return packages.providers(); }
    List<android.content.pm.PackageParser.Provider> components() { return packages.providerComponents(); }

    /** The provider's IContentProvider binder, the provider's process started when it is not running. Null when the authority is unknown or not for this caller. */
    IBinder get(HubDirectory.Peer caller, String authority) {
        if (caller.appUid() != android.os.Process.SYSTEM_UID) HubBootSettings.awaitBoot();  // as on a device, apps see the settings the system writes at boot
        return find(caller, authority);
    }

    private IBinder find(HubDirectory.Peer caller, String authority) {
        ProviderInfo info = packages.provider(authority);
        if (info == null) return null;
        if (!info.exported && !info.packageName.equals(caller.name())) {
            System.out.println("[apklayer-hub] " + caller.name() + " cannot reach the private provider " + authority);
            throw new SecurityException("Provider " + authority + " is not exported");
        }
        // the provider's process may have just died with its death notice still to come: as ActivityManager.getContentProvider, a dead
        // process is started again (PGR asked microG's provider while microG's last process was ending, and the error ended the game)
        for (int attempt = 0; ; attempt++) {
            HubDirectory.Peer target = processes.process(info.packageName);
            if (target == null) throw new IllegalStateException("Cannot start " + info.packageName + " for provider " + authority);
            try {
                return HubProtocol.call(target.endpoint(), HubProtocol.ENDPOINT, HubProtocol.ENDPOINT_GET_PROVIDER, request -> request.writeString(authority),
                        reply -> reply.readStrongBinder());
            } catch (IllegalStateException failure) {
                if (attempt > 0 || !(failure.getCause() instanceof android.os.DeadObjectException)) throw failure;
                System.out.println("[apklayer-hub] provider " + authority + ": " + target.name() + " pid=" + target.pid() + " is gone, starting it again");
                directory.endpointDied(target);
            }
        }
    }

    /** The provider's binder for the hub itself, the instance's system (uid 1000): what system_server writes at boot (HubBootSettings). */
    IBinder system(String authority) { return find(new HubDirectory.Peer(android.os.Process.myPid(), 1000, "android", null, null, true, 1000, null, "system"), authority); }

    /**
     * Every documents provider is created, each in its process (its database too). On a data home's first boot, as a device has them running
     * before the Files app opens, one after another: all at once they starved the app being opened (Settings' first screen took over 5 s). At once
     * when a window app that manages documents registers (the Files app): DocumentsUI loads the providers' roots one
     * after another under one lock, so it waited for one process start after the other (~10 s on a phone), its window empty. The caller's own
     * package is left out: it is starting.
     */
    void createDocumentProviders(String except, boolean atOnce) {
        java.util.List<String> authorities = new java.util.ArrayList<>();
        for (android.content.pm.PackageParser.Provider provider : components()) {
            if (provider.info.packageName.equals(except)) continue;
            if (provider.intents.stream().noneMatch(filter -> filter.hasAction(android.provider.DocumentsContract.PROVIDER_INTERFACE))) continue;
            authorities.add(provider.info.authority.split(";")[0]);
        }
        for (java.util.List<String> turn : atOnce ? authorities.stream().map(java.util.List::of).toList() : java.util.List.of(authorities)) {
            Thread create = new Thread(() -> {
                for (String authority : turn) {
                    try { system(authority); }
                    catch (RuntimeException failed) { System.out.println("[apklayer-hub] documents provider " + authority + " not created: " + failed); }
                }
            }, "hub-documents");
            create.setDaemon(true);
            create.start();
        }
    }

    // ContentService calls each observer oneway: the change goes to each process in its own queue (in the order the changes came), so a slow, hung
    // or dead process holds neither the others nor the app that changed the data (the call used to wait for every running app, one after another)
    private final HubSerialQueues notifications = new HubSerialQueues("hub-notify", 20_000);  // a few MB at most for a hung process; a busy one (MediaProvider scanning) was 1000 behind in a storm
    private final java.util.concurrent.atomic.AtomicLong dropped = new java.util.concurrent.atomic.AtomicLong();

    /** A content change, told to every other app that is running: each has its own observers, registered in its ContentResolver. */
    void notifyChange(HubDirectory.Peer caller, android.net.Uri uri, int flags) {
        for (HubDirectory.Peer peer : directory.peersExcept(caller)) {
            Runnable tell = () -> {
                if (directory.peerByPid(peer.pid()) != peer) return;  // it ended while its changes waited (its death notice came): the rest go nowhere
                try {
                    HubProtocol.call(peer.endpoint(), HubProtocol.ENDPOINT, HubProtocol.ENDPOINT_NOTIFY, request -> { request.writeTypedObject(uri, 0); request.writeInt(flags); }, reply -> null);
                } catch (RuntimeException gone) {
                    System.out.println("[apklayer-hub] cannot notify " + peer.name() + ": " + gone);
                    if (gone.getCause() instanceof android.os.DeadObjectException) directory.endpointDied(peer);  // as find(): gone before its death notice
                }
            };
            if (!notifications.execute(peer.pid(), tell) && dropped.getAndIncrement() % 1000 == 0)
                System.out.println("[apklayer-hub] " + peer.name() + " pid=" + peer.pid() + " is 20000 content changes behind: " + uri + " dropped (" + dropped.get() + " so far)");
        }
    }

    private record Grant(String target, android.net.Uri uri, int mode) {}
    private final java.util.List<Grant> grants = new java.util.concurrent.CopyOnWriteArrayList<>();

    /** grantUriPermission / revokeUriPermission: only the app that owns the uri's provider may (the target null means every app, for revoke). */
    void grant(HubDirectory.Peer caller, String target, android.net.Uri uri, int mode, boolean revoke) {
        ProviderInfo info = uri.getAuthority() == null ? null : packages.provider(uri.getAuthority());
        if (info == null) {  // as UriGrantsManagerService: "No content provider found for permission check", nothing granted, no exception (Play services' AppDoctor)
            System.out.println("[apklayer-hub] no content provider found for the grant of " + uri + " by " + caller.name());
            return;
        }
        // grant: also an app that holds a grant itself or the provider's permission (NewPipe re-grants itself the tree DocumentsUI handed it); revoke: the owner only
        if (!info.packageName.equals(caller.name()) && (revoke || !mayHandOut(caller, info, uri, mode)))
            throw new SecurityException(caller.name() + " does not own the provider of " + uri);
        if (revoke) grants.removeIf(g -> (target == null || g.target.equals(target)) && covers(uri, g.uri, true));
        else grants.add(new Grant(target, uri, mode));
    }

    /**
     * What the activity manager does when an intent carries FLAG_GRANT_READ/WRITE_URI_PERMISSION: the target app gets a grant on each content uri of the data and the
     * clip, if the sender may hand it out (it owns the provider, holds the permission the provider asks for, or holds a grant itself) and the provider allows grants.
     */
    void grantFromIntent(HubDirectory.Peer caller, android.content.Intent intent, String targetPackage) {
        int mode = intent.getFlags() & (android.content.Intent.FLAG_GRANT_READ_URI_PERMISSION | android.content.Intent.FLAG_GRANT_WRITE_URI_PERMISSION);
        if (mode == 0 || targetPackage.equals(caller.name())) return;
        java.util.List<android.net.Uri> uris = new java.util.ArrayList<>();
        if (intent.getData() != null) uris.add(intent.getData());
        android.content.ClipData clip = intent.getClipData();
        for (int i = 0; clip != null && i < clip.getItemCount(); i++) if (clip.getItemAt(i).getUri() != null) uris.add(clip.getItemAt(i).getUri());
        for (android.net.Uri uri : uris) {
            ProviderInfo info = "content".equals(uri.getScheme()) && uri.getAuthority() != null ? packages.provider(uri.getAuthority()) : null;
            if (info == null || !info.grantUriPermissions) continue;
            boolean read = (mode & 1) != 0, write = (mode & 2) != 0;
            if (!info.packageName.equals(caller.name()) && !mayHandOut(caller, info, uri, mode)) { System.out.println("[apklayer-hub] " + caller.name() + " may not grant " + uri); continue; }
            int bits = (read ? 1 : 0) | (write ? 2 : 0) | ((intent.getFlags() & android.content.Intent.FLAG_GRANT_PREFIX_URI_PERMISSION) != 0 ? 0x80 : 0);
            grants.add(new Grant(targetPackage, uri, bits));
        }
    }

    /** Whether a caller that does not own the provider may hand out the uri: for each mode bit it holds a grant or the permission the provider asks for. */
    private boolean mayHandOut(HubDirectory.Peer caller, ProviderInfo info, android.net.Uri uri, int mode) {
        boolean read = (mode & 1) != 0, write = (mode & 2) != 0;
        return (read || write) && (!read || granted(caller.name(), uri, 1) || info.readPermission == null || packages.holds(caller.name(), info.readPermission))
                && (!write || granted(caller.name(), uri, 2) || info.writePermission == null || packages.holds(caller.name(), info.writePermission));
    }

    private static boolean covers(android.net.Uri granted, android.net.Uri wanted, boolean prefix) {
        return granted.equals(wanted) || (prefix && granted.getAuthority().equals(wanted.getAuthority()) && wanted.getPath() != null && granted.getPath() != null && wanted.getPath().startsWith(granted.getPath()));
    }

    /** Whether the package holds a grant on the uri for the mode (1 read, 2 write; a grant made with FLAG_GRANT_PREFIX_URI_PERMISSION (0x80) covers the paths below it). */
    boolean granted(String pkg, android.net.Uri uri, int mode) {
        for (Grant g : grants) if (g.target.equals(pkg) && (g.mode & mode) == mode && covers(g.uri, uri, (g.mode & 0x80) != 0)) return true;
        return false;
    }

    /**
     * Whether another app's caller holds the permission: what a provider or service asks about its binder caller. A synchronous call names the caller by the
     * kernel's pid (a process registered with the hub); a oneway one has none (pid 0, or -1 in an AttributionSource) and names it by the uid its request header
     * carried (ShadowHostRealParcel), which must be the uid of a running app or the hub's own (system_server's 1000: it holds every permission, and its
     * oneway calls to an authenticator are checked for ACCOUNT_MANAGER).
     * Limit: that header is the runtime's (an app's Java code cannot set it through the framework) but a process writing raw binder parcels could claim
     * another running app's uid: every app JVM is the same Linux uid, which also lets one read another's files, so the kernel's sender uid is the boundary only
     * with per-app Linux uids (the per-app sandbox, docs/history/PLAN-2026-11-10.md).
     */
    int check(int pid, int uid, String permission) {
        if (system(pid, uid)) return 0;
        HubDirectory.Peer peer = caller(pid, uid);
        return peer != null && packages.holds(peer.name(), permission) ? 0 : -1;
    }

    /** checkUriPermission(uri, pid, uid, mode) about another app's caller, named as for check: whether it holds a grant on the uri. */
    int checkUri(int pid, int uid, android.net.Uri uri, int mode) {
        if (system(pid, uid)) return 0;
        HubDirectory.Peer peer = caller(pid, uid);
        return peer != null && granted(peer.name(), uri, mode) ? 0 : -1;
    }

    private static boolean system(int pid, int uid) { return pid == android.os.Process.myPid() || (pid <= 0 && uid == android.os.Process.SYSTEM_UID); }
    private HubDirectory.Peer caller(int pid, int uid) { return pid > 0 ? directory.peerByPid(pid) : directory.peerByUid(uid); }
}
