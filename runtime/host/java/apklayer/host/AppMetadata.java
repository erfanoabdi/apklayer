package apklayer.host;

import android.app.Application;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import java.awt.image.BufferedImage;
import java.io.IOException;
import java.io.Writer;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.List;
import java.util.Properties;
import javax.imageio.ImageIO;
import org.robolectric.annotation.Config;

/** APK launcher metadata, shared by install and launch. */
final class AppMetadata {
    private static ResolveInfo launcher(Application app) {
        return launcher(app, 0);
    }

    private static ResolveInfo launcher(Application app, int flags) {
        Intent query = new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER).setPackage(app.getPackageName());
        List<ResolveInfo> found = app.getPackageManager().queryIntentActivities(query, flags);
        return found.isEmpty() ? null : found.get(0);
    }

    /** What `apklayer run <package>` opens. With no enabled launcher activity, the one its app disabled: Play services' Google settings page
     * (a phone's Settings app links to it) opens instead of failing (ActivityTask.componentInfo). The desktop entry and label keep to enabled ones. */
    static Intent launcherIntent(Application app) {
        ResolveInfo resolved = launcher(app);
        if (resolved == null) resolved = launcher(app, PackageManager.MATCH_DISABLED_COMPONENTS);
        if (resolved == null) throw new IllegalStateException("No launcher activity in " + app.getPackageName());
        return new Intent(Intent.ACTION_MAIN).addCategory(Intent.CATEGORY_LAUNCHER)
                .setClassName(app.getPackageName(), resolved.activityInfo.name);
    }

    /** The app's service of this interface (an action behind its bind permission): its class name, "" for none. */
    private static String service(PackageManager pm, String pkg, String action, String permission) {
        for (ResolveInfo found : pm.queryIntentServices(new Intent(action).setPackage(pkg), 0))
            if (permission.equals(found.serviceInfo.permission)) return found.serviceInfo.name;
        return "";
    }

    /** The car launcher's categories of the app (`apklayer car launcher`): a MAIN activity with CATEGORY_CAR_LAUNCHER / APP_MAPS / APP_MUSIC / APP_MESSAGING, or the manifest's app category (maps, audio). */
    static String carCategories(Application app) {
        PackageManager pm = app.getPackageManager();
        java.util.Set<String> found = new java.util.LinkedHashSet<>();
        String[][] known = {{Intent.CATEGORY_CAR_LAUNCHER, "car"}, {Intent.CATEGORY_APP_MAPS, "maps"}, {Intent.CATEGORY_APP_MUSIC, "music"}, {Intent.CATEGORY_APP_MESSAGING, "messaging"}};
        for (String[] c : known)
            if (!pm.queryIntentActivities(new Intent(Intent.ACTION_MAIN).addCategory(c[0]).setPackage(app.getPackageName()), 0).isEmpty()) found.add(c[1]);
        int category = app.getApplicationInfo().category;
        if (category == android.content.pm.ApplicationInfo.CATEGORY_MAPS) found.add("maps");
        if (category == android.content.pm.ApplicationInfo.CATEGORY_AUDIO) found.add("music");
        return String.join(";", found);
    }

    /** What a launcher shows: the launcher activity's label (falls back to the app's). */
    static String label(Application app) {
        ResolveInfo resolved = launcher(app);
        return String.valueOf(resolved == null ? app.getPackageManager().getApplicationLabel(app.getApplicationInfo())
                : resolved.loadLabel(app.getPackageManager()));
    }

    /**
     * Install-time metadata (PLAN archive D19): info.properties plus the launcher icon rendered by the
     * framework's own drawable code (adaptive icons included) as a 256 px PNG.
     */
    static void describe(Application app, Path dir) {
        try {
            PackageManager pm = app.getPackageManager();
            ResolveInfo launcher = launcher(app);
            PackageInfo pkg = pm.getPackageInfo(app.getPackageName(), 0);
            Properties info = new Properties();
            info.setProperty("package", app.getPackageName());
            info.setProperty("label", label(app));
            info.setProperty("launcher", launcher == null ? "" : launcher.activityInfo.name);
            info.setProperty("versionName", pkg.versionName == null ? "" : pkg.versionName);  // no android:versionName: none, not "null"
            info.setProperty("versionCode", String.valueOf(pkg.getLongVersionCode()));
            info.setProperty("targetSdk", String.valueOf(app.getApplicationInfo().targetSdkVersion));
            List<ManifestFilters.Filter> filters = ManifestFilters.read(app);
            for (int i = 0; i < filters.size(); i++) info.setProperty("filter." + i, filters.get(i).encode()); // for cross-app intents (PLAN archive P6)
            List<String> opens = ManifestFilters.fileTypes(app);
            for (int i = 0; i < opens.size(); i++) info.setProperty("open." + i, opens.get(i));  // the desktop's file associations (cli/filetypes.cpp)
            android.content.pm.ProviderInfo[] providers = pm.getPackageInfo(app.getPackageName(), PackageManager.GET_PROVIDERS).providers;
            info.setProperty("authorities", providers == null ? "" : String.join(";", java.util.Arrays.stream(providers).map(p -> p.authority).filter(java.util.Objects::nonNull).toList()));  // read at launch before the manifest is parsed (AppEnvironment)
            info.setProperty("autofillService", service(pm, app.getPackageName(), HubAutofill.ACTION, HubAutofill.PERMISSION));  // the manager's lists of services to choose (apklayer services)
            info.setProperty("carCategories", carCategories(app));
            info.setProperty("credentialProvider", service(pm, app.getPackageName(), HubCredentials.ACTION, HubCredentials.PERMISSION));
            try {  // <instrumentation>: "<runner>;<target package>", for `am instrument` (cli/adb_instrument.cpp)
                android.content.pm.InstrumentationInfo[] instr = pm.getPackageInfo(app.getPackageName(), PackageManager.GET_INSTRUMENTATION).instrumentation;
                info.setProperty("instrumentation", instr == null ? "" : String.join(",", java.util.Arrays.stream(instr).map(i -> i.name + ";" + i.targetPackage).toList()));
            } catch (RuntimeException | PackageManager.NameNotFoundException none) { info.setProperty("instrumentation", ""); }
            String[] requested = pm.getPackageInfo(app.getPackageName(), PackageManager.GET_PERMISSIONS).requestedPermissions;
            info.setProperty("permissions", requested == null ? "" : String.join(";", requested));  // the manager's permission list (apklayer permissions)
            // <uses-library>: install refuses a required one the build does not know (INSTALL_FAILED_MISSING_SHARED_LIBRARY); the CLI reads "missingLibraries"
            // and <uses-native-library> from target 31 on (a required one the build's public native libraries lack)
            java.io.File base = dir.resolve("base.apk").toFile();
            List<HostAppLibraries.Use> statics = HostAppLibraries.uses(base);
            HostSharedLibraries.Resolved libs = HostSharedLibraries.resolve(HostSharedLibraries.used(base, app.getApplicationInfo().targetSdkVersion), statics,
                    HostSharedLibraries.usedNative(base, app.getApplicationInfo().targetSdkVersion));
            HostAppLibraries.recordProvided(info, base);  // what it provides to apps installed after it
            // what it uses of other apps (kind:name:version, as providers record theirs): uninstall refuses a provider while a user is installed
            info.setProperty("usesStaticLibraries", String.join(";", statics.stream().map(use -> use.kind() + ":" + use.name() + ":" + use.version()).toList()));
            info.setProperty("missingLibraries", String.join(";", libs.unknown()));
            for (String absent : libs.absent()) System.out.println("[apklayer] warning: " + app.getPackageName() + " requires the shared library " + absent + ", which this runtime has no classes for");
            signer(info, dir, app.getPackageName());
            Files.createDirectories(dir);
            try (Writer out = Files.newBufferedWriter(dir.resolve("info.properties"))) {
                info.store(out, "apklayer install metadata");
            }

            int size = 256;
            Drawable icon = launcher == null ? app.getApplicationInfo().loadIcon(pm) : launcher.loadIcon(pm);
            Bitmap bitmap = Bitmap.createBitmap(size, size, Bitmap.Config.ARGB_8888);
            icon.setBounds(0, 0, size, size);
            icon.draw(new Canvas(bitmap));
            int[] px = new int[size * size];
            bitmap.getPixels(px, 0, size, 0, 0, size, size);
            BufferedImage img = new BufferedImage(size, size, BufferedImage.TYPE_INT_ARGB);
            img.setRGB(0, 0, size, size, px, 0, size);
            ImageIO.write(img, "png", dir.resolve("icon.png").toFile());
            System.out.println("[apklayer] described " + app.getPackageName() + " (" + info.getProperty("label") + ")");
        } catch (IOException | PackageManager.NameNotFoundException e) {
            throw new RuntimeException(e);
        }
    }

    /**
     * The signer of the new package (its base and every split, as PackageManagerService requires) and, on an update, whether the installed one has another
     * that its signing lineage does not continue (signerMismatch: install refuses it). An unsigned APK has signer "": install refuses it, as Android does.
     */
    private static void signer(Properties info, Path dir, String pkg) throws IOException {
        String signer = HostCertificate.digest(dir.resolve("base.apk").toFile());
        try (var files = Files.list(dir)) {
            for (Path split : files.filter(f -> f.getFileName().toString().matches("split_.*\\.apk")).sorted().toList()) {
                if (!HostCertificate.digest(split.toFile()).equals(signer)) throw new IOException(split.getFileName() + " is not signed like base.apk");
                info.setProperty("splits", (info.getProperty("splits", "").isEmpty() ? "" : info.getProperty("splits") + ",") + split.getFileName().toString().replaceAll("^split_|\\.apk$", ""));
            }
        }
        info.setProperty("signer", signer);
        String apps = System.getProperty("apklayer.apps");
        java.io.File installed = apps == null ? null : Path.of(apps, pkg, "base.apk").toFile();
        if (installed != null && installed.isFile() && !HostCertificate.canUpdate(installed, dir.resolve("base.apk").toFile())) info.setProperty("signerMismatch", "true");
    }

    private AppMetadata() {}
}
