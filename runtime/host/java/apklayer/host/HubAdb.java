package apklayer.host;

import android.content.ContentResolver;
import android.net.Uri;
import android.provider.Settings;
import java.io.PrintWriter;
import org.robolectric.RuntimeEnvironment;

/**
 * `adb shell settings get|put|delete|list <global|secure|system> ...` (cli/adb_system.cpp): the hub's Settings provider, the one apps' Settings.* read. The CLI
 * calls the hub's dump with {"settings", verb, namespace, ...}; a failure is one line "ERROR: <reason>".
 */
final class HubAdb {
    private HubAdb() {}

    /** The static maps of Robolectric's store of one namespace (ShadowSettings.ShadowGlobal/Secure/System). */
    private static void stores(String space, java.util.function.Consumer<java.util.Map<?, ?>> each) throws ReflectiveOperationException {
        Class<?> store = Class.forName("org.robolectric.shadows.ShadowSettings$Shadow" + Character.toUpperCase(space.charAt(0)) + space.substring(1));
        for (java.lang.reflect.Field f : store.getDeclaredFields()) {
            if (!java.lang.reflect.Modifier.isStatic(f.getModifiers()) || !java.util.Map.class.isAssignableFrom(f.getType())) continue;
            f.setAccessible(true);
            each.accept((java.util.Map<?, ?>) f.get(null));
        }
    }

    private static void collect(java.util.Map<String, String> all, java.util.Map<?, ?> map) {
        for (java.util.Map.Entry<?, ?> e : map.entrySet())
            if (e.getValue() instanceof java.util.Map<?, ?> nested) collect(all, nested);
            else if (e.getValue() instanceof java.util.Optional<?> o && o.isEmpty()) continue;
            else if (e.getKey() instanceof String key) all.put(key, e.getValue() instanceof java.util.Optional<?> o ? String.valueOf(o.orElse(null)) : String.valueOf(e.getValue()));
    }

    static void settings(int callerPid, PrintWriter out, String[] args) {
        if (!HubDirectory.sameUser(callerPid)) { out.println("ERROR: a caller of another user"); return; }
        long identity = android.os.Binder.clearCallingIdentity();  // adb's shell may write; SettingsProvider refused the CLI's uid
        try {
            if (args.length < 3) { out.println("ERROR: usage: settings get|put|delete|list <global|secure|system> [key [value]]"); return; }
            ContentResolver cr = RuntimeEnvironment.getApplication().getContentResolver();
            String verb = args[1], space = args[2];
            Uri uri = switch (space) {
                case "global" -> Settings.Global.CONTENT_URI;
                case "secure" -> Settings.Secure.CONTENT_URI;
                case "system" -> Settings.System.CONTENT_URI;
                default -> null;
            };
            if (uri == null) { out.println("ERROR: unknown namespace " + space); return; }
            if (verb.equals("list")) {  // the SettingsProvider's rows; without one, Robolectric's settings store: its static maps of the namespace
                java.util.TreeMap<String, String> all = new java.util.TreeMap<>();
                try {  // `call` is what Settings.* use: the authority is not resolvable for a query here
                    android.os.Bundle rows = cr.call(uri, "LIST_" + space, null, null);
                    java.util.List<String> lines = rows == null ? null : rows.getStringArrayList("result_settings_list");
                    if (lines != null) for (String line : lines) all.put(line.substring(0, line.indexOf('=')), line.substring(line.indexOf('=') + 1));
                } catch (IllegalArgumentException noProvider) {}
                try { stores(space, map -> collect(all, map)); } catch (ReflectiveOperationException failure) { out.println("ERROR: " + failure); return; }
                all.forEach((k, v) -> out.println(k + "=" + v));
                return;
            }
            if (args.length < 4) { out.println("ERROR: a key is needed"); return; }
            String key = args[3];
            switch (verb) {
                case "get" -> {
                    String v = switch (space) { case "global" -> Settings.Global.getString(cr, key); case "secure" -> Settings.Secure.getString(cr, key); default -> Settings.System.getString(cr, key); };
                    out.println(v == null ? "null" : v);
                }
                case "put" -> {
                    if (args.length < 5) { out.println("ERROR: a value is needed"); return; }
                    boolean ok = switch (space) { case "global" -> Settings.Global.putString(cr, key, args[4]); case "secure" -> Settings.Secure.putString(cr, key, args[4]); default -> Settings.System.putString(cr, key, args[4]); };
                    if (!ok) out.println("ERROR: not written");
                }
                case "delete" -> {  // the store keeps an empty entry: get answers null, list skips it
                    switch (space) { case "global" -> Settings.Global.putString(cr, key, null); case "secure" -> Settings.Secure.putString(cr, key, null); default -> Settings.System.putString(cr, key, null); }
                    out.println("Deleted 1 rows");
                }
                default -> out.println("ERROR: unknown verb " + verb);
            }
        } catch (RuntimeException failure) { out.println("ERROR: " + failure); }
        finally { android.os.Binder.restoreCallingIdentity(identity); }
    }
}
