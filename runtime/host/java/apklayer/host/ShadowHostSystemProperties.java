package apklayer.host;

import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowSystemProperties;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Method;
import java.util.concurrent.ConcurrentHashMap;

/**
 * android.os.SystemProperties over the instance's property store (libandroid_runtime's natives, the store the natives and `apklayer prop` use):
 * every key, not only the build keys Robolectric's build.prop has (ro.treble.enabled, ro.hardware.egl, persist.*, what `apklayer prop set` set).
 * Until the device runtime has registered the natives (Robolectric's own setup) and in a JVM without it, Robolectric's in-memory values answer.
 */
@Implements(className = "android.os.SystemProperties", isInAndroidSdk = false)  // the handle and change-callback natives stay Robolectric's no-ops
public class ShadowHostSystemProperties extends ShadowSystemProperties {
    private static final Object MISSING = new Object();
    /** The original natives (Robolectric's renamed `$$robo$$` methods), looked up once each: a property read reflected per call before. */
    private static final ConcurrentHashMap<String, Method> ORIGINALS = new ConcurrentHashMap<>();
    /** Values this process answers in place of the store's (HostGmsIdentity: the certified device in DroidGuard's process), empty elsewhere. */
    static volatile java.util.Map<String, String> overlay = java.util.Map.of();

    @Implementation protected static String native_get(String key) { return native_get(key, ""); }  // the original's (Robolectric's answers from its map)
    @Implementation protected static String native_get(String key, String def) {
        String own = overlay.get(key);
        if (own != null) return own;
        Object value = store("native_get", STRING_STRING, key, def);
        return value != MISSING ? (String) value : ShadowSystemProperties.native_get(key, def);
    }
    @Implementation protected static int native_get_int(String key, int def) {
        Object value = store("native_get_int", STRING_INT, key, def);
        return value != MISSING ? (Integer) value : ShadowSystemProperties.native_get_int(key, def);
    }
    @Implementation protected static long native_get_long(String key, long def) {
        Object value = store("native_get_long", STRING_LONG, key, def);
        return value != MISSING ? (Long) value : ShadowSystemProperties.native_get_long(key, def);
    }
    @Implementation protected static boolean native_get_boolean(String key, boolean def) {
        Object value = store("native_get_boolean", STRING_BOOLEAN, key, def);
        return value != MISSING ? (Boolean) value : ShadowSystemProperties.native_get_boolean(key, def);
    }
    @Implementation protected static void native_set(String key, String value) {
        if (store("native_set", STRING_STRING, key, value) == MISSING) ShadowSystemProperties.native_set(key, value);
    }

    /** The store's answer as the natives give it, past this process's Java overlay; null before the natives are registered. */
    static String fromStore(String key) {
        Object value = store("native_get", STRING_STRING, key, "");
        return value != MISSING ? (String) value : null;
    }

    private static final Class<?>[] STRING_STRING = {String.class, String.class}, STRING_INT = {String.class, int.class},
            STRING_LONG = {String.class, long.class}, STRING_BOOLEAN = {String.class, boolean.class};

    /** The original native's answer, MISSING while it is not registered. */
    private static Object store(String name, Class<?>[] types, Object... args) {
        Method m = ORIGINALS.get(name);
        try {
            if (m == null) {
                Class<?> c = Class.forName("android.os.SystemProperties", false, Shadow.class.getClassLoader());
                m = c.getDeclaredMethod(Shadow.directNativeMethodName("android.os.SystemProperties", name), types);
                m.setAccessible(true);
                ORIGINALS.put(name, m);
            }
            return m.invoke(null, args);
        } catch (InvocationTargetException e) {
            Throwable cause = e.getCause();
            if (cause instanceof UnsatisfiedLinkError) return MISSING;
            if (cause instanceof RuntimeException r) throw r;
            if (cause instanceof Error err) throw err;
            throw new RuntimeException(cause);
        } catch (ReflectiveOperationException e) {
            throw new RuntimeException(e);
        }
    }
}
