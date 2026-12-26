package apklayer.host;

import android.content.ClipData;
import android.content.ClipDescription;
import android.view.DragEvent;
import android.view.MotionEvent;
import android.view.View;
import java.lang.reflect.InvocationTargetException;
import java.lang.reflect.Proxy;
import java.util.List;
import org.robolectric.util.ReflectionHelpers;

/**
 * View.startDragAndDrop inside the app (what Android's DragDropController does): Robolectric's window session only records the data, so the pointer that
 * holds the drag is turned into DragEvents here. The app's touch is cancelled, views get STARTED, LOCATION, DROP and ENDED. Main thread only.
 * A DRAG_FLAG_GLOBAL drag with data that leaves the window becomes a desktop drag (the shell's wl_data_device).
 * All the app's windows get STARTED and ENDED, the one under the pointer the rest.
 * shortcut: a window that opens during the drag gets nothing.
 */
final class HostDrag {
    private static View root;  // the window under the pointer; non-null while a drag is on
    private static final List<View> windows = new java.util.ArrayList<>();  // those that got STARTED
    private static ClipData clip;
    private static ClipDescription description;
    private static Object localState;
    private static android.graphics.drawable.Drawable shadow;  // on the window's overlay, under the pointer
    private static final android.graphics.Point touch = new android.graphics.Point();
    private static boolean cancelled, global;
    private static android.graphics.Bitmap picture;  // the shadow's pixels: the desktop drag's icon
    interface Desktop { void drag(ClipData clip, android.graphics.Bitmap icon, android.graphics.Point hold); }
    static Desktop toDesktop;  // null without a shell

    /** Before the first window: every ViewRootImpl keeps the session it was made with. */
    static void install() {
        Class<?> shadow = org.robolectric.shadows.ShadowWindowManagerGlobal.class;
        Object real = ReflectionHelpers.callStaticMethod(android.view.WindowManagerGlobal.class, "getWindowSession");
        Class<?> session = ReflectionHelpers.loadClass(android.view.View.class.getClassLoader(), "android.view.IWindowSession");
        ReflectionHelpers.setStaticField(shadow, "windowSession", Proxy.newProxyInstance(session.getClassLoader(), new Class<?>[] {session}, (proxy, method, args) -> {
            Object result;
            try { result = method.invoke(real, args); }
            catch (InvocationTargetException e) { throw e.getCause(); }
            if (method.getName().equals("performDrag") && result != null) {
                ClipData data = null;
                for (Object a : args) if (a instanceof ClipData c) data = c;
                ClipData dragged = data;
                var last = ShadowHostDragShadowBuilder.newest;
                View.DragShadowBuilder builder = last == null ? null : last.get();  // held from here: the caller may drop it
                boolean wide = args[1] instanceof Integer flags && (flags & View.DRAG_FLAG_GLOBAL) != 0;
                // after View.startDragAndDrop has returned: only then ViewRootImpl holds the local state
                new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> start(dragged, wide, builder));
            } else if (method.getName().equals("cancelDragAndDrop")) end(false);
            return result;
        }));
    }

    private static void start(ClipData data, boolean wide, View.DragShadowBuilder builder) {
        List<View> views = ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mViews");
        end(false);
        root = HostWindows.topWindow(views, -1, -1);
        if (root == null) return;
        for (View v : views) if (v.isAttachedToWindow() && org.robolectric.shadows.AppVisibility.shown(v)) windows.add(v);
        clip = data;
        description = data == null ? new ClipDescription("drag", new String[0]) : data.getDescription();
        localState = ReflectionHelpers.getField(root.getViewRootImpl(), "mLocalDragState");
        cancelled = false;
        global = wide;
        for (View window : windows) send(window, DragEvent.ACTION_DRAG_STARTED, 0, 0, false);
        picture = null;
        shadow = draw(builder);
    }

    private static android.graphics.drawable.Drawable draw(View.DragShadowBuilder builder) {
        if (builder == null) return null;
        android.graphics.Point size = new android.graphics.Point();
        builder.onProvideShadowMetrics(size, touch);
        if (size.x <= 0 || size.y <= 0) return null;
        picture = android.graphics.Bitmap.createBitmap(size.x, size.y, android.graphics.Bitmap.Config.ARGB_8888);
        builder.onDrawShadow(new android.graphics.Canvas(picture));
        android.graphics.drawable.Drawable d = new android.graphics.drawable.BitmapDrawable(root.getResources(), picture);
        d.setAlpha(192);
        return d;
    }

    private static void move(float x, float y) {
        if (shadow == null) return;
        int left = (int) x - touch.x, top = (int) y - touch.y;
        shadow.setBounds(left, top, left + shadow.getIntrinsicWidth(), top + shadow.getIntrinsicHeight());
        root.getOverlay().add(shadow);  // once only, however often it is called
        root.invalidate();
    }

    /** A pointer event on its way to the app: what the app is to get of it (null: nothing, the drag took it). */
    static MotionEvent motion(MotionEvent e) {
        if (root == null) return e;
        int action = e.getActionMasked();
        if (action == MotionEvent.ACTION_DOWN) { end(false); return e; }  // the drag's own release never came
        if (action != MotionEvent.ACTION_MOVE && action != MotionEvent.ACTION_UP && action != MotionEvent.ACTION_CANCEL) return e;
        List<View> views = ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mViews");
        View under = HostWindows.topWindow(views, Math.max(0, (int) e.getX()), Math.max(0, (int) e.getY()));
        boolean outside = e.getX() < 0 || e.getY() < 0 || under == null;
        if (!outside && under != root && windows.contains(under)) {  // into another of the app's windows
            send(root, DragEvent.ACTION_DRAG_EXITED, 0, 0, false);
            if (shadow != null) { root.getOverlay().remove(shadow); root.invalidate(); }
            root = under;
        }
        int[] at = new int[2];
        root.getLocationOnScreen(at);
        float x = e.getX() - at[0], y = e.getY() - at[1];
        MotionEvent cancel = null;
        if (!cancelled) {
            cancel = MotionEvent.obtain(e);
            cancel.setAction(MotionEvent.ACTION_CANCEL);
            cancelled = true;
        }
        if (action == MotionEvent.ACTION_CANCEL) end(false);
        else if (action == MotionEvent.ACTION_MOVE && global && clip != null && toDesktop != null && outside) {
            toDesktop.drag(clip, picture, touch);  // the compositor's drag from here: the app gets ENDED, not knowing the outcome
            end(false);
        } else {
            move(x, y);
            send(root, DragEvent.ACTION_DRAG_LOCATION, x, y, false);
            if (action == MotionEvent.ACTION_UP) end(!outside && send(root, DragEvent.ACTION_DROP, x, y, false));
        }
        return cancel;
    }

    private static void end(boolean taken) {
        if (root == null) return;
        if (shadow != null) { root.getOverlay().remove(shadow); shadow = null; }
        for (View window : windows) if (window.isAttachedToWindow()) send(window, DragEvent.ACTION_DRAG_ENDED, 0, 0, taken);
        windows.clear();
        root = null;
    }

    private static boolean send(View window, int action, float x, float y, boolean result) {
        return window.dispatchDragEvent(DragEvent.obtain(action, x, y, 0, 0, 0, 0, localState, action == DragEvent.ACTION_DRAG_ENDED ? null : description,
                action == DragEvent.ACTION_DROP ? clip : null, null, null, result));
    }
}
