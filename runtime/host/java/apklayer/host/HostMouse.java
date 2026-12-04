package apklayer.host;

import android.os.Handler;
import android.os.Looper;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.ViewRootImpl;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * The mouse beyond the primary button (which stays a finger on the touchscreen, HostInput.click): the wheel, the other buttons as a
 * mouse's ACTION_BUTTON_PRESS / RELEASE, and pointer capture, where every event is SOURCE_MOUSE_RELATIVE with the motion as its position,
 * as InputReader makes them. Capture state is the main thread's.
 */
final class HostMouse {
    private static final int MOTION = 0, BUTTON = 1, CAPTURE_LOST = 2;  // bridge/shell/shell.h MOUSE_*

    static volatile ShellClient shell;
    private static ViewRootImpl captured;
    private static int capturedButtons;

    private final HostInput input;
    private final Handler main = new Handler(Looper.getMainLooper());
    private int buttons;  // held outside a capture
    private long downTime;

    HostMouse(HostInput input) {
        this.input = input;
    }

    static void requestCapture(ViewRootImpl root, boolean on) {
        new Handler(Looper.getMainLooper()).post(() -> {
            if (!on) {
                if (captured == root) release();
                return;
            }
            if (captured == root || shell == null) return;
            release();
            captured = root;
            changed(root, true);
            shell.sendPointerCapture(true);
        });
    }

    /** Ends the capture, if there is one (main thread). */
    static void release() {
        ViewRootImpl root = captured;
        if (root == null) return;
        captured = null;
        capturedButtons = 0;
        shell.sendPointerCapture(false);
        changed(root, false);
    }

    private static void changed(ViewRootImpl root, boolean on) {
        System.out.println("[apklayer] pointer capture " + (on ? "on" : "off"));
        ReflectionHelpers.callInstanceMethod(root, "dispatchPointerCaptureChanged", ClassParameter.from(boolean.class, on));
    }

    /** {20, kind, a, b, x, y} from the shell. */
    void onEvent(long now, int[] ev) {
        main.post(() -> {
            if (ev[1] == MOTION) {
                if (captured != null) send(now, capturedButtons != 0 ? MotionEvent.ACTION_MOVE : MotionEvent.ACTION_HOVER_MOVE, ev[2] / 100f, ev[3] / 100f, capturedButtons, 0);
            } else if (ev[1] == BUTTON) {
                button(now, ev[2], ev[3] != 0, ev[4], ev[5]);
            } else if (ev[1] == CAPTURE_LOST) {
                release();
            }
        });
    }

    /** The wheel (main thread): to the capturing window as a relative mouse's, else to the window under the pointer. */
    void scroll(MotionEvent e) {
        if (captured == null) {
            HostWindows.dispatchToTopWindow(e);
            return;
        }
        MotionEvent copy = MotionEvent.obtain(e);
        copy.setSource(InputDevice.SOURCE_MOUSE_RELATIVE);
        copy.setLocation(0, 0);
        captured.dispatchInputEvent(copy);
    }

    /** One mouse pointer. */
    MotionEvent event(long now, int action, float x, float y, int state, int source) {
        MotionEvent.PointerProperties pp = new MotionEvent.PointerProperties();
        pp.id = 0;
        pp.toolType = MotionEvent.TOOL_TYPE_MOUSE;
        MotionEvent.PointerCoords pc = new MotionEvent.PointerCoords();
        pc.x = x;
        pc.y = y;
        pc.pressure = state != 0 ? 1f : 0f;
        if (source == InputDevice.SOURCE_MOUSE_RELATIVE) {
            pc.setAxisValue(MotionEvent.AXIS_RELATIVE_X, x);
            pc.setAxisValue(MotionEvent.AXIS_RELATIVE_Y, y);
        }
        return MotionEvent.obtain(downTime != 0 ? downTime : now, now, action, 1, new MotionEvent.PointerProperties[] {pp},
                new MotionEvent.PointerCoords[] {pc}, 0, state, 1f, 1f, 0, 0, source, 0);
    }

    private void send(long now, int action, float x, float y, int state, int actionButton) {
        MotionEvent e = event(now, action, x, y, state, InputDevice.SOURCE_MOUSE_RELATIVE);
        if (actionButton != 0) e.setActionButton(actionButton);
        captured.dispatchInputEvent(e);
    }

    private void button(long now, int code, boolean pressed, int x, int y) {
        int b = switch (code) {
            case 0x110 -> MotionEvent.BUTTON_PRIMARY;
            case 0x111 -> MotionEvent.BUTTON_SECONDARY;
            case 0x112 -> MotionEvent.BUTTON_TERTIARY;
            case 0x113, 0x116 -> MotionEvent.BUTTON_BACK;
            case 0x114, 0x115 -> MotionEvent.BUTTON_FORWARD;
            default -> 0;
        };
        if (b == 0) return;
        if (captured != null) {
            if (pressed == ((capturedButtons & b) != 0)) return;
            if (pressed) {
                if (capturedButtons == 0) downTime = now;
                capturedButtons |= b;
                if (capturedButtons == b) send(now, MotionEvent.ACTION_DOWN, 0, 0, capturedButtons, 0);
                send(now, MotionEvent.ACTION_BUTTON_PRESS, 0, 0, capturedButtons, b);
            } else {
                capturedButtons &= ~b;
                send(now, MotionEvent.ACTION_BUTTON_RELEASE, 0, 0, capturedButtons, b);
                if (capturedButtons == 0) send(now, MotionEvent.ACTION_UP, 0, 0, 0, 0);
            }
            return;
        }
        if (pressed == ((buttons & b) != 0)) return;
        buttons = pressed ? buttons | b : buttons & ~b;
        if (b == MotionEvent.BUTTON_BACK || b == MotionEvent.BUTTON_FORWARD) {  // as Android's keys for these buttons
            input.injectKey(new KeyEvent(now, now, pressed ? KeyEvent.ACTION_DOWN : KeyEvent.ACTION_UP,
                    b == MotionEvent.BUTTON_BACK ? KeyEvent.KEYCODE_BACK : KeyEvent.KEYCODE_FORWARD, 0), false);
            return;
        }
        MotionEvent e = event(now, pressed ? MotionEvent.ACTION_BUTTON_PRESS : MotionEvent.ACTION_BUTTON_RELEASE, x, y, buttons, InputDevice.SOURCE_MOUSE);
        e.setActionButton(b);
        boolean handled = HostWindows.dispatchToTopWindow(e);
        if (!handled && pressed && b == MotionEvent.BUTTON_SECONDARY) HostWindows.longClickAt(x, y);
    }
}
