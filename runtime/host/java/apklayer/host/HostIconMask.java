package apklayer.host;

import android.app.Activity;
import android.app.Application;
import android.content.res.Resources;
import android.content.res.loader.ResourcesLoader;
import android.content.res.loader.ResourcesProvider;
import android.os.Bundle;
import java.io.File;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;

/**
 * LineageOS's round config_icon_mask (vendor/lineage/overlay/common) for the platform's apps: the framework here is AOSP's, whose mask is a square
 * (Settings' homepage icons). resources/apklayer/icon-mask/resources.arsc holds that one string under the framework's id 0x010402cd:
 * aapt2 link -I android-all.jar --stable-ids (android:string/config_icon_mask = 0x010402cd), package "android"; again when android-all moves the id.
 */
final class HostIconMask {
    private HostIconMask() {}

    static void install(Application app) {
        ResourcesLoader loader = new ResourcesLoader();
        try (InputStream in = HostIconMask.class.getResourceAsStream("/apklayer/icon-mask/resources.arsc")) {
            File dir = new File(app.getCodeCacheDir(), "apklayer-icon-mask");
            dir.mkdirs();
            // written beside and renamed: another process of the app may read it at the same time
            java.nio.file.Path part = Files.createTempFile(dir.toPath(), "resources", ".part");
            Files.copy(in, part, StandardCopyOption.REPLACE_EXISTING);
            Files.move(part, new File(dir, "resources.arsc").toPath(), StandardCopyOption.REPLACE_EXISTING, StandardCopyOption.ATOMIC_MOVE);
            loader.addProvider(ResourcesProvider.loadFromDirectory(dir.getPath(), null));
        } catch (java.io.IOException | RuntimeException e) {
            System.out.println("[apklayer] icon mask not applied: " + e);
            return;
        }
        app.getResources().addLoaders(loader);
        app.registerActivityLifecycleCallbacks(new Application.ActivityLifecycleCallbacks() {
            @Override public void onActivityPreCreated(Activity a, Bundle state) { a.getResources().addLoaders(loader); }
            @Override public void onActivityCreated(Activity a, Bundle state) {}
            @Override public void onActivityStarted(Activity a) {}
            @Override public void onActivityResumed(Activity a) {}
            @Override public void onActivityPaused(Activity a) {}
            @Override public void onActivityStopped(Activity a) {}
            @Override public void onActivitySaveInstanceState(Activity a, Bundle state) {}
            @Override public void onActivityDestroyed(Activity a) {}
        });
    }
}
