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

/**
 * Host input (PLAN archive P2): translates what apklayer-shell sends (pointer, xkb keys, wheel, configure)
 * into Android events for the sandbox, and injects them into the topmost window.
 */
final class HostInput {
    /** What the host does with window-level events from the shell. */
    interface WindowEvents {
        /** A compositor resize or scale change: logical size in dp, scale in percent; the output (screen) in pixels, 0 unknown; the host keyboard's
         * height in px (0: none); mobile: the window style. */
        void configure(int w, int h, int scalePct, int dpi, int navPx, int outputW, int outputH, int imePx, boolean mobile);

        /** Window state: bit0 = active (focused), bit1 = minimized. */
        void state(int flags);
    }

    private static final int KEY_ESC = 1, KEY_BACKSPACE = 14; // evdev codes from the shell
    private final Handler main;
    private final UiAutomation uiAutomation;
    private final WindowEvents onConfigure;
    private long downTime;
    private boolean backspaceIsBack; // the current Backspace press was turned into Back

    HostInput(Handler main, UiAutomation uiAutomation, WindowEvents onConfigure) {
        this.main = main;
        this.uiAutomation = uiAutomation;
        this.onConfigure = onConfigure;
        this.motion = new HostMotionBatch(main, this::deliverMotion, HostWindows::dispatchHover);
    }

    /** Motion into the app: a window whose activity takes an InputQueue (NativeActivity) gets it through its ViewRootImpl's pipeline, whose native stage feeds that queue; UiAutomation goes to the views. */
    private void deliverMotion(InputEvent event) {
        if (event instanceof MotionEvent e && ((e = HostImeWindow.touch(e)) == null || (event = HostDrag.motion(e)) == null)) return;
        List<View> views = org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mViews");
        View root = HostWindows.topWindow(views, -1, -1);
        android.view.ViewRootImpl impl = root == null ? null : root.getViewRootImpl();
        if (impl != null && org.robolectric.util.ReflectionHelpers.getField(impl, "mInputQueue") != null) impl.dispatchInputEvent(event);
        else uiAutomation.injectInputEvent(event, true);
    }

    /** Pointer moves batched per frame; everything for the app goes through it or after its flush, in order. */
    final HostMotionBatch motion;

    final HostGamepad gamepad = new HostGamepad(this);
    final HostMouse mouse = new HostMouse(this);

