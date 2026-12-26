package apklayer.host;

import android.os.IBinder;
import android.os.IInterface;
import android.os.Looper;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * The app's half of the input method binding (InputMethodManager.startInputInner): when a text field takes focus, its InputConnection wrapped in the
 * framework's RemoteInputConnectionImpl (what the IME's commitText and friends reach, run on the main looper) and its EditorInfo go to the hub
 * (HubInputMethods), which starts input on the user's Android IME; when no field has focus, the hub unbinds it.
 */
final class HostInputMethodClient {
    private HostInputMethodClient() {}

    private static View served;
    // off the main thread, in order: the hub reads the settings provider to choose the IME, and a main thread blocked on that stalls the app
    private static final ExecutorService calls = Executors.newSingleThreadExecutor(task -> {
        Thread thread = new Thread(task, "input-method-client"); thread.setDaemon(true); return thread;
    });
    private static int screen;  // its size when input started on the field
    private static IBinder connected;  // the served field's connection and EditorInfo, for starting input again
    private static EditorInfo editorInfo;

    /** Input starts again on the served field, for the Android keyboard: a show request with it down, a resized screen. The same connection: the
     * desktop's input method keeps editing through the one it has. */
    static void show() { if (HostImeWindow.height() == 0) again(); }

    private static void again() {
        if (served == null || connected == null) return;
        screen = HostImeWindow.screen();
        HostImeWindow.offer(editorInfo);
        IBinder binder = connected;
        EditorInfo info = editorInfo;
        calls.execute(() -> HubClient.current().startInput(binder, info));
    }

    /** The focused text field, or null (AppHost's loop asks every turn: only a change reaches the hub). */
    static void follow(View editor) {
        if (!HubClient.connected()) return;
        if (editor == served) {
            if (editor != null && HostImeWindow.screen() != screen) again();
            return;
        }
        served = editor;
        connected = null;
        screen = HostImeWindow.screen();
        if (editor == null) HostImeWindow.inset(0);
        if (editor == null) { calls.execute(() -> HubClient.current().finishInput()); return; }
        EditorInfo info = new EditorInfo();
        info.packageName = editor.getContext().getPackageName();
        info.fieldId = editor.getId();
        InputConnection connection = editor.onCreateInputConnection(info);
        if (connection == null) { calls.execute(() -> HubClient.current().finishInput()); return; }
        HostImeWindow.offer(info);
        try {
            Object remote = ReflectionHelpers.callConstructor(Class.forName("android.view.inputmethod.RemoteInputConnectionImpl"),
                    ClassParameter.from(Looper.class, Looper.getMainLooper()), ClassParameter.from(InputConnection.class, connection),
                    ClassParameter.from(InputMethodManager.class, editor.getContext().getSystemService(InputMethodManager.class)), ClassParameter.from(View.class, editor));
            IBinder binder = ((IInterface) remote).asBinder();
            connected = binder;
            editorInfo = info;
            calls.execute(() -> HubClient.current().startInput(binder, info));
        } catch (ClassNotFoundException | RuntimeException failure) { System.out.println("[apklayer] cannot start input: " + failure); }
    }
}
