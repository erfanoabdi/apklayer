package apklayer.host;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.PackageParser;
import android.content.pm.ServiceInfo;
import android.content.pm.PermissionInfo;
import android.content.pm.PackageManager;
import org.robolectric.RuntimeEnvironment;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;
import android.content.IntentFilter;
import android.content.pm.ActivityInfo;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import org.robolectric.shadows.ShadowPackageParser;

/** Parse installed APKs with the framework parser, retaining original component intent filters. */
final class HubPackages {
    private record Cached(long modified, long size, PackageParser.Package parsed) {}
    private final Path root;
    private final Map<String, Cached> cache = new java.util.concurrent.ConcurrentHashMap<>();
    private final Object parsing = new Object();  // one parse at a time (Robolectric's parser), a cached package is answered without it
    HubPackages(Path root) { this.root = root.toAbsolutePath().normalize(); }
    PackageParser.Package get(String name) {
        if (name == null || name.isEmpty() || name.startsWith(".")) return null;
        Path directory = root.resolve(name).normalize();
        if (!root.equals(directory.getParent())) throw new SecurityException("Invalid package name");
        Path apk = directory.resolve("base.apk");
        // two stats: info.properties comes last (an install in progress is not one yet) and is written last by every install, splits included
        long modified, size;
        try {
            var info = Files.readAttributes(directory.resolve("info.properties"), java.nio.file.attribute.BasicFileAttributes.class);
            var base = Files.readAttributes(apk, java.nio.file.attribute.BasicFileAttributes.class);
            if (!info.isRegularFile() || !base.isRegularFile()) return null;
            modified = info.lastModifiedTime().toMillis(); size = base.size();
        } catch (IOException absent) { return null; }
        Cached old = cache.get(name);
        if (old != null && old.modified == modified && old.size == size) return old.parsed;
        synchronized (parsing) {
            old = cache.get(name);
            if (old != null && old.modified == modified && old.size == size) return old.parsed;
            try {
                boolean splits;
                try (var files = Files.list(directory)) { splits = files.anyMatch(f -> f.getFileName().toString().matches("split_.*\\.apk")); }
                // with splits the directory is parsed as a cluster, as PackageManagerService scans /data/app/<package>: splitNames and the split paths come with it
                PackageParser.Package parsed = ShadowPackageParser.callParsePackage(splits ? directory : apk);
                if (!name.equals(parsed.packageName)) throw new SecurityException("Installed APK package mismatch: " + name + " holds " + parsed.packageName);
                parsed.applicationInfo.uid = uid(name);  // the app id the scanner assigns (PackageManagerService did this at scan time); every component shares this ApplicationInfo and the generators copy it
                HostProcessName.fill(parsed.applicationInfo);  // fixProcessName of the scan: other apps see the package's process as Android names it
                if (system(name)) parsed.applicationInfo.flags |= android.content.pm.ApplicationInfo.FLAG_SYSTEM;  // as the scanner marks the system partition's packages
                cache.put(name, new Cached(modified, size, parsed)); return parsed;
            } catch (IOException failure) { throw new IllegalStateException("Cannot read installed package " + name, failure); }
        }
    }

    /** GET_PACKAGE's answer for a parsed package, as written once (packageReply): every process start of every app asks for every package. */
    private record Reply(PackageParser.Package parsed, byte[] bytes) {}
    private final Map<String, Reply> replies = new java.util.concurrent.ConcurrentHashMap<>();

    /**
     * Writes what GET_PACKAGE answers (the package info or null, then the intent filters of its activities and services) into {@code reply}: built
     * once per parse of the package (a new parse after an install or update) and appended as bytes after that. Gms' answer is 795 KB.
     */
    void writePackage(String name, android.os.Parcel reply) {
        PackageParser.Package pkg;
        try { pkg = get(name); } catch (RuntimeException unreadable) { pkg = null; }
        if (pkg == null) { reply.writeTypedObject(null, 0); return; }
        Reply known = replies.get(name);
        if (known == null || known.parsed != pkg) {
            android.os.Parcel built = android.os.Parcel.obtain();
            try {
                android.content.pm.PackageInfo info = packageInfo(name);
                built.writeTypedObject(info, 0);
                if (info != null) for (boolean services : new boolean[] {false, true}) {
                    var filters = filters(name, services);
                    built.writeInt(filters.size());
                    for (var component : filters.entrySet()) { built.writeString(component.getKey()); built.writeTypedList(component.getValue()); }
                }
                known = new Reply(pkg, built.marshall());
            } finally { built.recycle(); }
            if (get(name) == pkg) replies.put(name, known);  // not kept when an install replaced it meanwhile
        }
        android.os.Parcel bytes = android.os.Parcel.obtain();
        try {
            bytes.unmarshall(known.bytes, 0, known.bytes.length);
            reply.appendFrom(bytes, 0, known.bytes.length);
        } finally { bytes.recycle(); }
    }
    record Receiver(ActivityInfo info, IntentFilter filter) {}