    /** Shell input {type, a, b, 0} (bridge/shell/shell.c): pointer -> MotionEvent, Esc/Backspace -> Back. */
    void onHostEvent(int[] ev) {
        long now = SystemClock.uptimeMillis();
        if (ev[0] == 3) { // hover: {3, x, y}
            MotionEvent hover = mouse.event(now, MotionEvent.ACTION_HOVER_MOVE, ev[1], ev[2], 0, android.view.InputDevice.SOURCE_MOUSE);
            motion.send(hover, true);
        } else if (ev[0] == 4) { // right click: {4, x, y}: long press on the view under the pointer
            motion.flush();
            main.post(() -> HostWindows.longClickAt(ev[1], ev[2]));
        } else if (ev[0] <= 2) {
            if (ev[0] == MotionEvent.ACTION_DOWN) downTime = now;
            inject(click(now, ev[0], ev[1], ev[2]));
        } else if (ev[0] == 12) { // key (xkb): {12, action, android keycode, unicode, meta}
            hostKey(now, ev[1], ev[2], ev[3], ev[4]);
        } else if (ev[0] == 13) { // wheel: {13, x, y, vscroll*10000, hscroll*10000, meta}: notches, fractions for hi-res wheels and touchpads
            MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
            pp.id = 0;
            pp.toolType = MotionEvent.TOOL_TYPE_MOUSE;
            MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
            pc.x = ev[1];
            pc.y = ev[2];
            pc.setAxisValue(MotionEvent.AXIS_VSCROLL, ev[3] / 10000f);
            pc.setAxisValue(MotionEvent.AXIS_HSCROLL, ev[4] / 10000f);
            MotionEvent scroll = MotionEvent.obtain(now, now, MotionEvent.ACTION_SCROLL, 1,
                    new MotionEvent.PointerProperties[] {pp}, new MotionEvent.PointerCoords[] {pc},
                    ev.length > 5 ? ev[5] : 0, 0, 1f, 1f, 0, 0, android.view.InputDevice.SOURCE_MOUSE, 0);
            motion.flush();
            main.post(() -> mouse.scroll(scroll));
        } else if (ev[0] == 20) { // mouse: {20, kind, a, b, x, y} (HostMouse)
            mouse.onEvent(now, ev);
        } else if (ev[0] == 18 || ev[0] == 19) { // gamepad added or removed {18, ...}, its evdev events {19, dev, {type, code, value}*} (HostGamepad)
            gamepad.onEvent(now, ev);
        } else if (ev[0] == 17) { // pen: {17, action, x, y, tool, buttons, pressure, distance, tilt x, tilt y, rotation, slider, wheel clicks} (ShellClient)
            pen(now, ev);
        } else if (ev[0] == 16) { // touch: {16, action, finger, x, y}
            touch(now, ev[1], ev[2], ev[3], ev[4]);
        } else if (ev[0] == 15) { // window state: {15, flags}
            if ((ev[1] & 1) == 0) main.post(HostMouse::release);  // a window without focus holds no capture
            onConfigure.state(ev[1]);
        } else if (ev[0] == 14) { // configure: {14, logical w, logical h, scale*100, dpi, navigation bar px, output w, h px, keyboard px}
            onConfigure.configure(ev[1], ev[2], ev[3], ev.length > 5 ? ev[4] : 0, ev.length > 5 ? ev[5] : 0,
                    ev.length > 7 ? ev[6] : 0, ev.length > 7 ? ev[7] : 0, ev.length > 8 ? ev[8] : 0, ev.length > 9 && ev[9] != 0);
        } else if (ev[0] == 100 && (ev[1] == KEY_ESC || ev[1] == KEY_BACKSPACE)) {
            // no xkb keymap in the shell: raw evdev {100, code, pressed}
            inject(new KeyEvent(now, now, ev[2] == 1 ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP,
                    KeyEvent.KEYCODE_BACK, 0));
        }
    }

    /**
     * The primary button as one finger on a touchscreen, as Instrumentation.sendPointerSync makes an event without a pointer source: a
     * plain MotionEvent.obtain has SOURCE_UNKNOWN and no tool type, which Views take but engines that read the source (Unity's
     * nativeInjectEvent, games that only handle touch) drop, so PGR took no click at all.
     */
    private MotionEvent click(long now, int action, int x, int y) {
        MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
        pp.id = 0;
        pp.toolType = MotionEvent.TOOL_TYPE_FINGER;
        MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
        pc.x = x;
        pc.y = y;
        pc.pressure = 1f;
        pc.size = 1f;
        if (Boolean.getBoolean("apklayer.debugkeys"))
            System.out.println("[apklayer] click action=" + MotionEvent.actionToString(action) + " source=0x"
                    + Integer.toHexString(android.view.InputDevice.SOURCE_TOUCHSCREEN) + " tool=finger at " + x + "," + y);
        return MotionEvent.obtain(downTime, now, action, 1, new MotionEvent.PointerProperties[] {pp}, new MotionEvent.PointerCoords[] {pc},
                0, 0, 1f, 1f, 0, 0, android.view.InputDevice.SOURCE_TOUCHSCREEN, 0);
    }

    /** Commits text into the focused text field (the IME path); false when no field has focus. */
    java.util.function.Predicate<String> textCommit;

    /** MSG_KEY meta bit of the shell (bridge/shell/shell.h KEYMETA_NAVBAR): the Back key came from a navigation bar press. */
    static final int NAVBAR_KEY = 0x40000000;

