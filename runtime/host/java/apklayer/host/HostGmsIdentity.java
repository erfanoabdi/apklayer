package apklayer.host;

import android.os.Build;
import java.util.HashMap;
import java.util.Map;
import org.robolectric.util.ReflectionHelpers;

/**
 * A certified device's identity for Play services' own processes: the device check-in (the main process com.google.android.gms, which reports the
 * device to Google and drives Play Protect certification) and DroidGuard (com.google.android.gms.unstable, where Play Integrity's attestation runs).
 * Google certifies devices by their build fingerprint, and apklayer's own ("lineage/lineage_desktop/desktop", a Linux desktop) is no certified device.
 * Every other process, apps and games included, keeps the instance's identity (bridge/native/apklayer.prop: no Pixel identity for apps, owner
 * 2026-12-13). As custom ROMs and PlayIntegrityFix do it: Build's fields and the matching ro.* reads, in those processes only.
 *
 * <p>The values are properties of the instance (bridge/native/apklayer.prop; `apklayer prop set apklayer.gms.fingerprint ...` for another one,
 * `apklayer prop set apklayer.gms.fingerprint ""` turns it off). The processes are apklayer.gms.processes (comma-separated; default below). Pixel
 * Beta fingerprints stop being accepted some weeks after their release: tools/gms-fingerprint.sh reads the current one. The process's natives see
 * the same values (bridge/native/properties.c's per-process overlay).
 */
final class HostGmsIdentity {
    private HostGmsIdentity() {}

    /** The GMS processes that present the certified device: the check-in (main) process and DroidGuard; apklayer.gms.processes overrides it. */
    static final String DEFAULT_PROCESSES = "com.google.android.gms,com.google.android.gms.unstable";

    /** True once this process presents the certified device, for callers whose behaviour must follow the spoof. */
    static boolean active;

    /** In a GMS process named by apklayer.gms.processes: Build and SystemProperties answer the certified device. Call after HostBuild.install. */
    static void install() {
        String here = System.getProperty("apklayer.processname", System.getProperty("apklayer.package"));
        String processes = android.os.SystemProperties.get("apklayer.gms.processes");
        if (processes.isEmpty()) processes = DEFAULT_PROCESSES;
        if (here == null || !java.util.Arrays.asList(processes.split(",")).contains(here)) return;
        // A hardwired GSF Android ID (apklayer.gms.android_id): the device id Google ties Play Protect certification to. GMS normally gets it from a
        // check-in (which apklayer does not complete), then keeps it in gservices.db; pinning it keeps one stable id across data clears and instances,
        // so a one-time registration at google.com/android/uncertified sticks. Only the main GMS process owns that db. Empty turns it off.
        if ("com.google.android.gms".equals(here)) pinAndroidId(android.os.SystemProperties.get("apklayer.gms.android_id"));
        String fingerprint = android.os.SystemProperties.get("apklayer.gms.fingerprint");
        // brand/product/device:release/id/incremental:type/tags
        String[] f = fingerprint.split("[/:]");
        if (f.length != 8) {
            if (!fingerprint.isEmpty()) System.out.println("[apklayer] gms identity: not a fingerprint: " + fingerprint);
            return;
        }
        String manufacturer = android.os.SystemProperties.get("apklayer.gms.manufacturer"), model = android.os.SystemProperties.get("apklayer.gms.model");
        String patch = android.os.SystemProperties.get("apklayer.gms.security_patch");
        Map<String, String> props = new HashMap<>();
        build(props, "FINGERPRINT", fingerprint, "ro.build.fingerprint", "ro.system.build.fingerprint", "ro.vendor.build.fingerprint", "ro.product.build.fingerprint",
                "ro.system_ext.build.fingerprint", "ro.odm.build.fingerprint", "ro.bootimage.build.fingerprint");
        build(props, "BRAND", f[0], "ro.product.brand", "ro.product.system.brand", "ro.product.vendor.brand", "ro.product.product.brand");
        build(props, "PRODUCT", f[1], "ro.product.name", "ro.product.system.name", "ro.product.vendor.name", "ro.product.product.name");
        build(props, "DEVICE", f[2], "ro.product.device", "ro.product.system.device", "ro.product.vendor.device", "ro.product.product.device", "ro.build.product");
        build(props, "ID", f[4], "ro.build.id");
        build(props, "TYPE", f[6], "ro.build.type");
        build(props, "TAGS", f[7], "ro.build.tags");
        if (!manufacturer.isEmpty()) build(props, "MANUFACTURER", manufacturer, "ro.product.manufacturer", "ro.product.system.manufacturer", "ro.product.vendor.manufacturer");
        if (!model.isEmpty()) build(props, "MODEL", model, "ro.product.model", "ro.product.system.model", "ro.product.vendor.model", "ro.product.product.model");
        set(Build.VERSION.class, "INCREMENTAL", f[5]);
        props.put("ro.build.version.incremental", f[5]);
        if (!patch.isEmpty()) { set(Build.VERSION.class, "SECURITY_PATCH", patch); props.put("ro.build.version.security_patch", patch); }
        set(Build.class, "IS_USER", "user".equals(f[6]));
        set(Build.class, "IS_USERDEBUG", "userdebug".equals(f[6]));
        set(Build.class, "IS_ENG", "eng".equals(f[6]));
        // the process's natives (DroidGuard's own code reads ro.* through __system_property_*) and SystemProperties: properties.c's overlay;
        // the Java overlay answers too, should the native runtime be missing
        int nativeSet = 0;
        for (Map.Entry<String, String> e : props.entrySet()) if (NativeLoader.ownProperty(e.getKey(), e.getValue())) nativeSet++;
        ShadowHostSystemProperties.overlay = Map.copyOf(props);
        active = true;
        System.out.println("[apklayer] gms identity (" + here + "): " + fingerprint + " (" + nativeSet + "/" + props.size()
                + " for natives; native ro.build.fingerprint=" + ShadowHostSystemProperties.fromStore("ro.build.fingerprint") + ")");
    }