    /** Every installed package's name (what an app's PackageManager is told about). */
    List<String> packageNames() { return installed().stream().sorted().toList(); }

    /**
     * The package as the package manager reports it to another app: components, metadata and permissions (signatures are the host's business, ShadowHostPackageManager).
     * Null when the package cannot be read.
     */
    android.content.pm.PackageInfo packageInfo(String name) {
        PackageParser.Package pkg;
        try { pkg = get(name); } catch (RuntimeException unreadable) { return null; }
        if (pkg == null) return null;
        int flags = PackageManager.GET_ACTIVITIES | PackageManager.GET_SERVICES | PackageManager.GET_RECEIVERS | PackageManager.GET_PROVIDERS
                | PackageManager.GET_META_DATA | PackageManager.GET_PERMISSIONS | PackageManager.GET_CONFIGURATIONS
                | PackageManager.MATCH_DIRECT_BOOT_AWARE | PackageManager.MATCH_DIRECT_BOOT_UNAWARE;  // ComputerEngine.updateFlags adds these for an unlocked user; without them no component matches the user state
        long[] times = installTimes(pkg.baseCodePath);
        return PackageParser.generatePackageInfo(pkg, new int[0], flags, times[0], times[1], null, android.content.pm.pkg.FrameworkPackageUserState.DEFAULT);
    }

    /**
     * PackageInfo's firstInstallTime and lastUpdateTime (ms) from the installed APK: its directory's creation (the first install keeps the directory)
     * and the APK's modification (each install writes it anew); {0, 0} when unreadable. App Manager and others showed 1970 for every app.
     */
    static long[] installTimes(String apk) {
        if (apk == null) return new long[] {0, 0};
        try {
            java.nio.file.Path file = java.nio.file.Path.of(apk), dir = file.getParent();
            long updated = java.nio.file.Files.getLastModifiedTime(file).toMillis();
            java.nio.file.attribute.BasicFileAttributes d = java.nio.file.Files.readAttributes(dir, java.nio.file.attribute.BasicFileAttributes.class);
            long created = d.creationTime().toMillis();  // the change time when the file system keeps no birth time
            return new long[] {created > 0 && created <= updated ? created : updated, updated};
        } catch (java.io.IOException | RuntimeException unreadable) { return new long[] {0, 0}; }
    }

    /** The Android app uid of an installed package (info.properties), or -1. */
    int uid(String name) {
        installed();  // refreshes the directory's scan, which keeps the uids read so far
        Scan known = scan;
        Integer kept = known == null ? null : known.uids.get(name);
        if (kept != null) return kept;
        int uid;
        try { uid = Integer.parseInt(property(name, "uid")); } catch (NumberFormatException none) { uid = -1; }
        if (known != null && uid >= 0) known.uids.put(name, uid);
        return uid;
    }

    /** A package's info.properties as last read, with the time and size it had (an install or update writes it anew). */
    private record Info(long modified, long size, List<String> lines) {}
    private final Map<String, Info> infos = new java.util.concurrent.ConcurrentHashMap<>();

    /** A key of the package's info.properties (written by `apklayer install`), "" when absent. Read again only when the file changed (one stat). */
    private String property(String name, String key) {
        try {
            Path file = root.resolve(name).resolve("info.properties");
            var attributes = Files.readAttributes(file, java.nio.file.attribute.BasicFileAttributes.class);
            long modified = attributes.lastModifiedTime().to(java.util.concurrent.TimeUnit.NANOSECONDS), size = attributes.size();
            Info known = infos.get(name);
            if (known == null || known.modified != modified || known.size != size) infos.put(name, known = new Info(modified, size, Files.readAllLines(file)));
            for (String line : known.lines) if (line.startsWith(key + "=")) return line.substring(key.length() + 1).trim();
        } catch (IOException | RuntimeException none) { infos.remove(name); /* not an app directory */ }
        return "";
    }

    /** The intent filters of the package's activities (services: {@code services}), by component class name. */
    java.util.Map<String, List<IntentFilter>> filters(String name, boolean services) {
        java.util.Map<String, List<IntentFilter>> found = new java.util.LinkedHashMap<>();
        PackageParser.Package pkg;
        try { pkg = get(name); } catch (RuntimeException unreadable) { return found; }
        if (pkg == null) return found;
        if (services) for (PackageParser.Service service : pkg.services) found.put(service.info.name, service.intents.stream().map(IntentFilter::new).toList());
        else for (PackageParser.Activity activity : pkg.activities) found.put(activity.info.name, activity.intents.stream().map(IntentFilter::new).toList());
        return found;
    }

