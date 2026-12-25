package apklayer.host;

import android.app.Activity;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.content.pm.PackageParser;
import android.net.Uri;
import android.os.IBinder;
import android.os.ParcelFileDescriptor;
import android.os.ResultReceiver;
import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.StandardOpenOption;
import java.nio.file.attribute.BasicFileAttributes;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Properties;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

import static android.content.pm.PackageInstaller.SessionParams.MODE_FULL_INSTALL;
import static android.content.pm.PackageInstaller.SessionParams.MODE_INHERIT_EXISTING;

/**
 * The instance's package installer, the part PackageInstallerService and the PackageInstaller app play on a phone. A committed session's APKs (written
 * into the hub's session, HubInstallSessions, by the app's PackageInstaller: ShadowHostPackageInstaller) are installed by the host's own `apklayer install` (conversion, verification,
 * signature and version checks: cli/apps.cpp), then every running app's package manager learns the change and PACKAGE_ADDED/REPLACED/REMOVED go out.
 * As on Android: an installer that does not hold INSTALL_PACKAGES / DELETE_PACKAGES never installs or removes silently. Its commit answers
 * STATUS_PENDING_USER_ACTION with a confirmation intent; when the installer starts it the hub asks the person (HubInstallDialog), first whether this
 * installer may install apps at all (the per-source "install unknown apps" setting, kept in the instance), then about the package itself.
 */
final class HubInstaller {
    /** Extra of the confirmation intent: which pending request the installer's startActivity confirms. */
    static final String CONFIRM = "apklayer.installer.confirm";
    private static final String INSTALL_PACKAGES = "android.permission.INSTALL_PACKAGES", DELETE_PACKAGES = "android.permission.DELETE_PACKAGES",
            REQUEST_INSTALL = "android.permission.REQUEST_INSTALL_PACKAGES", REQUEST_DELETE = "android.permission.REQUEST_DELETE_PACKAGES";

    private enum Kind { INSTALL, PREAPPROVE, UNINSTALL }
    private record Request(Kind kind, String installer, int sessionId, String pkg, String label, Path staged, IBinder status, int mode) {}

    private final HubDirectory directory;
    private final HubPackages packages;
    private final HubPendingIntents pendingIntents;
    private final Path staging, sources;
    private final Map<String, Request> pending = new HashMap<>();
    private final HubInstallSessions sessions;
    private final ExecutorService queue = Executors.newSingleThreadExecutor(run -> { Thread t = new Thread(run, "hub-installer"); t.setDaemon(true); return t; });
    private final AtomicInteger busy = new AtomicInteger(), tokens = new AtomicInteger();

    HubInstaller(HubDirectory directory, HubPackages packages, HubPendingIntents pendingIntents, Path instanceData) {
        this.directory = directory; this.packages = packages; this.pendingIntents = pendingIntents;
        staging = instanceData.resolve("install-staging"); sources = instanceData.resolve("install-sources");
        delete(staging);  // what an earlier hub left staged when it ended mid-install
        sessions = new HubInstallSessions(instanceData, this);
    }

    HubInstallSessions sessions() { return sessions; }

    /** An install or a question is in progress (the hub stays up for it). */
    boolean busy() { return busy.get() > 0; }

    /** A legacy install intent (the installer's activity is the confirmation): the APK is copied out of what the app opened. */
    void commit(HubDirectory.Peer caller, List<String> names, List<ParcelFileDescriptor> files, IBinder status) throws IOException {
        Path dir = Files.createDirectories(staging.resolve(caller.name() + "-0-" + tokens.incrementAndGet()));
        for (int i = 0; i < files.size(); i++) {
            try (var in = new ParcelFileDescriptor.AutoCloseInputStream(files.get(i))) {
                String name = names.get(i).replaceAll("[^A-Za-z0-9_.-]", "_");
                Files.copy(in, dir.resolve(i + "-" + (name.endsWith(".apk") ? name : name + ".apk")));
            }
        }
        staged(caller, 0, null, null, null, MODE_FULL_INSTALL, dir, status, true);
    }

