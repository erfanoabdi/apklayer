package apklayer.host;

import static java.lang.Math.max;
import static java.lang.Math.min;
import android.app.Activity;
import android.app.Application;
import android.app.UiAutomation;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.content.res.TypedArray;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.drawable.Drawable;
import android.hardware.display.DisplayManager;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.view.Choreographer;
import android.view.Display;
import android.view.InputEvent;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import androidx.test.platform.app.InstrumentationRegistry;
import java.awt.image.BufferedImage;
import java.io.IOException;
import java.io.UncheckedIOException;
import java.io.Writer;
import java.nio.file.Files;
import java.nio.file.LinkOption;
import java.nio.file.Path;
import java.time.Duration;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.HashSet;
import java.util.List;
import java.util.Properties;
import java.util.Set;
import java.util.TreeMap;
import javax.imageio.ImageIO;
import org.robolectric.Robolectric;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.android.controller.ActivityController;
import org.robolectric.annotation.Config;
import org.robolectric.annotation.ConscryptMode;
import org.robolectric.annotation.GraphicsMode;
import org.robolectric.annotation.LooperMode;
import org.robolectric.annotation.SQLiteMode;
import org.robolectric.annotation.experimental.LazyApplication;
import org.robolectric.internal.AndroidSandbox;
import org.robolectric.manifest.AndroidManifest;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowApplication;
import org.robolectric.shadows.ShadowChoreographer;
import org.robolectric.shadows.ShadowLog;
import org.robolectric.shadows.ShadowMediaPlayer;
import org.robolectric.shadows.ShadowPausedLooper;
import org.robolectric.shadows.ShadowSystemClock;
import org.robolectric.shadows.ShadowView;
import org.robolectric.simulator.FixedConfiguration;
import org.robolectric.simulator.ScreenUpdateHandler;

/** Queries and routing over the app's windows (WindowManagerGlobal): which window/view gets input. */
final class HostWindows {
    private HostWindows() {}

    /** Debug: the window list as WindowManagerGlobal holds it. */
    static void dumpWindows() {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        for (View v : views) {
            System.out.println("[apklayer]   window " + v.getClass().getSimpleName() + " " + v.getWidth() + "x"
                    + v.getHeight() + " vis=" + v.getVisibility() + " attached=" + v.isAttachedToWindow()
                    + " ctx=" + v.getContext().getClass().getSimpleName());
        }
    }

    /**
     * The window an input event should go to: among the visible, attached windows (containing the
     * point when x >= 0), the one stacked highest wins (WindowOrder, the screen's order: dialogs above
     * the activity window, a popup with its parent window). Without a point (keys, the IME) only windows that take
     * key focus count, as WindowManagerService's focused window: a FLAG_NOT_FOCUSABLE popup (the
     * selection's floating toolbar, text handles, a dropdown) leaves keys with the window below.
     */
    static View topWindow(List<View> views, int x, int y) {
        List<android.view.WindowManager.LayoutParams> params = org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mParams");
        long[] keys = org.robolectric.shadows.WindowOrder.keys(views, params);
        View best = null;
        long bestKey = -1;
        for (int i = 0; i < views.size(); i++) {
            View v = views.get(i);
            if (!v.isAttachedToWindow() || !org.robolectric.shadows.AppVisibility.shown(v)) continue;
            if (x >= 0) {
                int[] loc = new int[2];
                v.getLocationOnScreen(loc);
                if (x < loc[0] || y < loc[1] || x >= loc[0] + v.getWidth() || y >= loc[1] + v.getHeight()) continue;
            }
            android.view.WindowManager.LayoutParams lp = v.getLayoutParams() instanceof android.view.WindowManager.LayoutParams p ? p : null;
            if (x < 0 && lp != null && (lp.flags & android.view.WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE) != 0) continue;
            if (keys[i] > bestKey) {
                best = v;
                bestKey = keys[i];
            }
        }
        return best;
    }