    /** Every provider of every installed package (the manifest's authorities, split on ';'). */
    List<android.content.pm.ProviderInfo> providers() {
        List<android.content.pm.ProviderInfo> found = new ArrayList<>();
        for (String name : installed()) {
            PackageParser.Package pkg;
            try { pkg = get(name); } catch (RuntimeException unreadable) { continue; }
            if (pkg == null) continue;
            for (PackageParser.Provider provider : pkg.providers) if (provider.info.authority != null && provider.info.enabled) found.add(provider.info);
        }
        return found;
    }

    /** The same providers with their intent filters (a document provider is found by its DOCUMENTS_PROVIDER filter). */
    List<PackageParser.Provider> providerComponents() {
        List<PackageParser.Provider> found = new ArrayList<>();
        for (String name : installed()) {
            PackageParser.Package pkg;
            try { pkg = get(name); } catch (RuntimeException unreadable) { continue; }
            if (pkg == null) continue;
            for (PackageParser.Provider provider : pkg.providers) if (provider.info.authority != null && provider.info.enabled) found.add(provider);
        }
        return found;
    }

    /**
     * The activity an intent starts for the caller: the named component, or the first (by package name) whose intent filter matches the intent (as startActivity
     * resolves it, with CATEGORY_DEFAULT). Not exported ones are for their own package only. Null when nothing matches.
     */
    android.content.pm.ActivityInfo activity(android.content.Intent intent, String callerPackage) {
        android.content.Intent probe = new android.content.Intent(intent).addCategory(android.content.Intent.CATEGORY_DEFAULT);
        for (String name : installed().stream().sorted().toList()) {
            if (intent.getComponent() != null && !intent.getComponent().getPackageName().equals(name)) continue;
            PackageParser.Package pkg;
            try { pkg = get(name); } catch (RuntimeException unreadable) { continue; }
            if (pkg == null) continue;
            for (PackageParser.Activity activity : pkg.activities) {
                android.content.pm.ActivityInfo info = activity.info;
                if (intent.getComponent() != null) { if (!info.name.equals(intent.getComponent().getClassName())) continue; }
                else if (activity.intents.stream().noneMatch(filter -> filter.match(null, probe, false, "apklayer") >= 0)) continue;
                if (!info.exported && !name.equals(callerPackage)) continue;
                if (info.permission != null && !name.equals(callerPackage) && !holds(callerPackage, info.permission)) continue;
                if (info.metaData == null) info.metaData = activity.metaData;  // the parsed info has none (HubActivities' distractionOptimized)
                return info;
            }
        }
        return null;
    }

    android.content.pm.ProviderInfo provider(String authority) {
        for (android.content.pm.ProviderInfo info : providers())
            for (String one : info.authority.split(";")) if (one.equals(authority)) return info;
        return null;
    }

    /** What the apps directory held when it last changed (its modification time: an install, update or removal renames or removes a directory in it). */
    private record Scan(long stamp, List<String> names, java.util.concurrent.ConcurrentHashMap<String, Integer> uids) {}
    private volatile Scan scan;

    /**
     * Installed package names (every directory with an APK). Kept while the apps directory is unchanged: the permission checks (uidHolds, definition) ask for it
     * per package and permission, ~700 times when audioserver is fed with 147 packages (4 s of directory listings and info.properties reads at the hub's start).
     * shortcut: a change within 2 s of the directory's time is not trusted (file system time granularity): listed anew until it is older.
     */
    List<String> installed() {
        long stamp;
        try { stamp = Files.getLastModifiedTime(root).to(java.util.concurrent.TimeUnit.NANOSECONDS); } catch (IOException failure) { throw new IllegalStateException("Cannot list installed packages", failure); }
        Scan known = scan;
        if (known != null && known.stamp == stamp) return known.names;
        List<String> names = new ArrayList<>();
        try (var stream = Files.list(root)) {
            // an install in progress stages in apps/.install.XXXXXX (cli/apps.cpp) before its rename: no package name starts with a dot
            stream.filter(directory -> !directory.getFileName().toString().startsWith(".") && Files.isRegularFile(directory.resolve("base.apk")) && Files.isRegularFile(directory.resolve("info.properties"))).forEach(directory -> names.add(directory.getFileName().toString()));
        } catch (IOException failure) { throw new IllegalStateException("Cannot list installed packages", failure); }
        List<String> listed = List.copyOf(names);
        scan = System.currentTimeMillis() - stamp / 1_000_000 < 2000 ? null : new Scan(stamp, listed, new java.util.concurrent.ConcurrentHashMap<>());
        return listed;
    }

