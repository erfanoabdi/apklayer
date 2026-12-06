package apklayer.host;

import android.content.pm.ApplicationInfo;
import android.graphics.HardwareRenderer;

/**
 * ActivityThread.handleLaunchActivity's HardwareRenderer.preload(): HWUI's RenderThread starts and loads the GPU driver while the first activity is
 * still being set up. Without it the first draw did that, and the UI thread waited for it (first frame about 0.4 s later on an NVIDIA desktop). For app windows only: a
 * component host draws nothing. An app that is not hardware accelerated as a whole keeps the driver's load at its first accelerated draw.
 */
final class HostRendererPreload {
    private HostRendererPreload() {}

    private static boolean started;

    /** Once (AppHost asks before Application.onCreate when it can, and after it). */
    static synchronized void start(ApplicationInfo app) {
        if (started || (app.flags & ApplicationInfo.FLAG_HARDWARE_ACCELERATED) == 0) return;
        started = true;
        HardwareRenderer.preload();
        StartTrace.mark("renderer preload asked");
    }
}
