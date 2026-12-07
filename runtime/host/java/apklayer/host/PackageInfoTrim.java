package apklayer.host;

import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;

/**
 * Robolectric's getPackageInfo deep-copies the stored PackageInfo through a Parcel with all its components and drops the ones the flags did not ask
 * for afterwards (ShadowApplicationPackageManager.getPackageInfo -> newPackageInfo): Play Store's 104 KB, Play services' 516 KB per call, 357-446 copies
 * a game session. Here the stored entry is swapped, under Robolectric's package lock that every reader and writer holds, for a shallow copy without the
 * component arrays the flags leave out: the copy that is handed out is what Robolectric returned before (fresh objects, the same filtering), only
 * the parcel is small. The permissions come only with GET_PERMISSIONS, as on Android.
 */
final class PackageInfoTrim {
    private PackageInfoTrim() {}

    interface Call<T> { T run() throws PackageManager.NameNotFoundException; }

    private static final Object LOCK;
    private static final java.util.Map<String, PackageInfo> STORED;
    private static final java.lang.reflect.Field[] FIELDS;
    static {
        Object lock = null; java.util.Map<String, PackageInfo> stored = null; java.lang.reflect.Field[] fields = null;
        try {
            Class<?> shadow = org.robolectric.shadows.ShadowPackageManager.class;
            java.lang.reflect.Field l = shadow.getDeclaredField("lock"), p = shadow.getDeclaredField("packageInfos");
            l.setAccessible(true); p.setAccessible(true);
            lock = l.get(null);
            @SuppressWarnings("unchecked") java.util.Map<String, PackageInfo> map = (java.util.Map<String, PackageInfo>) p.get(null);
            stored = map;
            fields = java.util.Arrays.stream(PackageInfo.class.getDeclaredFields()).filter(f -> !java.lang.reflect.Modifier.isStatic(f.getModifiers())).toArray(java.lang.reflect.Field[]::new);
            for (java.lang.reflect.Field f : fields) f.setAccessible(true);
        } catch (ReflectiveOperationException | RuntimeException unavailable) {
            System.out.println("[apklayer] package info trim off: " + unavailable);
            lock = null; stored = null; fields = null;
        }
        LOCK = lock; STORED = stored; FIELDS = fields;
    }

    /** Runs the Robolectric call with the named package (null: every package, getInstalledPackages) trimmed to the components the flags ask for. */
    static <T> T call(String only, long flags, Call<T> call) throws PackageManager.NameNotFoundException {
        if (LOCK == null) return call.run();
        synchronized (LOCK) {
            java.util.Map<String, PackageInfo> swapped = new java.util.HashMap<>();
            try {
                if (only != null) swap(only, STORED.get(only), flags, swapped);
                else for (var e : STORED.entrySet()) swap(e.getKey(), e.getValue(), flags, swapped);
                for (var e : swapped.entrySet()) STORED.put(e.getKey(), trimmed(e.getValue(), flags));  // an existing key: no structural change
                return call.run();
            } finally {
                for (var e : swapped.entrySet()) STORED.put(e.getKey(), e.getValue());
            }
        }
    }

    private static void swap(String name, PackageInfo info, long flags, java.util.Map<String, PackageInfo> swapped) {
        if (info == null) return;
        if ((info.activities != null && (flags & PackageManager.GET_ACTIVITIES) == 0) || (info.receivers != null && (flags & PackageManager.GET_RECEIVERS) == 0)
                || (info.services != null && (flags & PackageManager.GET_SERVICES) == 0) || (info.providers != null && (flags & PackageManager.GET_PROVIDERS) == 0)
                || ((info.permissions != null || info.requestedPermissions != null) && (flags & PackageManager.GET_PERMISSIONS) == 0))
            swapped.put(name, info);
    }

    /**
     * A shallow copy without the component arrays the flags leave out (Robolectric's applyFlagsToComponentInfoList drops them anyway) and, as Android's
     * PackageInfoUtils, without the permissions unless GET_PERMISSIONS asks for them (Play services' 392 requested ones: 38 KB a copy).
     */
    private static PackageInfo trimmed(PackageInfo info, long flags) {
        PackageInfo copy = new PackageInfo();
        try { for (java.lang.reflect.Field f : FIELDS) f.set(copy, f.get(info)); }
        catch (IllegalAccessException impossible) { throw new IllegalStateException(impossible); }
        if ((flags & PackageManager.GET_ACTIVITIES) == 0) copy.activities = null;
        if ((flags & PackageManager.GET_RECEIVERS) == 0) copy.receivers = null;
        if ((flags & PackageManager.GET_SERVICES) == 0) copy.services = null;
        if ((flags & PackageManager.GET_PROVIDERS) == 0) copy.providers = null;
        if ((flags & PackageManager.GET_PERMISSIONS) == 0) {  // as PackageInfoUtils.generate: only with GET_PERMISSIONS (Robolectric copies them always)
            copy.permissions = null; copy.requestedPermissions = null; copy.requestedPermissionsFlags = null;
        }
        return copy;
    }
}
