package apklayer.host;

import android.content.pm.PackageParser;
import org.robolectric.shadows.ShadowPackageParser;

/**
 * The name of the process (Application.getProcessName): a service host of an own-package service in a process of its own (GeckoView's child processes) reports that process's name ("package:tab0"), as Android does: apps tell their main
 * process from the others by it (Application.getProcessName, ActivityManager.getRunningAppProcesses: Fenix returns early from Application.onCreate in a secondary process).
 */
final class HostProcessName {
    private HostProcessName() {}

    /**
     * Names this process before its Application exists (Fenix asks in attachBaseContext and keeps the answer): its own-package service's process name
     * in a component host; every other process keeps the package's name (ShadowActivityThread.currentProcessName falls back to it).
     */
    static void install(java.nio.file.Path apk) {
        String service = System.getProperty("apklayer.isolated");
        if (apk == null || service == null || !Boolean.getBoolean("apklayer.componenthost")) return;
        // apklayer.isolated names an isolatedProcess service, or the android:process a host was started for (HubServices.ownProcess keys a shared one by name)
        java.util.List<PackageParser.Service> services = ShadowPackageParser.callParsePackage(apk).services;  // the framework's parser resolves ":name" to "<package>:name"
        for (PackageParser.Service s : services) {
            if (!service.equals(s.info.name)) continue;
            if (s.info.processName != null) set(s.info.processName);
            isolated = (s.info.flags & android.content.pm.ServiceInfo.FLAG_ISOLATED_PROCESS) != 0;
            return;
        }
        for (PackageParser.Service s : services) if (service.equals(s.info.processName)) { set(service); return; }
    }

    /** Whether this component host runs an android:isolatedProcess service (Android gives such a process no content providers). */
    static boolean isolated;

    /** The android:process this window process was started for (`apklayer run` with APKLAYER_PROCESS: an activity of another process), null for the package's own. */
    static String windowProcess() {
        return Boolean.getBoolean("apklayer.componenthost") || System.getProperty("apklayer.isolated") != null ? null : System.getProperty("apklayer.processname");
    }

    /**
     * The activity's or service's own process ("<package>:jvm"), null when it runs in the package's main process (HubDirectory.key), which is the one
     * <application android:process> names: MJLauncher names ":launcher" there, and a second process for its service unpacked its Java over the first.
     */
    static String of(android.content.pm.ComponentInfo info) {
        String process = info.processName;
        return process == null || process.equals(info.packageName) || (info.applicationInfo != null && process.equals(info.applicationInfo.processName)) ? null : process;
    }

    /**
     * ApplicationInfo.processName as PackageManagerService fixes it at scan time (fixProcessName): the package's name when <application> names no
     * android:process. PackageParser leaves it null and Robolectric fills it below API 28 only (AndroidTestEnvironment.installAndCreateApplication);
     * Play services compares it with the process's name (aoob.m: processName.equals) and its persistent process died on the null.
     */
    static android.content.pm.ApplicationInfo fill(android.content.pm.ApplicationInfo info) {
        if (info != null && info.processName == null) info.processName = info.packageName;
        return info;
    }

    private static void set(String name) { System.setProperty("apklayer.processname", name); }  // ShadowActivityThread.currentProcessName answers it
}