    /**
     * Wheel and mouse button events (screen coordinates) go to the topmost visible window under the pointer, through its own generic motion
     * dispatch as a window's input channel delivers them: the activity, listeners, views that override the dispatch (Compose scrolls there).
     * UiAutomation's injector offers them to the first touch-modal root instead, which can be a stopped activity's window.
     */
    static boolean dispatchToTopWindow(MotionEvent e) {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        View root = topWindow(views, (int) e.getX(), (int) e.getY());
        if (root == null) return false;
        int[] at = new int[2];
        root.getLocationOnScreen(at);
        MotionEvent local = MotionEvent.obtain(e);
        local.offsetLocation(-at[0], -at[1]);
        boolean handled = root.dispatchGenericMotionEvent(local);
        local.recycle();
        if (Boolean.getBoolean("apklayer.debugwheel"))
            System.out.println("[apklayer] " + MotionEvent.actionToString(e.getAction()) + " at " + e.getX() + "," + e.getY() + (handled ? ": handled" : ": not handled"));
        return handled;
    }

    /** Deepest visible view containing the screen point (x, y), topmost child first. */
    static View viewAt(View v, int x, int y) {
        int[] loc = new int[2];
        v.getLocationOnScreen(loc);
        if (v.getVisibility() != View.VISIBLE || x < loc[0] || y < loc[1] || x >= loc[0] + v.getWidth()
                || y >= loc[1] + v.getHeight()) return null;
        if (v instanceof android.view.ViewGroup) {
            android.view.ViewGroup g = (android.view.ViewGroup) v;
            for (int i = g.getChildCount() - 1; i >= 0; i--) {
                View hit = viewAt(g.getChildAt(i), x, y);
                if (hit != null) return hit;
            }
        }
        return v;
    }

    /** True if the focused view of the topmost window takes text input. */
    static boolean focusIsTextEditor() {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        for (int i = views.size() - 1; i >= 0; i--) {
            View f = views.get(i).findFocus();
            if (f != null) return f.onCheckIsTextEditor();
        }
        return false;
    }

    static boolean isNavigationKey(int code) {
        return code == KeyEvent.KEYCODE_TAB || (code >= KeyEvent.KEYCODE_DPAD_UP && code <= KeyEvent.KEYCODE_DPAD_CENTER)
                || code == KeyEvent.KEYCODE_PAGE_UP || code == KeyEvent.KEYCODE_PAGE_DOWN
                || code == KeyEvent.KEYCODE_MOVE_HOME || code == KeyEvent.KEYCODE_MOVE_END;
    }

    /** Center of the first clickable view in the topmost window (corpus tap, PLAN archive P3.2). */
    static int[] firstClickableCenter() {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        int[] loc = new int[2];
        for (View root : views) {
            View v = findClickable(root);
            if (v != null) {
                v.getLocationOnScreen(loc);
                return new int[] { loc[0] + v.getWidth() / 2, loc[1] + v.getHeight() / 2 };
            }
        }
        return null;
    }

    static View findClickable(View v) {
        if (v.getVisibility() != View.VISIBLE) return null;
        // The real tap target of list screens is the item view, not the clickable
        // AdapterView (which is only clickable for empty-space/long-press semantics).
        // Descend first; prefer the smallest clickable that covers less than half the
        // screen (a row/button), else the largest clickable overall.
        if (v instanceof android.widget.AdapterView<?> a) {
            View child = firstClickableChild(a);
            if (child != null) return child;
        }
        if (v.isClickable() && v.isEnabled() && v.getWidth() > 0 && v.getHeight() > 0) {
            View best = v;
            if (v instanceof android.view.ViewGroup g) {
                View c = firstClickableChild(g);
                if (c != null && (long) c.getWidth() * c.getHeight() < (long) v.getWidth() * v.getHeight() / 2)
                    best = c;
            }
            return best;
        }
        return firstClickableChild(v);
    }

    static View firstClickableChild(View v) {
        if (v instanceof android.view.ViewGroup g) {
            for (int i = 0; i < g.getChildCount(); i++) {
                View c = findClickable(g.getChildAt(i));
                if (c != null) return c;
            }
        }
        return null;
    }

    private static boolean hoverActive;

