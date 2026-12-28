package apklayer.host;

import android.app.Activity;
import android.content.pm.ActivityInfo;
import android.content.res.Configuration;
import android.os.Handler;
import android.os.Looper;
import java.util.Map;
import java.util.WeakHashMap;
import java.util.function.BiConsumer;
import java.util.function.Predicate;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.util.ReflectionHelpers;

/**
 * A resized window and the activities that do not declare the change in their configChanges: relaunched as Android does (saved state to a new
 * instance), so an app that lays out once takes the new size. While the size still moves (a drag) they are only resized in place
 * (HostConfiguration.resize); the relaunch comes once it has settled, and compares with what the activity was last told, so a drag that ends
 * where it started relaunches nothing. As on Android, a size change inside the app's resource buckets (no sw/w/h/layout-size threshold
 * crossed) or of an unresizeable activity does not relaunch. Never while the window is fullscreen because the app hid the system bars: on a
 * device that changes no configuration.
 */
final class ResizeRelaunch {
    private ResizeRelaunch() {}

    private static final long SETTLE_MS = 300;
    private static final int SIZE_CHANGES = ActivityInfo.CONFIG_ORIENTATION | ActivityInfo.CONFIG_SCREEN_SIZE | ActivityInfo.CONFIG_SMALLEST_SCREEN_SIZE
            | ActivityInfo.CONFIG_SCREEN_LAYOUT | ActivityInfo.CONFIG_DENSITY;

    /** The configuration each activity was launched with or has handled. */
    private static final Map<Activity, Configuration> reported = new WeakHashMap<>();
    private static boolean immersive;
    private static Handler main;
    private static Runnable pending;

    /** The window goes (or stops being) fullscreen at the app's own request. */
    static void immersive(boolean on) { immersive = on; }

    /** A rotation or a settings change has handed every activity the whole configuration already. */
    static void forget() { reported.clear(); }

    /** Before the new size is applied: what each activity not seen yet knows now. */
    static void resizing(java.util.Collection<? extends ActivityController<? extends Activity>> stack) {
        Configuration now = HostConfiguration.global().getConfiguration();
        for (var c : stack) reported.putIfAbsent(c.get(), new Configuration(now));
    }

    /** The bits Android would relaunch this activity for, 0: it stays (and takes the new configuration as what it was told). */
    static int changes(Activity a) {
        Configuration before = reported.get(a);
        if (before == null || immersive || a.isFinishing() || a.isDestroyed()) return 0;
        Configuration now = HostConfiguration.global().getConfiguration();
        int diff = before.diff(now) & SIZE_CHANGES;
        if (diff == 0) return 0;
        ActivityInfo info = ReflectionHelpers.getField(a, "mActivityInfo");
        if ((diff & ~info.getRealConfigChanged()) == 0 || !ActivityInfo.isResizeableMode(info.resizeMode)) {
            reported.put(a, new Configuration(now));
            return 0;
        }
        try {
            Configuration[] sizes = ReflectionHelpers.callInstanceMethod(a.getAssets(), "getResourceConfigurations");
            diff = android.window.SizeConfigurationBuckets.filterDiff(diff, before, now, new android.window.SizeConfigurationBuckets(sizes));
        } catch (RuntimeException e) {
            System.out.println("[apklayer] size buckets unknown: " + e);
        }
        return (diff & ~info.getRealConfigChanged()) != 0 ? diff : 0;
    }

    /** After the new size is applied: relaunches once no further one has come for a moment. Stopped activities wait for their restart. */
    static void settle(java.util.Collection<? extends ActivityController<? extends Activity>> stack, Predicate<Activity> asleep,
                       BiConsumer<ActivityController<? extends Activity>, Activity> recreated) {
        if (main == null) main = new Handler(Looper.getMainLooper());
        if (pending != null) main.removeCallbacks(pending);
        pending = () -> {
            for (var c : new java.util.ArrayList<>(stack)) {
                Activity old = c.get();
                int changes = asleep.test(old) ? 0 : changes(old);
                if (changes == 0) continue;
                try {
                    var res = HostConfiguration.global();
                    c.configurationChange(new Configuration(res.getConfiguration()), res.getDisplayMetrics(), changes);
                    if (c.get() == old) continue;
                    System.out.println("[apklayer] resize: recreated " + old.getClass().getName() + " changes=0x" + Integer.toHexString(changes));
                    recreated.accept(c, old);
                } catch (Throwable e) {
                    System.out.println("[apklayer] configuration change failed: " + e);
                    e.printStackTrace(System.out);
                }
            }
        };
        main.postDelayed(pending, SETTLE_MS);
    }
}