    /** A committed session goes away with its final status. */
    void commitSession(HubDirectory.Peer caller, int sessionId, String expected, String label, String approved, int mode, Path session, IBinder status) {
        staged(caller, sessionId, expected, label, approved, mode, session, status, false);
    }

    private void staged(HubDirectory.Peer caller, int sessionId, String expected, String label, String approved, int mode, Path dir, IBinder status, boolean now) {
        String pkg = expected;
        List<Path> apks;
        String invalid = "INSTALL_FAILED_INVALID_APK: ";
        try {
            apks = HubInstallSessions.apks(dir);
            if (mode == MODE_INHERIT_EXISTING) {
                for (Path apk : apks) {
                    PackageParser.ApkLite lite = PackageParser.parseApkLite(apk.toFile(), 0);
                    if (pkg == null) pkg = lite.packageName;
                    if (!pkg.equals(lite.packageName)) throw new IOException("The session is for " + pkg + ", found " + lite.packageName);
                }
                if (apks.isEmpty() && HubInstallSessions.removedSplits(dir).isEmpty()) throw new IOException("No APKs or split removals");
            } else {
                pkg = null;
                for (Path apk : apks) {
                    PackageParser.ApkLite lite = PackageParser.parseApkLite(apk.toFile(), 0);
                    if (lite.splitName == null) pkg = lite.packageName;
                }
                if (pkg == null) throw new IOException("No base APK among " + apks);
                if (expected != null && !expected.equals(pkg)) {
                    invalid = "INSTALL_FAILED_PACKAGE_CHANGED: ";
                    throw new IOException("the session is for " + expected);
                }
            }
            if (pkg == null) throw new IOException("No target package");
        } catch (PackageParser.PackageParserException | RuntimeException unreadable) {
            finish(dir, status, sessionId, pkg, PackageInstaller.STATUS_FAILURE_INVALID, "INSTALL_PARSE_FAILED: " + unreadable.getMessage());
            return;
        } catch (IOException unreadable) {
            finish(dir, status, sessionId, pkg, PackageInstaller.STATUS_FAILURE_INVALID, invalid + unreadable.getMessage());
            return;
        }
        String denied = mayRequest(caller.name(), REQUEST_INSTALL, 26);
        if (denied != null) { finish(dir, status, sessionId, pkg, PackageInstaller.STATUS_FAILURE, denied); return; }
        Request request = new Request(Kind.INSTALL, caller.name(), sessionId, pkg, label != null ? label : labelOf(pkg, pkg), dir, status, mode);
        boolean silent = packages.holds(caller.name(), INSTALL_PACKAGES) || pkg.equals(approved);
        System.out.println("[apklayer-hub] install of " + pkg + " committed by " + caller.name() + " (session " + sessionId + ", " + apks.size() + " APKs" + (silent ? ", no question needed" : "") + ")");
        if (silent) submit(() -> install(request));
        else if (now) submit(() -> confirmed(request));
        else askLater(request);
    }

    /** requestUserPreapproval: the person approves the package before the installer downloads it; the commit then needs no question. */
    void preapprove(HubDirectory.Peer caller, int sessionId, String pkg, String label, IBinder status) {
        if (!sessions.owns(caller.name(), sessionId)) throw new SecurityException("Caller has no access to session " + sessionId);
        String denied = mayRequest(caller.name(), REQUEST_INSTALL, 26);
        if (denied != null) { send(status, sessionId, pkg, PackageInstaller.STATUS_FAILURE, denied, null, true); return; }
        askLater(new Request(Kind.PREAPPROVE, caller.name(), sessionId, pkg, label != null ? label : labelOf(pkg, pkg), null, status, MODE_FULL_INSTALL));
    }