    /** Hover (mouse move without a button): offered to the topmost window under the pointer. */
    static void dispatchHover(MotionEvent e) {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        View root = topWindow(views, (int) e.getX(), (int) e.getY());
        if (root == null) return;
        if (e.getActionMasked() == MotionEvent.ACTION_HOVER_EXIT) { // a pen left the screen
            root.dispatchGenericMotionEvent(e);
            hoverActive = false;
            return;
        }
        if (!hoverActive) { // ViewRootImpl starts a hover stream with ENTER
            MotionEvent enter = MotionEvent.obtain(e);
            enter.setAction(MotionEvent.ACTION_HOVER_ENTER);
            root.dispatchGenericMotionEvent(enter);
            hoverActive = true;
        }
        root.dispatchGenericMotionEvent(e);
        if (Boolean.getBoolean("apklayer.debugwheel")) {
            View t = viewAt(root, (int) e.getX(), (int) e.getY());
            System.out.println("[apklayer] hover over " + (t == null ? "none" : t.getClass().getSimpleName() + " hovered=" + t.isHovered()));
        }
    }

    /** Right click: long press (and context menu) on the view under the pointer, or its ancestors. */
    static void longClickAt(int x, int y) {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        View root = topWindow(views, x, y);
        if (root == null) return;
        for (View v = viewAt(root, x, y); v != null; v = v.getParent() instanceof View ? (View) v.getParent() : null) {
            if (v.isLongClickable() && v.performLongClick(x, y)) {
                if (Boolean.getBoolean("apklayer.debugwheel")) System.out.println("[apklayer] long click on " + v.getClass().getSimpleName());
                return;
            }
        }
        if (Boolean.getBoolean("apklayer.debugwheel")) System.out.println("[apklayer] right click at " + x + "," + y + ": no long-clickable view");
    }

    /** The text field at screen point (x, y) of the topmost window there, else null. */
    static View editorAt(int x, int y) {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        View root = topWindow(views, x, y);
        if (root == null) return null;
        for (View v = viewAt(root, x, y); v != null; v = v.getParent() instanceof View ? (View) v.getParent() : null)
            if (v.onCheckIsTextEditor()) return v;
        return null;
    }

    /** The focused view of the topmost window, or null. */
    static View focusedView() {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        View root = topWindow(views, -1, -1);
        return root == null ? null : root.findFocus();
    }

    /** The focused view of the topmost window if it takes text input, else null. */
    static View focusedEditor() {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        View root = topWindow(views, -1, -1);
        // the IME target, as WindowManagerService's: a focusable window with FLAG_ALT_FOCUSABLE_IM takes keys but not the input method
        if (root == null || root.getLayoutParams() instanceof android.view.WindowManager.LayoutParams lp && !android.view.WindowManager.LayoutParams.mayUseInputMethod(lp.flags)) return null;
        View f = root.findFocus();
        return f != null && f.onCheckIsTextEditor() ? f : null;
    }

    /** A relaunched activity's old dialogs and popups go with it, as ActivityThread's handleDestroyActivity closes leaked windows. */
    static void closeLeaked(android.app.Activity old) {
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mViews");
        for (View v : new ArrayList<>(views)) {
            // a decor view's own context may wrap the application's: its window's leads to the activity
            android.content.Context c = org.robolectric.util.ReflectionHelpers.hasField(v.getClass(), "mWindow")
                    && org.robolectric.util.ReflectionHelpers.getField(v, "mWindow") instanceof android.view.Window window ? window.getContext() : v.getContext();
            while (c != old && c instanceof android.content.ContextWrapper w) c = w.getBaseContext();
            if (c != old) continue;
            try { old.getWindowManager().removeViewImmediate(v); }
            catch (RuntimeException e) { System.out.println("[apklayer] leaked window not removed: " + e); }
        }
    }