    /** Manifest receivers whose intent filter matches the broadcast (all packages, or the one named). */
    List<Receiver> receivers(Intent intent, String onlyPackage) {
        List<Receiver> found = new ArrayList<>();
        ComponentName explicit = intent.getComponent();
        for (String name : onlyPackage != null ? List.of(onlyPackage) : installed()) {
            PackageParser.Package pkg;
            try { pkg = get(name); } catch (RuntimeException unreadable) { continue; }
            if (pkg == null) continue;
            for (PackageParser.Activity receiver : pkg.receivers) {
                if (explicit != null) {
                    if (explicit.getPackageName().equals(name) && explicit.getClassName().equals(receiver.info.name))
                        found.add(new Receiver(receiver.info, receiver.intents.isEmpty() ? null : receiver.intents.get(0)));
                    continue;
                }
                for (IntentFilter filter : receiver.intents) {
                    if (filter.match(null, intent, false, "apklayer-hub") >= 0) { found.add(new Receiver(receiver.info, filter)); break; }
                }
            }
        }
        return found;
    }

    private Map<String, PermissionInfo> framework;

    /** The framework's permission definitions (name, base protection level), generated from the tree's manifest (tools/gen/framework-permissions.py). */
    private synchronized PermissionInfo frameworkPermission(String name) {
        if (framework == null) {
            framework = new HashMap<>();
            try (java.io.InputStream in = HubPackages.class.getClassLoader().getResourceAsStream("framework-permissions.txt")) {
                if (in != null) {
                    for (String line : new String(in.readAllBytes(), java.nio.charset.StandardCharsets.UTF_8).split("\n")) {
                        String[] parts = line.trim().split(" ");
                        if (parts.length != 2 || parts[0].startsWith("#")) continue;
                        PermissionInfo info = new PermissionInfo();
                        info.name = parts[0];
                        info.protectionLevel = switch (parts[1]) {
                            case "dangerous" -> PermissionInfo.PROTECTION_DANGEROUS;
                            case "signature" -> PermissionInfo.PROTECTION_SIGNATURE;
                            case "internal" -> PermissionInfo.PROTECTION_INTERNAL;
                            default -> PermissionInfo.PROTECTION_NORMAL;
                        };
                        framework.put(info.name, info);
                    }
                }
            } catch (IOException failure) { System.out.println("[apklayer-hub] cannot read the framework's permissions: " + failure); }
        }
        return framework.get(name);
    }

    /** Whether the package holds the permission: it declares it itself, or requests a permission whose protection is normal (other grants are not modelled yet). */
    boolean holds(String name, String permission) {
        if (permission == null || permission.isEmpty() || "android".equals(name)) return true;  // the system holds every permission
        PackageParser.Package source = get(name);
        if (source == null) return false;
        if (systemUid(name)) return true;  // the system uid holds every permission
        if (source.permissions.stream().anyMatch(declared -> permission.equals(declared.info.name))) return true;
        if (!source.requestedPermissions.contains(permission)) return false;
        PermissionInfo definition = definition(permission);
        if (definition == null) { System.out.println("[apklayer-hub] permission " + permission + " has no definition"); return false; }
        switch (definition.protectionLevel & PermissionInfo.PROTECTION_MASK_BASE) {
            case PermissionInfo.PROTECTION_NORMAL: return true;
            case PermissionInfo.PROTECTION_DANGEROUS:  // the person's answer (HubPermissionPrompt, the manager), or a system app's default grant
                return HostRuntimePermissions.granted(name, permission, source.applicationInfo.targetSdkVersion) || (SYSTEM.defaultGrants.getOrDefault(name, java.util.Set.of()).contains(permission) && !HostRuntimePermissions.revoked(name, permission));
            case PermissionInfo.PROTECTION_SIGNATURE: {  // platform-signed system apps (the privileged allowlist), or an app signed as the permission's declaring package (apklayer patch: microG Companion holds Services' READ_SETTINGS)
                if (SYSTEM.privileged.containsKey(name)) return true;
                String signer = property(name, "signer");
                return definition.packageName != null && !signer.isEmpty() && signer.equalsIgnoreCase(property(definition.packageName, "signer"));
            }  // platform-signed system apps (the privileged allowlist)
            default: return false;
        }
    }

    /** What the installed packages declare, by permission name (the first package in installed() order wins). Built once per set of packages. */
    private record Declared(List<String> names, Map<String, PermissionInfo> byName) {}
    private volatile Declared declared;
    private volatile int declaredGeneration;