    void uninstall(HubDirectory.Peer caller, String pkg, IBinder status, boolean now) {
        if (packages.get(pkg) == null) { send(status, 0, pkg, PackageInstaller.STATUS_FAILURE, "DELETE_FAILED_INTERNAL_ERROR: " + pkg + " is not installed", null); return; }
        if (packages.system(pkg)) { send(status, 0, pkg, PackageInstaller.STATUS_FAILURE_BLOCKED, "DELETE_FAILED_SYSTEM_APP: " + pkg + " is part of the system", null); return; }
        String denied = mayRequest(caller.name(), REQUEST_DELETE, 28);
        if (denied != null) { send(status, 0, pkg, PackageInstaller.STATUS_FAILURE, denied, null); return; }
        Request request = new Request(Kind.UNINSTALL, caller.name(), 0, pkg, labelOf(pkg, pkg), null, status, MODE_FULL_INSTALL);
        // now: an ACTION_DELETE/UNINSTALL_PACKAGE intent, which Android's uninstaller always asks about (Settings' button holds DELETE_PACKAGES);
        // the permission spares only the PackageInstaller API's caller
        if (now) submit(() -> confirmed(request));
        else if (packages.holds(caller.name(), DELETE_PACKAGES)) submit(() -> remove(request));
        else askLater(request);
    }

    /** Settings' App info: forceStopPackage, clearApplicationUserData, deleteApplicationCacheFiles; a package may do all three to itself. */
    /** StorageStats of other apps under the sandbox: `apklayer data-size` reads what the caller's mount namespace does not hold. Two numbers per name. */
    long[] dataSizes(HubDirectory.Peer caller, String[] names) {
        if (caller == null || !packages.holds(caller.name(), "android.permission.PACKAGE_USAGE_STATS")) throw new SecurityException("app sizes need PACKAGE_USAGE_STATS");
        long[] sizes = new long[2 * names.length];
        List<String> command = new ArrayList<>(List.of(System.getProperty("apklayer.cli"), "data-size"));
        for (String name : names) if (packages.get(name) != null) command.add(name);  // installed ones: nothing else becomes a path
        if (command.size() == 2) return sizes;
        Map<String, String[]> found = new HashMap<>();
        try {
            Process measure = new ProcessBuilder(command).redirectError(ProcessBuilder.Redirect.INHERIT).start();
            for (String line : new String(measure.getInputStream().readAllBytes()).split("\n")) { String[] part = line.split(" "); if (part.length == 3) found.put(part[0], part); }
            if (measure.waitFor() != 0) System.out.println("[apklayer-hub] app sizes: data-size failed");
        } catch (IOException | InterruptedException failure) { System.out.println("[apklayer-hub] app sizes: " + failure); }
        for (int i = 0; i < names.length; i++) {
            String[] part = found.get(names[i]);
            if (part != null) { sizes[2 * i] = Long.parseLong(part[1]); sizes[2 * i + 1] = Long.parseLong(part[2]); }
        }
        return sizes;
    }

    void packageOp(HubDirectory.Peer caller, String op, String pkg, IBinder observer) {
        String permission = switch (op) {
            case "force-stop" -> "android.permission.FORCE_STOP_PACKAGES";
            case "clear-data" -> "android.permission.CLEAR_APP_USER_DATA";
            default -> "android.permission.DELETE_CACHE_FILES";
        };
        if (caller == null || !(caller.name().equals(pkg) || packages.holds(caller.name(), permission))) throw new SecurityException(op + " of " + pkg + " needs " + permission);
        submit(() -> {
            boolean done = packages.get(pkg) != null;
            if (done) {
                if (!op.equals("clear-cache")) directory.stopPackage(pkg);
                if (!op.equals("force-stop")) {
                    int[] exit = {0};
                    run(List.of(System.getProperty("apklayer.cli"), op, pkg), exit);  // this instance's (APKLAYER_INSTANCE); takes a sandboxed app's files back first
                    done = exit[0] == 0;
                }
            }
            if (observer == null) return;
            try { android.content.pm.IPackageDataObserver.Stub.asInterface(observer).onRemoveCompleted(pkg, done); }
            catch (android.os.RemoteException gone) { /* the caller cleared itself */ }
        });
    }

    /** PackageManager.canRequestPackageInstalls: the installer asks for REQUEST_INSTALL_PACKAGES and the person allowed it as a source; {@code ask}: ask now (ACTION_MANAGE_UNKNOWN_APP_SOURCES). */
    boolean source(HubDirectory.Peer caller, boolean ask) {
        if (allowed(caller.name())) return true;
        if (!ask || mayRequest(caller.name(), REQUEST_INSTALL, 0) != null) return false;
        submit(() -> allowSource(caller.name()));
        return false;
    }