    /** SystemUI's navigation bar haptic: VIRTUAL_KEY (the click effect) asked of the hub's vibrator as the system (the app needs no VIBRATE for the system's own bar),
     *  off the main thread so the key is not held; no vibrator in the instance (no service): nothing. */
    private static void navbarClick() {
        new Thread(() -> {
            try {
                android.os.IBinder vibrator = android.os.ServiceManager.getService("vibrator_manager");
                if (vibrator != null) android.os.IVibratorManagerService.Stub.asInterface(vibrator).performHapticFeedback(android.os.Process.SYSTEM_UID, 0, "android",
                        android.view.HapticFeedbackConstants.VIRTUAL_KEY, 0, "navigation bar", 0, 0);
            } catch (Exception e) { /* a tick lost */ }
        }, "navbar-haptic").start();
    }

    /** The physical key with the character the active xkb layout gives it (Cyrillic, Arabic...): the host's key character map is the US one, so
     *  getUnicodeChar() answers from the shell's character instead (shortcut: no dead-key or meta-dependent variants; upgrade with per-layout .kcm files). */
    private static final class CharKeyEvent extends KeyEvent {
        private final int unicode;
        CharKeyEvent(long now, int action, int code, int meta, int unicode) {
            super(now, now, action, code, 0, meta);
            this.unicode = unicode;
        }
        @Override public int getUnicodeChar() { return unicode; }
        @Override public int getUnicodeChar(int metaState) { return unicode; }
    }

    /** A key from the shell: action 0 = down / 1 = up, Android keycode, UTF-32 char (0 = none). */
    void hostKey(long now, int action, int code, int unicode, int meta) {
        if ((meta & NAVBAR_KEY) != 0) {  // the shell's navigation bar pressed (not Esc, Alt+Left or the mouse's back button): Android's light click, fire and forget
            meta &= ~NAVBAR_KEY;
            if (action == 0) navbarClick();
        }
        if (Boolean.getBoolean("apklayer.debugkeys"))
            System.out.println("[apklayer] key action=" + action + " code=" + code + " uni=" + unicode + " meta=" + meta);
        int act = action == 0 ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP;
        if (code == KeyEvent.KEYCODE_DEL) {
            // Desktop Backspace is also "go back" when nothing is being edited.
            if (act == KeyEvent.ACTION_DOWN && !backspaceIsBack) backspaceIsBack = !HostWindows.focusIsTextEditor();
            if (backspaceIsBack) {
                inject(new KeyEvent(now, now, act, KeyEvent.KEYCODE_BACK, 0));
                if (act == KeyEvent.ACTION_UP) backspaceIsBack = false;
                return;
            }
        }
        // a non-ASCII character (Cyrillic, Arabic, Hebrew...) comes with its key's physical (US) keycode, which a shortcut (Ctrl, Alt, Meta held) uses;
        // without a shortcut modifier the character is typed whatever the keycode says
        int physical = code;
        if (unicode >= 128 && (meta & (0x2 | 0x1000 | 0x10000)) == 0) code = 0;
        if (code == 0 && unicode > 0 && unicode < 128 && !Character.isISOControl(unicode)) {
            // ASCII punctuation: a real keycode + shift meta, so KeyEvent.getUnicodeChar() works (Termux ignores ACTION_MULTIPLE)
            KeyEvent[] ks = android.view.KeyCharacterMap.load(android.view.KeyCharacterMap.VIRTUAL_KEYBOARD)
                    .getEvents(new char[] { (char) unicode });
            if (ks != null && ks.length > 0 && ks[0].getKeyCode() != 0) {
                injectKey(new KeyEvent(now, now, act, ks[0].getKeyCode(), 0, meta | ks[0].getMetaState()),
                        false);
                return;
            }
        }
        if (code == 0) { // no Android keycode (non-US characters): type the character
            if (unicode > 0 && physical != 0 && HostWindows.focusedEditor() == null) {
                // no field to type into: the app reads key events (a game, a terminal); the key with its layout's character, as the active key character map gives it
                injectKey(new CharKeyEvent(now, act, physical, meta, unicode), false);
            } else if (act == KeyEvent.ACTION_DOWN && unicode > 0) {
                String chars = new String(Character.toChars(unicode));
                if (textCommit == null || !textCommit.test(chars)) inject(new KeyEvent(now, chars, 0, 0));
            }
            return;
        }
        injectKey(new KeyEvent(now, now, act, code, 0, meta), HostWindows.isNavigationKey(code));
    }

