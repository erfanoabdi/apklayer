package apklayer.host;

import android.content.ContentResolver;
import android.database.Cursor;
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

    static void settings(int callerPid, PrintWriter out, String[] args) {
        if (!HubDirectory.sameUser(callerPid)) { out.println("ERROR: a caller of another user"); return; }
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
            if (verb.equals("list")) {
                try (Cursor c = cr.query(uri, new String[] {"name", "value"}, null, null, "name")) {
                    while (c != null && c.moveToNext()) out.println(c.getString(0) + "=" + c.getString(1));
                }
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
                case "delete" -> out.println("Deleted " + cr.delete(uri, "name=?", new String[] {key}) + " rows");
                default -> out.println("ERROR: unknown verb " + verb);
            }
        } catch (RuntimeException failure) { out.println("ERROR: " + failure); }
    }
}
