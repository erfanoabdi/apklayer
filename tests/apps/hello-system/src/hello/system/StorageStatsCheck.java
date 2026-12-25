package hello.system;

import android.app.usage.StorageStats;
import android.app.usage.StorageStatsManager;
import android.content.Context;
import android.os.Process;
import android.os.storage.StorageManager;
import java.io.File;
import java.nio.file.Files;

/** A file manager's storage page: the volume's size and free space, and this app's own code, data and cache sizes; another app's are refused without PACKAGE_USAGE_STATS. */
final class StorageStatsCheck implements Check {
    @Override public String run(Context context) throws Exception {
        StorageStatsManager stats = context.getSystemService(StorageStatsManager.class);
        long total = stats.getTotalBytes(StorageManager.UUID_DEFAULT), free = stats.getFreeBytes(StorageManager.UUID_DEFAULT);
        Check.require(total > 0 && free > 0 && free <= context.getDataDir().getTotalSpace(), "volume " + free + " free of " + total + " (file system " + context.getDataDir().getTotalSpace() + ")");
        File cached = new File(context.getCacheDir(), "storagestats.bin");
        Files.write(cached.toPath(), new byte[200_000]);
        try {
            StorageStats own = stats.queryStatsForPackage(StorageManager.UUID_DEFAULT, context.getPackageName(), Process.myUserHandle());
            Check.require(own.getAppBytes() > 0 && own.getCacheBytes() >= 200_000 && own.getDataBytes() >= own.getCacheBytes(),
                    "package " + own.getAppBytes() + "/" + own.getDataBytes() + "/" + own.getCacheBytes());
            try { stats.getTotalBytes(java.util.UUID.randomUUID()); throw new AssertionError("an unknown volume has a size"); }
            catch (java.io.IOException expected) { /* as on Android */ }
            // another app's sizes and the user's need PACKAGE_USAGE_STATS (StorageStatsService.enforceStatsPermission)
            try { stats.queryStatsForPackage(StorageManager.UUID_DEFAULT, "hello.accounts", Process.myUserHandle()); throw new AssertionError("another app's stats without PACKAGE_USAGE_STATS (its uid " + context.getPackageManager().getApplicationInfo("hello.accounts", 0).uid + ", own " + Process.myUid() + ", permission " + context.checkSelfPermission(android.Manifest.permission.PACKAGE_USAGE_STATS) + ")"); }
            catch (SecurityException expected) { /* as on Android */ }
            try { stats.queryStatsForUser(StorageManager.UUID_DEFAULT, Process.myUserHandle()); throw new AssertionError("the user's stats without PACKAGE_USAGE_STATS"); }
            catch (SecurityException expected) { /* as on Android */ }
            // Settings' Clear cache and Clear storage: an app may clear its own cache; another's need the signature permissions
            java.lang.reflect.Method clearCache = null, clearData = android.app.ActivityManager.class.getMethod("clearApplicationUserData", String.class, Class.forName("android.content.pm.IPackageDataObserver"));
            for (java.lang.reflect.Method m : android.content.pm.PackageManager.class.getMethods()) if (m.getName().equals("deleteApplicationCacheFiles")) clearCache = m;
            refused(clearCache, context.getPackageManager(), "cache");
            refused(clearData, context.getSystemService(android.app.ActivityManager.class), "data");
            clearCache.invoke(context.getPackageManager(), context.getPackageName(), null);
            for (int i = 0; i < 100 && cached.exists(); i++) Thread.sleep(50);
            Check.require(!cached.exists(), "own cache not cleared");
            return "volume " + total / (1 << 30) + " GB, " + free / (1 << 20) + " MiB free; app " + own.getAppBytes() / 1024 + " KiB code, "
                    + own.getDataBytes() / 1024 + " KiB data, " + own.getCacheBytes() / 1024 + " KiB cache";
        } finally { cached.delete(); }
    }

    private static void refused(java.lang.reflect.Method method, Object manager, String what) throws Exception {
        try { method.invoke(manager, "hello.accounts", null); throw new AssertionError("another app's " + what + " cleared without permission"); }
        catch (java.lang.reflect.InvocationTargetException refused) { Check.require(refused.getCause() instanceof SecurityException, what + ": " + refused.getCause()); }
    }
}