    /** Pin gservices.db's android_id to a fixed GSF Android ID. Runs in the main GMS process before its GServices provider reads the db. */
    private static void pinAndroidId(String id) {
        if (id == null || id.isEmpty()) return;
        try {
            String data = System.getProperty("apklayer.data");
            if (data == null) { System.out.println("[apklayer] gms identity: no apklayer.data, cannot pin android_id"); return; }
            java.io.File db = findGservices(new java.io.File(data), 4);
            if (db == null) { db = new java.io.File(data, "app/databases/gservices.db"); db.getParentFile().mkdirs(); }  // not created yet: the standard path
            android.database.sqlite.SQLiteDatabase d = android.database.sqlite.SQLiteDatabase.openOrCreateDatabase(db, null);
            try {
                d.execSQL("CREATE TABLE IF NOT EXISTS main (name TEXT PRIMARY KEY, value TEXT)");
                d.execSQL("INSERT OR REPLACE INTO main (name, value) VALUES ('android_id', ?)", new Object[] {id});
            } finally { d.close(); }
            System.out.println("[apklayer] gms identity: pinned android_id=" + id + " in " + db);
        } catch (Throwable t) { System.out.println("[apklayer] gms identity: android_id pin failed: " + t); }
    }

    /** Find gservices.db under a GMS data dir (its location varies: .../app/databases/gservices.db), bounded depth. */
    private static java.io.File findGservices(java.io.File dir, int depth) {
        if (depth < 0 || dir == null) return null;
        java.io.File[] kids = dir.listFiles();
        if (kids == null) return null;
        for (java.io.File k : kids) if (k.isFile() && k.getName().equals("gservices.db")) return k;
        for (java.io.File k : kids) if (k.isDirectory()) { java.io.File hit = findGservices(k, depth - 1); if (hit != null) return hit; }
        return null;
    }

    private static void build(Map<String, String> props, String field, String value, String... keys) {
        set(Build.class, field, value);
        for (String k : keys) props.put(k, value);
    }

    private static void set(Class<?> owner, String field, Object value) {
        try { ReflectionHelpers.setStaticField(owner, field, value); }
        catch (RuntimeException unavailable) { System.out.println("[apklayer] gms identity: Build." + field + ": " + unavailable.getMessage()); }
    }
}
