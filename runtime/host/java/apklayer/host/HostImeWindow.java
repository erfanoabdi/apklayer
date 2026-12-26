package apklayer.host;

import android.content.res.Resources;
import android.inputmethodservice.InputMethodService;
import android.os.Bundle;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;
import android.os.Message;
import android.os.Messenger;
import android.os.RemoteException;
import android.util.DisplayMetrics;
import android.view.MotionEvent;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import java.util.List;
import org.robolectric.shadows.NavigationBarInset;

/**
 * apklayer patch: the Android keyboard's window. It runs in the input method's own process and draws its window onto the screen layer of the app that
 * has the focused field (SurfaceFlinger composes it into that app's desktop window), sized like that screen. The app and the keyboard talk over two
 * Messengers that travel with the EditorInfo: the keyboard says how tall it is (the app's IME inset), the app hands it the touches on it.
 * shortcut: the size is that of the moment the field took focus (a window resized meanwhile gets it at the next focus), and Back goes to the app.
 */
public final class HostImeWindow {
    private HostImeWindow() {}

    private static final String STACK = "apklayer.stack", WIDTH = "apklayer.w", HEIGHT = "apklayer.h", DPI = "apklayer.dpi", APP = "apklayer.app";
    private static final int SHOWN = 1, TOUCH = 2;

    // ---- the app's half ----

    private static volatile int height;  // of the keyboard over this app's screen (0: none)
    private static Messenger keyboard;
    private static boolean touching;  // the gesture under way began on the keyboard

    static int height() { return height; }

    /** What the field sends along: where the keyboard draws and how to answer. Main thread. */
    static void offer(EditorInfo info) {
        String stack = System.getProperty("apklayer.layerstack");
        if (stack == null) return;
        DisplayMetrics screen = Resources.getSystem().getDisplayMetrics();
        if (info.extras == null) info.extras = new Bundle();
        info.extras.putInt(STACK, Integer.parseInt(stack));
        info.extras.putInt(WIDTH, screen.widthPixels);
        info.extras.putInt(HEIGHT, screen.heightPixels);
        info.extras.putInt(DPI, screen.densityDpi);
        info.extras.putParcelable(APP, app);
        info.imeOptions |= EditorInfo.IME_FLAG_NO_FULLSCREEN | EditorInfo.IME_FLAG_NO_EXTRACT_UI;  // desktop windows are landscape: not the whole screen
    }

    private static final Messenger app = new Messenger(new Handler(Looper.getMainLooper(), message -> {
        if (message.what != SHOWN) return false;
        keyboard = message.replyTo;
        inset(message.arg1);
        if (message.arg1 > 0) try {
            keyboard.getBinder().linkToDeath(() -> new Handler(Looper.getMainLooper()).post(() -> inset(0)), 0);
        } catch (RemoteException gone) { inset(0); }
        return true;
    }));

    /** The keyboard covers this much of the app's screen. Main thread. */
    static void inset(int px) {
        if (px == height) return;
        System.out.println("[apklayer] Android keyboard " + px + " px");
        NavigationBarInset.setIme(height = px);
    }

    /** A pointer event for the app: null when it was the keyboard's. Main thread. */
    static MotionEvent touch(MotionEvent e) {
        if (e.getActionMasked() == MotionEvent.ACTION_DOWN)
            touching = height > 0 && e.getY() >= Resources.getSystem().getDisplayMetrics().heightPixels - height;
        if (!touching) return e;
        try {
            keyboard.send(Message.obtain(null, TOUCH, MotionEvent.obtain(e)));
        } catch (RemoteException gone) { inset(0); }
        return null;
    }

    // ---- the keyboard's half ----

    private static InputMethodService service;
    private static Messenger client;

    /** The keyboard is about to start input on a field (ShadowHostInputMethodService). Main thread. */
    static void target(InputMethodService ime, EditorInfo info) {
        Bundle extras = info == null ? null : info.extras;
        if (extras == null || !extras.containsKey(STACK)) return;
        service = ime;
        client = extras.getParcelable(APP, Messenger.class);
        org.robolectric.shadows.VirtualDisplays.STACKS.put(android.view.Display.DEFAULT_DISPLAY, extras.getInt(STACK));
        int dpi = extras.getInt(DPI);
        HostConfiguration.resize("w" + extras.getInt(WIDTH) * 160 / dpi + "dp-h" + extras.getInt(HEIGHT) * 160 / dpi + "dp-" + dpi + "dpi", List.of());
    }

    /** The keyboard's window came up (after its first layout) or went away. */
    static void shown(boolean up) {
        if (client == null) return;
        View decor = service.getWindow().getWindow().getDecorView();
        if (!up) { tell(0); return; }
        decor.addOnLayoutChangeListener((v, l, t, r, b, ol, ot, or, ob) -> measure(v));
        measure(decor);
    }

    private static void measure(View decor) {
        if (!decor.isShown() || decor.getHeight() == 0) return;
        InputMethodService.Insets insets = new InputMethodService.Insets();
        service.onComputeInsets(insets);
        tell(decor.getHeight() - insets.contentTopInsets);
    }

    private static void tell(int px) {
        Message message = Message.obtain(null, SHOWN, px, 0);
        message.replyTo = touches;
        try { client.send(message); } catch (RemoteException gone) { client = null; }
    }

    private static final Messenger touches = new Messenger(new Handler(Looper.getMainLooper(), message -> {
        if (message.what != TOUCH) return false;
        View decor = service.getWindow().getWindow().getDecorView();
        MotionEvent e = (MotionEvent) message.obj;
        int[] at = new int[2];
        decor.getLocationOnScreen(at);
        e.offsetLocation(-at[0], -at[1]);
        decor.dispatchTouchEvent(e);
        e.recycle();
        return true;
    }));
}