    /** -Dapklayer.traceroots=true: once a second, the state of every window's ViewRootImpl (why does a window not draw?). */
    static void traceRoots() {
        java.util.List<?> roots;
        try {
            java.lang.reflect.Field rf = android.view.WindowManagerGlobal.class.getDeclaredField("mRoots");
            rf.setAccessible(true);
            roots = new ArrayList<>((java.util.List<?>) rf.get(android.view.WindowManagerGlobal.getInstance()));
        } catch (Throwable e) {
            System.out.println("[apklayer] root trace failed: " + e);
            return;
        }
        if (roots.isEmpty()) System.out.println("[apklayer] root: no windows");
        for (Object o : roots) {
            try {
                android.view.ViewRootImpl root = (android.view.ViewRootImpl) o;
                StringBuilder sb = new StringBuilder("[apklayer] root:");
                for (String f : new String[] {"mFirst", "mAdded", "mTraversalScheduled", "mWillDrawSoon", "mStopped", "mIsDrawing", "mLayoutRequested", "mRelayoutRequested"}) {
                    java.lang.reflect.Field fld = android.view.ViewRootImpl.class.getDeclaredField(f);
                    fld.setAccessible(true);
                    sb.append(' ').append(f).append('=').append(fld.get(root));
                }
                java.lang.reflect.Field sf = android.view.ViewRootImpl.class.getDeclaredField("mSurface");
                sf.setAccessible(true);
                System.out.println(sb + " surfaceValid=" + ((android.view.Surface) sf.get(root)).isValid() + " visibility=" + root.getView().getVisibility()
                        + " nextVsync=" + ShadowChoreographer.getNextVsyncTime());
            } catch (Throwable e) {
                System.out.println("[apklayer] root trace failed: " + e);
            }
        }
    }

    /** A translucent or floating activity (dialog-style): the one below it stays paused and visible. */
    static boolean isTranslucent(Activity activity) {
        TypedArray a = activity.getTheme().obtainStyledAttributes(
                new int[] {android.R.attr.windowIsTranslucent, android.R.attr.windowIsFloating});
        try {
            return a.getBoolean(0, false) || a.getBoolean(1, false);
        } finally {
            a.recycle();
        }
    }

    /**
     * ActivityRecord's visibility sent to its windows (WindowState.sendAppVisibilityToClients): a stopped activity's windows, its decor, its
     * dialogs (their token is the activity's) and the popups over those (the parent window's token), are hidden through their app
     * visibility, not their views (ViewRootImpl.dispatchAppVisibility). Hidden, they take no input and stay out of the screen; the stopped
     * activity's fragments are stopped too and must not see taps. A window it adds while hidden comes up hidden (AppVisibility, patches/robolectric 0026).
     */
    static void setAttachedVisible(Activity activity, boolean visible) {
        android.os.IBinder token = activity.getActivityToken();
        org.robolectric.shadows.AppVisibility.setActivityVisible(token, visible);
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
        List<android.view.ViewRootImpl> roots = org.robolectric.util.ReflectionHelpers.getField(wmg, "mRoots");
        List<android.view.WindowManager.LayoutParams> params = org.robolectric.util.ReflectionHelpers.getField(wmg, "mParams");
        java.util.Set<android.os.IBinder> tokens = new java.util.HashSet<>(java.util.Collections.singleton(token));
        for (int i = 0; i < views.size(); i++) { // in the order they were added: a parent window before the windows over it
            if (!tokens.contains(params.get(i).token)) continue;
            if (views.get(i).getWindowToken() != null) tokens.add(views.get(i).getWindowToken());
            roots.get(i).dispatchAppVisibility(visible, 0);
        }
    }

    /** ViewRootImpl#windowFocusChanged and the top-resumed state, as the window manager reports them for the top window. */
    static void focus(org.robolectric.android.controller.ActivityController<? extends Activity> c, boolean has) {
        View decor = c.get().getWindow().getDecorView();
        if (decor.hasWindowFocus() == has) return;
        List<android.view.ViewRootImpl> roots = org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mRoots");
        for (android.view.ViewRootImpl root : roots) // the decor may not be attached yet (its first traversal waits for vsync)
            if (root.getView() == decor) root.windowFocusChanged(has);
        c.topActivityResumed(has);
    }
}