    /** An install, update or removal went through the hub (HubDirectory.packageChanged): declarations are read again. In-place updates by a CLI outside the hub are not seen until the directory changes. */
    void declarationsChanged() { declaredGeneration++; declared = null; }

    private Map<String, PermissionInfo> declared() {
        List<String> names = installed();  // the same list while the apps directory is unchanged
        Declared known = declared;
        if (known != null && known.names == names) return known.byName;
        int generation = declaredGeneration;
        Map<String, PermissionInfo> byName = new HashMap<>();
        for (String other : names) {
            PackageParser.Package owner = get(other);
            if (owner != null) for (var declaredPermission : owner.permissions) byName.putIfAbsent(declaredPermission.info.name, declaredPermission.info);
        }
        if (generation == declaredGeneration) declared = new Declared(names, byName);
        return byName;
    }

    /** The permission's definition: an installed package's, the framework's, or null. */
    PermissionInfo definition(String permission) {
        PermissionInfo declaredBy = declared().get(permission);
        if (declaredBy != null) return declaredBy;
        PermissionInfo found = frameworkPermission(permission);
        if (found != null) return found;
        try { return RuntimeEnvironment.getApplication().getPackageManager().getPermissionInfo(permission, 0); }
        catch (PackageManager.NameNotFoundException missing) { return null; }
    }

    /** BroadcastSkipPolicy.isSignaturePerm: every permission given is defined, signature-protected and not privileged (none given: false). */
    boolean allSignature(String[] permissions) {
        if (permissions == null || permissions.length == 0) return false;
        for (String permission : permissions) {
            PermissionInfo info = permission == null ? null : definition(permission);
            if (info == null || (info.protectionLevel & (PermissionInfo.PROTECTION_MASK_BASE | PermissionInfo.PROTECTION_FLAG_PRIVILEGED)) != PermissionInfo.PROTECTION_SIGNATURE) return false;
        }
        return true;
    }

    /** The build's allow-implicit-broadcast list (SystemConfig.getAllowImplicitBroadcasts). */
    boolean implicitAllowed(String action) { return action != null && SYSTEM.implicitBroadcasts.contains(action); }

    /** Whether the uid holds the permission: a system uid every one, an app uid what one of its packages holds. */
    boolean uidHolds(int uid, String permission) {
        int appId = android.os.UserHandle.getAppId(uid);
        return appId < android.os.Process.FIRST_APPLICATION_UID
                || installed().stream().anyMatch(name -> android.os.UserHandle.getAppId(uid(name)) == appId && holds(name, permission));
    }

    private static final HostSystemConfig SYSTEM = HostSystemConfig.load();

    /** A system app (installed with --system: system=true in info.properties) or a platform-signed one (the privileged allowlist): FLAG_SYSTEM, the package installer does not remove it. */
    boolean system(String name) { return SYSTEM.privileged.containsKey(name) || "true".equals(property(name, "system")); }

    /** A system app sharing the system uid (1000 on a device), such as Settings. */
    boolean systemUid(String name) {
        PackageParser.Package source = get(name);
        return source != null && "android.uid.system".equals(source.mSharedUserId) && system(name);
    }

    /** A service's android:permission, checked with the same grants as every other permission (holds): a requested dangerous one is granted too. */
    void enforceServicePermission(String caller, ServiceInfo service) {
        if (caller.equals(service.packageName) || service.permission == null || service.permission.isEmpty()) return;
        if (!holds(caller, service.permission)) throw new SecurityException("Service requires " + service.permission);
    }
    ServiceInfo service(Intent intent) {
        ComponentName explicit = intent.getComponent();
        if (explicit != null) {
            PackageParser.Package pkg = get(explicit.getPackageName());
            if (pkg == null) return null;
            return pkg.services.stream().filter(service -> explicit.getClassName().equals(service.info.name))
                    .map(service -> service.info).filter(info -> info.enabled && info.applicationInfo.enabled).findFirst().orElse(null);
        }
        String target = intent.getPackage();
        if (target == null) throw new IllegalArgumentException("Service intents must name a package or component");
        PackageParser.Package pkg = get(target);
        if (pkg == null) return null;
        return pkg.services.stream().filter(service -> service.info.enabled && service.info.applicationInfo.enabled &&
                service.intents.stream().anyMatch(filter -> filter.match(intent.getAction(), intent.getType(), intent.getScheme(),
                        intent.getData(), intent.getCategories(), "apklayer-hub") >= 0)).map(service -> service.info).findFirst().orElse(null);
    }
}