    /**
     * Keys go through the topmost visible window's ViewRootImpl input pipeline, like a real input
     * channel: focus navigation (Tab, arrows), key shortcuts and the IME run there, whereas
     * UiAutomation's injector only calls decor.dispatchKeyEvent.
     */
    void injectKey(InputEvent event, boolean navigation) {
        if (HostImeWindow.back(event)) return;
        motion.flush();
        main.post(() -> {
            Object wmg = android.view.WindowManagerGlobal.getInstance();
            List<View> views = org.robolectric.util.ReflectionHelpers.getField(wmg, "mViews");
            View root = HostWindows.topWindow(views, -1, -1);
            android.view.ViewRootImpl impl = root == null ? null : root.getViewRootImpl();
            if (impl != null) {
                // A real window manager tells the root it has input focus; here nobody does
                // (and it is lost on relayout), and keyboard navigation leaves touch mode.
                if (!root.hasWindowFocus()) impl.windowFocusChanged(true);
                if (navigation && root.isInTouchMode()) {
                    org.robolectric.util.ReflectionHelpers.callInstanceMethod(impl, "ensureTouchModeLocally",
                            org.robolectric.util.ReflectionHelpers.ClassParameter.from(boolean.class, false));
                }
                impl.dispatchInputEvent(event);
                return;
            }
            uiAutomation.injectInputEvent(event, true);
        });
    }

    /** Input goes through UiAutomation, which routes it to the right window (like the simulator). */
    void inject(InputEvent event) {
        if (!HostImeWindow.back(event)) motion.send(event, false);
    }

