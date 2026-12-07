package apklayer.host;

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

    private static boolean started, cached;

    /** Once (AppHost asks before Application.onCreate when it can, and after it); the shader disk cache is set up first, also once. */
    static synchronized void start(ApplicationInfo app) {
        if (!cached && app.dataDir != null) { cached = true; diskCache(app); }
        if (started || (app.flags & ApplicationInfo.FLAG_HARDWARE_ACCELERATED) == 0) return;
        started = true;
        HardwareRenderer.preload();
        StartTrace.mark("renderer preload asked");
    }

    /**
     * ActivityThread.setupGraphicsSupport's HardwareRenderer.setupDiskCache(codeCacheDir): the EGL blob cache (ANGLE's translated shaders, program
     * binaries and Vulkan pipeline cache) and Skia's shader and pipeline caches persist in the app's code_cache, as on a device. apklayer never ran
     * handleBindApplication, so every start compiled every shader again. Before the RenderThread's first context (preload): Android's loader and
     * Skia read the files at the caches' first use. APKLAYER_SHADER_DISK_CACHE=0: off.
     */
    private static void diskCache(ApplicationInfo app) {
        if ("0".equals(System.getenv("APKLAYER_SHADER_DISK_CACHE")) || app.dataDir == null) return;
        File dir = new File(app.dataDir, "code_cache");
        if (!dir.isDirectory() && !dir.mkdirs()) return;
        try {
            HardwareRenderer.setupDiskCache(dir);
            StartTrace.mark("shader disk cache set");
        } catch (Throwable t) {  // UnsatisfiedLinkError: no HWUI in this process
            System.out.println("[apklayer] shader disk cache: " + t);
        }
    }
}
