package apklayer.host;

import android.app.Activity;
import android.app.ActivityManager;
import android.app.TaskInfo;
import android.app.Application;
import android.app.IActivityManager;
import android.os.Process;
import java.util.List;
import java.util.Objects;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowAppTask;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowActivityManager;

/** Robolectric's activity manager, with the calls that cross processes (receivers, broadcasts) going to the instance hub once the app is connected to it. */
@Implements(value = ActivityManager.class, isInAndroidSdk = false)
public class ShadowHostActivityManager extends ShadowActivityManager {
    @Implementation protected static IActivityManager getService() {
        return HubActivityManager.service(ShadowActivityManager.getService());
    }

    /** Robolectric's only notes the call: the hub removes the data (this instance's), ends the app and tells the observer. */
    @Implementation
    @Override
    protected boolean clearApplicationUserData(String packageName, android.content.pm.IPackageDataObserver observer) {
        HubClient.attachEarly();
        if (!HubClient.connected()) return false;
        HubClient.current().packageOp("clear-data", packageName, observer);
        return true;
    }

    @Implementation
    @Override
    protected boolean clearApplicationUserData() { return clearApplicationUserData(org.robolectric.RuntimeEnvironment.getApplication().getPackageName(), null); }

    /** What the device reports (dalvik.vm.heapgrowthlimit, 256 in apklayer.prop); Robolectric's shadow answers a fixed 16. getLargeMemoryClass is not shadowed (heapsize). */
    @Implementation
    @Override
    protected int getMemoryClass() { return ActivityManager.staticGetMemoryClass(); }

    /** The host's memory from /proc/meminfo, as ActivityManagerService reports the device's (Robolectric's is all zeros: PGR's script then
     *  warned "Your device RAM is less than 2048MB"). */
    @Implementation
    @Override
    protected void getMemoryInfo(ActivityManager.MemoryInfo outInfo) {
        try {
            for (String line : java.nio.file.Files.readAllLines(java.nio.file.Path.of("/proc/meminfo"))) {
                String[] f = line.split("\\s+");
                if (f.length < 2) continue;
                if (f[0].equals("MemTotal:")) outInfo.totalMem = Long.parseLong(f[1]) * 1024;
                else if (f[0].equals("MemAvailable:")) outInfo.availMem = Long.parseLong(f[1]) * 1024;
            }
        } catch (java.io.IOException | NumberFormatException e) {
            super.getMemoryInfo(outInfo);
            return;
        }
        outInfo.threshold = outInfo.totalMem / 16;  // shortcut: a fixed share where Android has the low-memory killer's level
        outInfo.advertisedMem = outInfo.totalMem;
        outInfo.lowMemory = outInfo.availMem < outInfo.threshold;
    }

    /** As ActivityManagerService answers it: the GLES version of ro.opengles.version (the host's, cli/stack.cpp) and the input of the configuration
     *  (Robolectric's is empty: AIDA64 showed GLES 1.x, games that check for ES 2/3 refuse to start). */
    @Implementation
    protected android.content.pm.ConfigurationInfo getDeviceConfigurationInfo() {
        android.content.pm.ConfigurationInfo info = new android.content.pm.ConfigurationInfo();
        android.content.res.Configuration config = org.robolectric.RuntimeEnvironment.getApplication().getResources().getConfiguration();
        info.reqTouchScreen = config.touchscreen;
        info.reqKeyboardType = config.keyboard;
        info.reqNavigation = config.navigation;
        if (config.navigation == android.content.res.Configuration.NAVIGATION_DPAD || config.navigation == android.content.res.Configuration.NAVIGATION_TRACKBALL)
            info.reqInputFeatures |= android.content.pm.ConfigurationInfo.INPUT_FEATURE_FIVE_WAY_NAV;
        if (config.keyboard != android.content.res.Configuration.KEYBOARD_UNDEFINED && config.keyboard != android.content.res.Configuration.KEYBOARD_NOKEYS)
            info.reqInputFeatures |= android.content.pm.ConfigurationInfo.INPUT_FEATURE_HARD_KEYBOARD;
        info.reqGlEsVersion = glEsVersion();
        return info;
    }

    static int glEsVersion() { return android.os.SystemProperties.getInt("ro.opengles.version", android.content.pm.ConfigurationInfo.GL_ES_VERSION_UNDEFINED); }

