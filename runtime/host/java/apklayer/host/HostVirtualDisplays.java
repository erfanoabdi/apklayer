package apklayer.host;

import android.graphics.Rect;
import android.hardware.display.DisplayManager;
import android.hardware.display.DisplayManagerGlobal;
import android.hardware.display.IDisplayManager;
import android.hardware.display.VirtualDisplayConfig;
import android.os.IBinder;
import android.view.Surface;
import android.view.SurfaceControl;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Proxy;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import org.robolectric.annotation.internal.DoNotInstrument;
import org.robolectric.shadows.VirtualDisplays;

/**
 * DisplayManager.createVirtualDisplay made real: Robolectric's display manager only records the display (an id, a DisplayInfo, the Surface ignored).
 * A wrapper around DisplayManagerGlobal's IDisplayManager also makes a SurfaceFlinger virtual display for each one (display_runtime.c: libgui's
 * createVirtualDisplay) whose output is the app's Surface (MediaCodec's input Surface, an ImageReader's) at the display's size, on a layer stack of
 * its own; WindowSurface puts the windows of the Android display on that stack (VirtualDisplays.STACKS), so a Presentation, or any window added to
 * the display, is composed into the Surface by SurfaceFlinger.
 */
@DoNotInstrument
final class HostVirtualDisplays {
    private HostVirtualDisplays() {}

    private static native IBinder nativeCreate(String name, boolean secure);
    private static native void nativeDestroy(IBinder token);

    private record Display(IBinder token, int id, int stack) {}

    private static final Map<Object, Display> displays = new ConcurrentHashMap<>();  // by IVirtualDisplayCallback

    static void install() {
        try {
            DisplayManagerGlobal global = DisplayManagerGlobal.getInstance();
            java.lang.reflect.Field field = DisplayManagerGlobal.class.getDeclaredField("mDm");
            field.setAccessible(true);
            IDisplayManager real = (IDisplayManager) field.get(global);
            field.set(global, Proxy.newProxyInstance(IDisplayManager.class.getClassLoader(), new Class<?>[] {IDisplayManager.class}, (proxy, method, args) -> {
                Object result;
                try { result = method.invoke(real, args); }
                catch (InvocationTargetException e) { throw e.getCause(); }
                try {
                    switch (method.getName()) {
                        case "createVirtualDisplay" -> { if (args[0] instanceof VirtualDisplayConfig c) create(args[1], (Integer) result, c); }
                        case "resizeVirtualDisplay" -> resize(args[0], (Integer) args[1], (Integer) args[2]);
                        case "setVirtualDisplaySurface" -> surface(args[0], (Surface) args[1]);
                        case "releaseVirtualDisplay" -> release(args[0]);
                        default -> { }
                    }
                } catch (UnsatisfiedLinkError | RuntimeException e) {  // the app's display is Robolectric's own then: it still runs
                    System.err.println("[vdisplay] " + method.getName() + ": " + e);
                }
                return result;
            }));
        } catch (ReflectiveOperationException | RuntimeException e) {
            System.err.println("[vdisplay] not installed: " + e);
        }
    }

    /**
     * SurfaceFlinger's debug transaction 1021: HAL virtual displays off for the displays made from now on. The window sinks (libapklayer_vdisplay) turn them
     * on again just before their own display; the composer's GPU copy takes only RGBA windows, and an encoder's input Surface (YUV) made SurfaceFlinger abort
     * with "output buffer not gpu writeable".
     */
    private static void composeOnGpu() {
        android.os.Parcel data = android.os.Parcel.obtain(), reply = android.os.Parcel.obtain();
        try {
            IBinder flinger = RealBinder.lookup("SurfaceFlinger");
            if (flinger == null) return;
            data.writeInterfaceToken("android.ui.ISurfaceComposer");
            data.writeInt(0);
            flinger.transact(1021, data, reply, 0);
        } catch (android.os.RemoteException e) {
            System.err.println("[vdisplay] SurfaceFlinger: " + e);
        } finally { data.recycle(); reply.recycle(); }
    }

    private static void create(Object callback, int id, VirtualDisplayConfig config) {
        composeOnGpu();
        IBinder token = nativeCreate(config.getName(), (config.getFlags() & DisplayManager.VIRTUAL_DISPLAY_FLAG_SECURE) != 0);
        if (token == null) { System.err.println("[vdisplay] SurfaceFlinger refused the virtual display " + config.getName()); return; }
        // unique among this instance's processes (the layer stacks of SurfaceFlinger are shared): the pid and the display
        int stack = 0x40000000 | (android.os.Process.myPid() & 0xFFFF) << 8 | (id & 0xFF);
        Display display = new Display(token, id, stack);
        displays.put(callback, display);
        VirtualDisplays.STACKS.put(id, stack);
        try (SurfaceControl.Transaction t = new SurfaceControl.Transaction()) {
            t.setDisplayLayerStack(token, stack);
            project(t, display, config.getWidth(), config.getHeight());
            if (config.getSurface() != null) t.setDisplaySurface(token, config.getSurface());
            t.apply();
        }
        System.err.println("[vdisplay] " + config.getName() + " " + config.getWidth() + "x" + config.getHeight() + ": display " + id + ", layer stack " + stack);
    }

    /** VirtualDisplayAdapter's projection: the display's own pixels, unrotated, at its size. */
    private static void project(SurfaceControl.Transaction t, Display display, int width, int height) {
        Rect rect = new Rect(0, 0, width, height);
        t.setDisplaySize(display.token(), width, height).setDisplayProjection(display.token(), 0, rect, rect);
    }

    private static void resize(Object callback, int width, int height) {
        Display display = displays.get(callback);
        if (display == null) return;
        try (SurfaceControl.Transaction t = new SurfaceControl.Transaction()) { project(t, display, width, height); t.apply(); }
    }

    private static void surface(Object callback, Surface surface) {
        Display display = displays.get(callback);
        if (display == null) return;
        try (SurfaceControl.Transaction t = new SurfaceControl.Transaction()) { t.setDisplaySurface(display.token(), surface); t.apply(); }
    }

    private static void release(Object callback) {
        Display display = displays.remove(callback);
        if (display == null) return;
        VirtualDisplays.STACKS.remove(display.id());
        nativeDestroy(display.token());
    }
}