    /** startActivity of a confirmation intent this hub handed out, or of one for the caller's session: true when it was one (the caller's own). */
    boolean confirm(HubDirectory.Peer caller, Intent intent, ResultReceiver resultTo) {
        String token = intent.getStringExtra(CONFIRM);
        if (token == null && !confirmsSession(intent)) return false;
        Request found;
        synchronized (pending) {
            if (token == null) token = waiting(caller.name(), intent);
            found = pending.get(token);
            if (found != null && found.installer.equals(caller.name())) pending.remove(token); else found = null;
        }
        Request request = found;
        if (request == null) {
            System.out.println("[apklayer-hub] " + caller.name() + " starts an unknown or used install confirmation");
            tell(resultTo, false);
            return true;
        }
        submit(() -> confirmed(request, resultTo));
        return true;
    }

    /**
     * Whether the intent confirms a session by its id alone, as Android's installer takes it: an app store may read the action of the intent it was
     * given and start one of its own with that action and EXTRA_SESSION_ID.
     */
    static boolean confirmsSession(Intent intent) {
        return intent.getComponent() == null && intent.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, 0) != 0
                && (PackageInstaller.ACTION_CONFIRM_INSTALL.equals(intent.getAction()) || PackageInstaller.ACTION_CONFIRM_PRE_APPROVAL.equals(intent.getAction()));
    }

    /** The token of what the installer's own session waits for (the lock is held), or null. */
    private String waiting(String installer, Intent intent) {
        int id = intent.getIntExtra(PackageInstaller.EXTRA_SESSION_ID, 0);
        Kind kind = PackageInstaller.ACTION_CONFIRM_PRE_APPROVAL.equals(intent.getAction()) ? Kind.PREAPPROVE : Kind.INSTALL;
        for (Map.Entry<String, Request> entry : pending.entrySet()) {
            Request request = entry.getValue();
            if (request.sessionId == id && request.kind == kind && request.installer.equals(installer)) return entry.getKey();
        }
        return null;
    }

    private void askLater(Request request) {
        String token = request.installer + "-" + tokens.incrementAndGet();
        synchronized (pending) {  // a session committed again: its earlier confirmation is replaced
            if (request.sessionId != 0) pending.values().removeIf(old -> old.sessionId == request.sessionId && old.kind == request.kind);
            pending.put(token, request);
        }
        Intent confirmation = new Intent(request.kind == Kind.PREAPPROVE ? PackageInstaller.ACTION_CONFIRM_PRE_APPROVAL : request.kind == Kind.INSTALL ? PackageInstaller.ACTION_CONFIRM_INSTALL
                : Intent.ACTION_UNINSTALL_PACKAGE).putExtra(PackageInstaller.EXTRA_SESSION_ID, request.sessionId).putExtra(CONFIRM, token);
        System.out.println("[apklayer-hub] " + request.kind + " of " + request.pkg + " by " + request.installer + " waits for the person");
        send(request.status, request.sessionId, request.pkg, PackageInstaller.STATUS_PENDING_USER_ACTION, null, confirmation, request.kind == Kind.PREAPPROVE);
    }

    /** The person's answers (on the installer thread), then the work. */
    private void confirmed(Request request) { confirmed(request, null); }

    /** {@code resultTo}: the activity that started the confirmation for a result, told when the question is answered. */
    private void confirmed(Request request, ResultReceiver resultTo) {
        boolean yes = approve(request);
        tell(resultTo, yes);
        if (!yes) { abort(request); return; }
        switch (request.kind) {
            case INSTALL -> install(request);
            case UNINSTALL -> remove(request);
            case PREAPPROVE -> {
                sessions.preapproved(request.installer, request.sessionId, request.pkg);
                send(request.status, request.sessionId, request.pkg, PackageInstaller.STATUS_SUCCESS, null, null, true);
            }
        }
    }

    private static void tell(ResultReceiver resultTo, boolean yes) {
        if (resultTo != null) HubActivityClient.answer(resultTo, yes ? Activity.RESULT_OK : Activity.RESULT_CANCELED, null);
    }

    private boolean approve(Request request) {
        if (request.kind != Kind.UNINSTALL && !allowed(request.installer) && !allowSource(request.installer)) return false;
        boolean update = request.kind != Kind.UNINSTALL && packages.get(request.pkg) != null;
        String verb = request.kind == Kind.UNINSTALL ? "Uninstall" : update ? "Update" : "Install";
        String body = request.kind == Kind.UNINSTALL ? "Remove " + request.label + " (" + request.pkg + ") and its data?"
                : (update ? "An update of " : "") + request.label + " (" + request.pkg + ")" + (update ? "" : " will be installed") + ", requested by " + labelOf(request.installer, request.installer) + ".";
        return HubInstallDialog.forApp(request.installer, () -> HubInstallDialog.ask(verb + " " + request.label + "?", body, verb, "Cancel"));
    }

    private void abort(Request request) {
        delete(request.staged);
        send(request.status, request.sessionId, request.pkg, PackageInstaller.STATUS_FAILURE_ABORTED, "INSTALL_FAILED_ABORTED: User rejected permissions", null, request.kind == Kind.PREAPPROVE);
    }

    /** "Install unknown apps" for this installer, as Settings asks it on Android; the answer is kept for the instance. */
    private boolean allowSource(String installer) {
        if (allowed(installer)) return true;
        String label = labelOf(installer, installer);
        if (!HubInstallDialog.forApp(installer, () -> HubInstallDialog.ask("Allow " + label + " to install apps?", label + " (" + installer + ") will be able to install and update apps after asking you each time.", "Allow", "Cancel"))) return false;
        try { Files.writeString(sources, installer + "\n", StandardOpenOption.CREATE, StandardOpenOption.APPEND); }
        catch (IOException failure) { System.out.println("[apklayer-hub] cannot keep the install source " + installer + ": " + failure); }
        return true;
    }

    private boolean allowed(String installer) {
        if (packages.holds(installer, INSTALL_PACKAGES)) return true;
        try { return Files.readAllLines(sources).contains(installer); } catch (IOException none) { return false; }
    }

    /** Why the caller may not ask for installs/removals (Android requires the request permission from that target SDK on), or null. */
    private String mayRequest(String caller, String permission, int fromSdk) {
        PackageParser.Package installer = packages.get(caller);
        if (installer == null || packages.holds(caller, permission.equals(REQUEST_DELETE) ? DELETE_PACKAGES : INSTALL_PACKAGES)) return null;
        if (installer.applicationInfo.targetSdkVersion < fromSdk || installer.requestedPermissions.contains(permission)) return null;
        return "Installer " + caller + " does not declare " + permission;
    }

    record InstallApk(Path path, String pkg, String split, long version) {
        static InstallApk read(Path path) throws PackageParser.PackageParserException {
            PackageParser.ApkLite lite = PackageParser.parseApkLite(path.toFile(), 0);
            return new InstallApk(path, lite.packageName, lite.splitName, lite.getLongVersionCode());
        }
    }

    /** Key by manifest split name, with null representing the base. The CLI still verifies certificates and update policy. */
    static List<Path> mergeInherited(String pkg, List<InstallApk> installed, List<InstallApk> staged, List<String> removals) throws IOException {
        Map<String, InstallApk> effective = indexApks(pkg, installed);
        Map<String, InstallApk> additions = indexApks(pkg, staged);
        if (additions.isEmpty() && removals.isEmpty()) throw new IOException("No APKs or split removals");
        for (String split : removals) {
            if (additions.containsKey(split) || effective.remove(split) == null)
                throw new IOException("Cannot remove split " + split);
        }
        effective.putAll(additions);
        InstallApk base = effective.get(null);
        if (base == null) throw new IOException("No base APK for " + pkg);
        List<Path> result = new ArrayList<>(List.of(base.path()));
        for (InstallApk apk : effective.values()) {
            if (apk.version() != base.version()) throw new IOException("Mismatched version for split " + apk.split());
            if (apk.split() != null) result.add(apk.path());
        }
        return result;
    }

    private static Map<String, InstallApk> indexApks(String pkg, List<InstallApk> apks) throws IOException {
        Map<String, InstallApk> index = new LinkedHashMap<>();
        for (InstallApk apk : apks) {
            if (!pkg.equals(apk.pkg()) || index.putIfAbsent(apk.split(), apk) != null)
                throw new IOException("Unexpected package or duplicate split in " + apk.path());
        }
        return index;
    }

    private record FileStamp(Object key, java.nio.file.attribute.FileTime modified, long size) {
        static FileStamp read(Path path) throws IOException {
            BasicFileAttributes attrs = Files.readAttributes(path, BasicFileAttributes.class);
            return new FileStamp(attrs.fileKey(), attrs.lastModifiedTime(), attrs.size());
        }
    }

    private static List<Path> installedApks(Path dir) throws IOException {
        try (var files = Files.list(dir)) {
            return files.filter(path -> path.getFileName().toString().matches("base\\.apk|split_.+\\.apk")).sorted().toList();
        }
    }

    /** Resolve on the installer queue, after confirmation and prior queued installs. Copy into private staging so CLI inputs stay stable. */
    private List<Path> inherit(Request request, Path snapshot) throws IOException, PackageParser.PackageParserException {
        List<InstallApk> staged = new ArrayList<>();
        List<String> removals = HubInstallSessions.removedSplits(request.staged);
        for (Path apk : HubInstallSessions.apks(request.staged)) {
            Path copy = snapshot.resolve("staged-" + staged.size() + ".apk");
            staged.add(InstallApk.read(Files.copy(apk, copy)));
        }
        List<InstallApk> inherited = new ArrayList<>();
        Path dir = Path.of(System.getProperty("apklayer.apps"), request.pkg);
        Path published = dir.resolve("info.properties");
        if (Files.exists(dir)) {
            FileStamp generation = FileStamp.read(published);
            List<Path> paths = installedApks(dir);
            Map<Path, FileStamp> stamps = new HashMap<>();
            for (Path apk : paths) stamps.put(apk, FileStamp.read(apk));
            for (Path apk : paths) {
                Path copy = snapshot.resolve("installed-" + inherited.size() + ".apk");
                inherited.add(InstallApk.read(Files.copy(apk, copy)));
            }
            if (!generation.equals(FileStamp.read(published)) || !paths.equals(installedApks(dir)))
                throw new IOException("Installed package changed while resolving splits");
            for (Path apk : paths) {
                if (!stamps.get(apk).equals(FileStamp.read(apk))) throw new IOException("Installed APK changed: " + apk);
            }
        }
        return mergeInherited(request.pkg, inherited, staged, removals);
    }

    private void install(Request request) {
        boolean update = packages.get(request.pkg) != null;
        List<String> command = new ArrayList<>(List.of(System.getProperty("apklayer.cli"), "install", "--installer", request.installer()));
        Path snapshot = null;
        int[] exit = {0};
        String output;
        try {
            List<Path> apks;
            if (request.mode == MODE_INHERIT_EXISTING) {
                snapshot = Files.createTempDirectory(Files.createDirectories(staging), "inherit-");
                apks = inherit(request, snapshot);
            } else {
                apks = HubInstallSessions.apks(request.staged);
            }
            apks.forEach(apk -> command.add(apk.toString()));
            output = run(command, exit);
        } catch (IOException | PackageParser.PackageParserException failure) {
            if (request.mode == MODE_INHERIT_EXISTING) {
                finish(request.staged, request.status, request.sessionId, request.pkg, PackageInstaller.STATUS_FAILURE_INVALID,
                        "INSTALL_FAILED_INVALID_APK: " + failure.getMessage());
            } else {
                send(request.status, request.sessionId, request.pkg, PackageInstaller.STATUS_FAILURE, failure.toString(), null);
            }
            return;
        } finally {
            delete(snapshot);
        }
        delete(request.staged);
        if (exit[0] != 0) {
            int status = exit[0] == 3 ? PackageInstaller.STATUS_FAILURE_CONFLICT : exit[0] == 4 || exit[0] == 5 ? PackageInstaller.STATUS_FAILURE_INVALID : exit[0] == 6 ? PackageInstaller.STATUS_FAILURE_INCOMPATIBLE : PackageInstaller.STATUS_FAILURE;  // cli/apps.h kInstall*
            send(request.status, request.sessionId, request.pkg, status, output, null);
            return;
        }
        // as Android kills an app it replaced; until now it ran on the old files (install moves new ones in, open ones stay readable)
        if (update) directory.stopPackage(request.pkg);
        android.content.pm.PackageInfo installed = packages.packageInfo(request.pkg);
        System.out.println("[apklayer-hub] " + request.pkg + " " + (installed == null ? "unreadable" : installed.versionName + " (" + installed.getLongVersionCode() + ")") + " installed");
        directory.packageChanged(request.pkg, false);
        int uid = packages.uid(request.pkg);
        if (update) {
            broadcast(Intent.ACTION_PACKAGE_REMOVED, request.pkg, uid, true);
            broadcast(Intent.ACTION_PACKAGE_ADDED, request.pkg, uid, true);
            broadcast(Intent.ACTION_PACKAGE_REPLACED, request.pkg, uid, true);
            directory.sendSystem(new Intent(Intent.ACTION_MY_PACKAGE_REPLACED).setPackage(request.pkg), false);
        } else broadcast(Intent.ACTION_PACKAGE_ADDED, request.pkg, uid, false);
        send(request.status, request.sessionId, request.pkg, PackageInstaller.STATUS_SUCCESS, null, null);
    }

    private void remove(Request request) {
        int uid = packages.uid(request.pkg);
        directory.stopPackage(request.pkg);
        int[] exit = {0};
        String output = run(List.of(System.getProperty("apklayer.cli"), "uninstall", request.pkg), exit);
        // a library provider still used: STATUS_FAILURE_CONFLICT, as PackageManager.deleteStatusToPublicStatus maps DELETE_FAILED_USED_SHARED_LIBRARY
        if (exit[0] != 0) { send(request.status, 0, request.pkg, exit[0] == 8 ? PackageInstaller.STATUS_FAILURE_CONFLICT : PackageInstaller.STATUS_FAILURE, output, null); return; }
        directory.packageChanged(request.pkg, true);
        broadcast(Intent.ACTION_PACKAGE_REMOVED, request.pkg, uid, false);
        directory.sendSystem(new Intent(Intent.ACTION_PACKAGE_FULLY_REMOVED, Uri.fromParts("package", request.pkg, null)).putExtra(Intent.EXTRA_UID, uid)
                .addFlags(Intent.FLAG_RECEIVER_INCLUDE_BACKGROUND), false);  // as BroadcastHelper sends it: manifest receivers too
        send(request.status, 0, request.pkg, PackageInstaller.STATUS_SUCCESS, null, null);
    }

    /**
     * A package broadcast as the package manager sends it: implicit, so it reaches registered receivers and the manifest receivers of apps targeting below 26
     * (HubBroadcasts applies the background limit to the others).
     */
    private void broadcast(String action, String pkg, int uid, boolean replacing) {
        Intent intent = new Intent(action, Uri.fromParts("package", pkg, null)).putExtra(Intent.EXTRA_UID, uid);
        if (replacing) intent.putExtra(Intent.EXTRA_REPLACING, true);
        if (action.equals(Intent.ACTION_PACKAGE_REMOVED) && !replacing) intent.putExtra(Intent.EXTRA_DATA_REMOVED, true);
        directory.sendSystem(intent, false);
    }

    /** The host's own install or uninstall; its output in the instance's logs and, on failure, as the status message (its last line). */
    private static String run(List<String> command, int[] exit) {
        StringBuilder out = new StringBuilder();
        String last = "";
        try {
            Process process = new ProcessBuilder(command).redirectErrorStream(true).start();
            try (BufferedReader lines = new BufferedReader(new InputStreamReader(process.getInputStream()))) {
                for (String line; (line = lines.readLine()) != null; ) { out.append(line).append('\n'); if (line.startsWith("apklayer: ")) last = line.substring(10); }
            }
            exit[0] = process.waitFor();
        } catch (IOException | InterruptedException failure) { exit[0] = 1; last = failure.toString(); }
        System.out.println("[apklayer-hub] " + String.join(" ", command.subList(1, Math.min(3, command.size()))) + " exited with " + exit[0] + ": " + last);
        if (exit[0] != 0) System.out.print(out);
        return last;
    }

    private void finish(Path staged, IBinder status, int sessionId, String pkg, int code, String message) {
        delete(staged);
        send(status, sessionId, pkg, code, message, null);
    }

    /** The session's status, through the installer's IntentSender (a PendingIntent of the hub), as PackageInstallerService reports it. */
    private void send(IBinder status, int sessionId, String pkg, int code, String message, Intent confirmation) { send(status, sessionId, pkg, code, message, confirmation, false); }

    /** {@code preapproval}: the answer to requestUserPreapproval, which an installer tells from the install's own by EXTRA_PRE_APPROVAL. */
    private void send(IBinder status, int sessionId, String pkg, int code, String message, Intent confirmation, boolean preapproval) {
        System.out.println("[apklayer-hub] install status " + code + " session " + sessionId + " " + pkg + (message == null ? "" : ": " + message));
        if (status == null) return;  // a legacy install intent has no status receiver
        Intent fill = new Intent().putExtra(PackageInstaller.EXTRA_STATUS, code).putExtra(PackageInstaller.EXTRA_SESSION_ID, sessionId);
        fill.putExtra(PackageInstaller.EXTRA_PRE_APPROVAL, preapproval);
        if (pkg != null) fill.putExtra(PackageInstaller.EXTRA_PACKAGE_NAME, pkg);
        if (message != null) fill.putExtra(PackageInstaller.EXTRA_STATUS_MESSAGE, message);
        if (confirmation != null) fill.putExtra(Intent.EXTRA_INTENT, confirmation);
        else fill.putExtra(PackageInstaller.EXTRA_LEGACY_STATUS, legacy(code, message));
        if (pendingIntents.send(status, 0, fill, null, null) != 0) System.out.println("[apklayer-hub] the install status receiver is gone");
    }

    /** The PackageManager INSTALL_* / DELETE_* code a final status stands for (what legacy installs return): the one its message starts with, as the cli and the hub name them. */
    private static int legacy(int code, String message) {
        if (code == PackageInstaller.STATUS_SUCCESS) return android.content.pm.PackageManager.INSTALL_SUCCEEDED;
        java.util.regex.Matcher name = java.util.regex.Pattern.compile("^((?:INSTALL|DELETE)_[A-Z_]+)").matcher(message == null ? "" : message);
        try { if (name.find()) return android.content.pm.PackageManager.class.getField(name.group(1)).getInt(null); }
        catch (ReflectiveOperationException unknown) { /* a name the platform lacks: the general code */ }
        return code == PackageInstaller.STATUS_FAILURE_ABORTED ? android.content.pm.PackageManager.INSTALL_FAILED_ABORTED : android.content.pm.PackageManager.INSTALL_FAILED_INTERNAL_ERROR;
    }

    private void submit(Runnable work) {
        busy.incrementAndGet();
        queue.execute(() -> {
            try { work.run(); }
            catch (RuntimeException failure) { System.out.println("[apklayer-hub] installer failed: " + failure); failure.printStackTrace(System.out); }
            finally { if (busy.decrementAndGet() == 0) directory.installerIdle(); }
        });
    }

    /** The label an installed package's launcher shows (its info.properties), or the fallback. */
    static String labelOf(String pkg, String fallback) {
        Properties info = new Properties();
        try (var in = Files.newBufferedReader(Path.of(System.getProperty("apklayer.apps"), pkg, "info.properties"))) { info.load(in); }
        catch (IOException | RuntimeException none) { return fallback; }
        return info.getProperty("label", fallback);
    }

    static void delete(Path dir) {
        if (dir == null || !Files.exists(dir)) return;
        try (var files = Files.walk(dir)) { for (Path p : files.sorted(java.util.Comparator.reverseOrder()).toList()) Files.deleteIfExists(p); }
        catch (IOException failure) { System.out.println("[apklayer-hub] cannot remove " + dir + ": " + failure); }
    }
}
