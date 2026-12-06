package apklayer.host;

import android.app.Application;
import android.content.pm.ApplicationInfo;
import android.graphics.HardwareRenderer;
import java.io.File;

/**
 * ActivityThread.handleLaunchActivity's HardwareRenderer.preload(): HWUI's RenderThread starts and loads the GPU driver while the first activity is
 * still being set up. Without it the first draw did that, and the UI thread waited for it (first frame about 0.4 s later on an NVIDIA desktop). For app windows only: a
 * component host draws nothing. An app that is not hardware accelerated as a whole keeps the driver's load at its first accelerated draw.
 */
final class HostRendererPreload {
    private HostRendererPreload() {}

    static void start(ApplicationInfo info) {
        setupDiskCache(org.robolectric.RuntimeEnvironment.getApplication());
        if ((info.flags & ApplicationInfo.FLAG_HARDWARE_ACCELERATED) == 0) return;
        HardwareRenderer.preload();
        StartTrace.mark("renderer preload asked");
    }

    /**
     * ActivityThread.setupGraphicsSupport's HardwareRenderer.setupDiskCache, which Robolectric's setup never runs: HWUI's Skia shader cache and
     * the EGL blob cache (ANGLE's translated programs and Vulkan pipelines) live in the app's code cache as on a device. Without them every
     * process compiled each shader again on its RenderThread at its first use (first frame, first scroll of a new view). Before the RenderThread
     * starts its GPU context (preload), which reads them.
     */
    private static void setupDiskCache(Application app) {
        try {
            File dir = app.createDeviceProtectedStorageContext().getCodeCacheDir();
            if (dir != null) HardwareRenderer.setupDiskCache(dir);
        } catch (RuntimeException e) {
            System.out.println("[apklayer] no shader disk cache: " + e);
        }
    }
}