    /** This process under its own name (Robolectric names it after the package): apps tell their main process from a secondary one (android:process) by it. */
    @Implementation
    @Override
    protected List<ActivityManager.RunningAppProcessInfo> getRunningAppProcesses() {
        List<ActivityManager.RunningAppProcessInfo> processes = super.getRunningAppProcesses();
        if (processes != null) for (ActivityManager.RunningAppProcessInfo p : processes) if (p.pid == Process.myPid()) p.processName = Application.getProcessName();
        if (processes == null || !HubClient.connected()) return processes;
        // with the hub: every running process of this app (its window processes of other android:process names, its component hosts), this one's entry kept
        java.util.List<ActivityManager.RunningAppProcessInfo> all = new java.util.ArrayList<>(processes);
        for (ActivityManager.RunningAppProcessInfo other : ownProcesses()) if (all.stream().noneMatch(p -> p.pid == other.pid)) all.add(other);
        return all;
    }

    /** The running processes of this app as the hub knows them (HubProtocol.RUNNING_PROCESSES); empty without the hub. */
    static List<ActivityManager.RunningAppProcessInfo> ownProcesses() {
        if (!HubClient.connected()) return List.of();
        String pkg = org.robolectric.RuntimeEnvironment.getApplication().getPackageName();
        return HubProtocol.call(HubClient.current().binder(), HubProtocol.DESCRIPTOR, HubProtocol.RUNNING_PROCESSES, request -> {}, reply -> {
            java.util.List<ActivityManager.RunningAppProcessInfo> found = new java.util.ArrayList<>();
            for (int n = reply.readInt(); n > 0; n--) {
                int pid = reply.readInt(); String name = reply.readString(); boolean headless = reply.readBoolean();
                ActivityManager.RunningAppProcessInfo info = new ActivityManager.RunningAppProcessInfo(name, pid, new String[] {pkg});
                info.uid = Process.myUid();
                info.importance = headless ? ActivityManager.RunningAppProcessInfo.IMPORTANCE_SERVICE : ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
                found.add(info);
            }
            return found;
        });
    }

    /**
     * The process's one task (AppHost's stack), as Android gives an app its own tasks: apps that watch their task find it running (Meet's
     * TaskMonitor left every call: "its associated task is no longer running ... runningTasks=[[]]").
     */
    @Implementation
    @Override
    protected List<ActivityManager.RunningTaskInfo> getRunningTasks(int maxNum) {
        List<Activity> task = task();
        return task.isEmpty() || maxNum < 1 ? List.of() : List.of(describe(new ActivityManager.RunningTaskInfo(), task));
    }

    @Implementation
    @Override
    protected List<ActivityManager.AppTask> getAppTasks() {
        List<Activity> task = task();
        if (task.isEmpty()) return List.of();
        ActivityManager.AppTask appTask = ShadowAppTask.newInstance();
        ((ShadowAppTask) Shadow.extract(appTask)).setTaskInfo(describe(new ActivityManager.RecentTaskInfo(), task));
        return List.of(appTask);
    }

    /** The task's live activities, the top one first; AppHost changes its stack on the main thread, a caller may be on another. */
    private static List<Activity> task() {
        for (int attempt = 0; ; attempt++) {
            try {
                return ActivityTask.task().stream().filter(Objects::nonNull).toList();
            } catch (java.util.ConcurrentModificationException e) {
                if (attempt == 2) return List.of();
            }
        }
    }

    @SuppressWarnings("deprecation")  // RunningTaskInfo.id and RecentTaskInfo.id/persistentId: older apps read them
    private static <T extends TaskInfo> T describe(T info, List<Activity> task) {
        Activity top = task.get(0), base = task.get(task.size() - 1);
        info.taskId = top.getTaskId();
        info.isRunning = true;
        info.isVisible = true;
        info.numActivities = task.size();
        info.topActivity = top.getComponentName();
        info.baseActivity = base.getComponentName();
        info.origActivity = base.getComponentName();
        info.baseIntent = base.getIntent();
        if (info instanceof ActivityManager.RunningTaskInfo r) r.id = info.taskId;
        if (info instanceof ActivityManager.RecentTaskInfo r) { r.id = info.taskId; r.persistentId = info.taskId; }
        return info;
    }
}