    /**
     * Inject an input event and wait until the main looper has finished dispatching it
     * (queue idle, no delayed work) — for scripted steps that must take effect before the
     * next snapshot. Returns after a bounded timeout if the app keeps the looper busy.
     */
    void injectSync(InputEvent event) {
        final java.util.concurrent.CountDownLatch done = new java.util.concurrent.CountDownLatch(1);
        main.post(() -> {
            uiAutomation.injectInputEvent(event, true);
            done.countDown();
        });
        long deadline = System.nanoTime() + 1_000_000_000L; // 1 s
        try {
            while (!done.await(2, java.util.concurrent.TimeUnit.MILLISECONDS)) {
                if (System.nanoTime() > deadline) break;
                Thread.sleep(1);
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        // Let the main run loop (which owns the Choreographer frame clock) dispatch this
        // event and draw the result: the loop polls the looper and advances the vsync
        // clock itself, and the scripted step returns to it. Wait until the looper has
        // drained or a bounded timeout, so the next snapshot sees the resulting state.
        long drainDeadline = System.nanoTime() + 500_000_000L; // 500 ms
        ShadowPausedLooper rl = Shadow.extract(Looper.getMainLooper());
        try {
            while (rl.getNextScheduledTaskTime().toMillis() != 0) {
                if (System.nanoTime() > drainDeadline) break;
                Thread.sleep(2);
            }
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
    }

    private final java.util.LinkedHashMap<Integer, float[]> fingers = new java.util.LinkedHashMap<>();
    // the compositor's touch id -> Android's pointer id: the lowest free one from 0, as InputReader assigns them (apps size arrays by it:
    // Lomiri's large wl_touch ids made ViewDragHelper allocate gigabytes)
    private final java.util.HashMap<Integer, Integer> pointerIds = new java.util.HashMap<>();
    private long touchDownTime;

    /** Finger events -> one multi-pointer MotionEvent stream (DOWN, POINTER_DOWN, MOVE, POINTER_UP, UP). */
    private void touch(long now, int action, int finger, int x, int y) {
        if (action == 3) { // cancel
            if (!fingers.isEmpty()) injectTouch(now, MotionEvent.ACTION_CANCEL);
            fingers.clear();
            pointerIds.clear();
            return;
        }
        if (action == 0) {
            if (fingers.isEmpty()) touchDownTime = now;
            fingers.put(finger, new float[] {x, y});
            int free = 0;
            while (pointerIds.containsValue(free)) free++;
            pointerIds.put(finger, free);
            int idx = indexOf(finger);
            injectTouch(now, fingers.size() == 1 ? MotionEvent.ACTION_DOWN
                    : MotionEvent.ACTION_POINTER_DOWN | (idx << MotionEvent.ACTION_POINTER_INDEX_SHIFT));
        } else if (action == 2) {
            float[] p = fingers.get(finger);
            if (p == null) return;
            p[0] = x;
            p[1] = y;
            injectTouch(now, MotionEvent.ACTION_MOVE);
        } else if (action == 1 && fingers.containsKey(finger)) {
            int idx = indexOf(finger);
            injectTouch(now, fingers.size() == 1 ? MotionEvent.ACTION_UP
                    : MotionEvent.ACTION_POINTER_UP | (idx << MotionEvent.ACTION_POINTER_INDEX_SHIFT));
            fingers.remove(finger);
            pointerIds.remove(finger);
        }
    }

    private long penDownTime;
    private boolean penHover;

    /**
     * A stylus event as the InputReader makes it: pressure and distance 0..1, AXIS_TILT (0 upright, pi/2 flat) and AXIS_ORIENTATION (the
     * direction of the tilt, -pi..pi, 0 = toward the top of the screen; the barrel's rotation where there is no tilt) from the tablet's
     * tilt angles (TouchInputMapper), the barrel rotation also as AXIS_GENERIC_1. Touching events go through the input pipeline like touch,
     * hovering ones to the window under the pen like a mouse's. The airbrush's slider is AXIS_WHEEL (-1..1) and the tool wheel's clicks since the last
     * frame AXIS_SCROLL (Android has no stylus-specific axes for them; the formulas are TouchInputMapper::cookPointerData's, checked against the
     * LineageOS 24 source, with the orientation of an upright pen (no tilt) taken from the barrel rotation as a pen without tilt axes reports it).
     */
    private void pen(long now, int[] ev) {
        int action = ev[1];
        MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
        pp.id = 0;
        pp.toolType = ev[4];
        MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
        pc.x = ev[2];
        pc.y = ev[3];
        pc.pressure = ev[6] / 10000f;
        pc.size = 0f;
        double tx = Math.toRadians(ev[8] / 100.0), ty = Math.toRadians(ev[9] / 100.0), rot = Math.toRadians(ev[10] / 100.0);
        if (rot > Math.PI) rot -= 2 * Math.PI;
        double tilt = Math.acos(Math.cos(tx) * Math.cos(ty));
        pc.setAxisValue(MotionEvent.AXIS_DISTANCE, ev[7] / 10000f);
        pc.setAxisValue(MotionEvent.AXIS_TILT, (float) tilt);
        pc.setAxisValue(MotionEvent.AXIS_ORIENTATION, (float) (tilt != 0 ? Math.atan2(-Math.sin(tx), Math.sin(ty)) : rot));
        pc.setAxisValue(MotionEvent.AXIS_GENERIC_1, (float) rot);
        pc.setAxisValue(MotionEvent.AXIS_WHEEL, ev[11] / 10000f);
        pc.setAxisValue(MotionEvent.AXIS_SCROLL, ev[12]);
        boolean hover = action >= MotionEvent.ACTION_HOVER_MOVE;
        if (action == MotionEvent.ACTION_DOWN) penDownTime = now;
        int act = action == MotionEvent.ACTION_HOVER_ENTER ? MotionEvent.ACTION_HOVER_MOVE : action;  // dispatchHover starts the stream with ENTER
        MotionEvent e = MotionEvent.obtain(hover ? now : penDownTime, now, act, 1, new MotionEvent.PointerProperties[] {pp},
                new MotionEvent.PointerCoords[] {pc}, 0, ev[5], 1f, 1f, 0, 0, android.view.InputDevice.SOURCE_STYLUS, 0);
        if (Boolean.getBoolean("apklayer.debugkeys"))
            System.out.println("[apklayer] pen action=" + MotionEvent.actionToString(act) + " tool=" + ev[4] + " at " + ev[2] + "," + ev[3]);
        if (hover) {
            penHover = act != MotionEvent.ACTION_HOVER_EXIT;
            motion.send(e, true);
        } else {
            if (penHover && action == MotionEvent.ACTION_DOWN) {  // the hover ends where the pen touches
                MotionEvent exit = MotionEvent.obtain(e);
                exit.setAction(MotionEvent.ACTION_HOVER_EXIT);
                motion.send(exit, true);
                penHover = false;
            }
            inject(e);
        }
    }

    private int indexOf(int finger) {
        int i = 0;
        for (int id : fingers.keySet()) {
            if (id == finger) return i;
            i++;
        }
        return -1;
    }

    private void injectTouch(long now, int action) {
        int n = fingers.size();
        MotionEvent.PointerProperties[] props = new MotionEvent.PointerProperties[n];
        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[n];
        int i = 0;
        for (java.util.Map.Entry<Integer, float[]> e : fingers.entrySet()) {
            props[i] = new MotionEvent.PointerProperties();
            props[i].id = pointerIds.getOrDefault(e.getKey(), 0);
            props[i].toolType = MotionEvent.TOOL_TYPE_FINGER;
            coords[i] = new MotionEvent.PointerCoords();
            coords[i].x = e.getValue()[0];
            coords[i].y = e.getValue()[1];
            coords[i].pressure = 1f;
            coords[i].size = 1f;
            i++;
        }
        if (Boolean.getBoolean("apklayer.debugkeys"))
            System.out.println("[apklayer] touch action=" + MotionEvent.actionToString(action) + " pointers=" + n
                    + " at " + coords[0].x + "," + coords[0].y);
        inject(MotionEvent.obtain(touchDownTime, now, action, n, props, coords, 0, 0, 1f, 1f, 0, 0,
                android.view.InputDevice.SOURCE_TOUCHSCREEN, 0));
    }

    /**
     * Views that don't handle ACTION_SCROLL still scroll by touch: replay the wheel as a short touch
     * drag (DOWN, a few MOVEs, UP) so the velocity tracker produces a fling (PLAN archive P2.4).
     */
    private void wheelAsDrag(MotionEvent scroll) {
        float notchPx = 64 * android.content.res.Resources.getSystem().getDisplayMetrics().density;
        float dy = scroll.getAxisValue(MotionEvent.AXIS_VSCROLL) * notchPx;   // + = content moves down
        float dx = scroll.getAxisValue(MotionEvent.AXIS_HSCROLL) * -notchPx;
        if (dy == 0 && dx == 0) return;
        float x = scroll.getX(), y = scroll.getY();
        long t = SystemClock.uptimeMillis();
        int steps = 5;
        inject(MotionEvent.obtain(t, t, MotionEvent.ACTION_DOWN, x, y, 0));
        for (int i = 1; i <= steps; i++) {
            inject(MotionEvent.obtain(t, t + i * 16L, MotionEvent.ACTION_MOVE, x + dx * i / steps, y + dy * i / steps, 0));
        }
        inject(MotionEvent.obtain(t, t + (steps + 1) * 16L, MotionEvent.ACTION_UP, x + dx, y + dy, 0));
    }
}
