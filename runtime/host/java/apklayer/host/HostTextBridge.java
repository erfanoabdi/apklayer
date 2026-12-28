package apklayer.host;

import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;
import org.robolectric.shadows.ShadowInputMethodManager;
import org.robolectric.util.ReflectionHelpers;

/** Text input and clipboard between the app and the shell: the IME on and off for the focused field, composing text, the system selection. */
final class HostTextBridge {
    ShellClient shell;
    final HostClipboard clipboard = new HostClipboard();  // HTML and images; the text path below
    final HostPrimary primary = new HostPrimary();  // the text selection, and middle-click paste
    private View imeField;             // the focused field the shell's input method serves (null: none)
    private boolean androidKeyboard;   // an Android keyboard serves it instead of the host's
    private String surrounding = "";   // its cursor, anchor and text as last sent (followSurrounding)
    private String lastClipboard = ""; // last text exchanged with the shell, to avoid echo loops
    private View composingIn;          // the field holding the IME's preedit (text-input-v3: a done replaces only an existing preedit)

    /** Tells the shell when a text field gets or loses focus, with its EditorInfo's input type and IME options (the keyboard's layout and Enter key). */
    void followTextInput() {
        View editor = HostWindows.focusedEditor();
        HostInputMethodClient.follow(editor);
        HostAutofill.follow(editor);
        if (shell == null) return;
        // on a phone an enabled Android keyboard is the keyboard: the field is not the host's, whose on-screen one would cover it (asked each
        // turn: a field focused at launch is seen before the window's style is known)
        boolean own = editor != null && HostImeWindow.phone
                && !editor.getContext().getSystemService(InputMethodManager.class).getEnabledInputMethodList().isEmpty();
        if (editor != imeField || own != androidKeyboard) {
            imeField = editor;
            androidKeyboard = own;
            surrounding = "";
            cursor = "";
            monitored = null;
            ic = null;
            EditorInfo info = icInfo;
            info.inputType = info.imeOptions = 0;
            if (editor != null) connection(editor);  // its type and options; ime() edits through the same connection
            boolean host = editor != null && !own;
            shell.sendTextInput(host ? 1 : 0, info.inputType, info.imeOptions);
            if (host && android.os.SystemClock.uptimeMillis() - showWanted < 1000) shell.sendTextInput(2, 0, 0);
            if (editor != null) showWanted = 0;
            if (Boolean.getBoolean("apklayer.debugkeys"))
                System.out.println("[apklayer] text input " + (editor != null ? "on, type 0x" + Integer.toHexString(info.inputType) + " options 0x" + Integer.toHexString(info.imeOptions) : "off"));
        }
        followSurrounding();
        followCursor();
        primary.follow();
    }

    private String cursor = "";   // the cursor rectangle as last sent (sendCursor)
    private android.view.inputmethod.InputConnection monitored;  // the non-TextView field's connection asked for cursor updates
    private final android.view.inputmethod.CursorAnchorInfo.Builder anchor = new android.view.inputmethod.CursorAnchorInfo.Builder();
    private final android.graphics.Matrix toScreen = new android.graphics.Matrix();

    /** The text cursor, for the desktop input method's candidate window. A TextView is asked for its CursorAnchorInfo each turn (its Editor's
     * own notifier needs system_server's input session); a WebView is asked once to report it (ImeShadow.updateCursorAnchorInfo). */
    private void followCursor() {
        if (imeField instanceof android.widget.TextView tv) {
            android.view.inputmethod.CursorAnchorInfo info = ReflectionHelpers.callInstanceMethod(android.widget.TextView.class, tv, "getCursorAnchorInfo",
                    ReflectionHelpers.ClassParameter.from(int.class, android.view.inputmethod.InputConnection.CURSOR_UPDATE_FILTER_INSERTION_MARKER),
                    ReflectionHelpers.ClassParameter.from(android.view.inputmethod.CursorAnchorInfo.Builder.class, anchor),
                    ReflectionHelpers.ClassParameter.from(android.graphics.Matrix.class, toScreen));
            if (info != null) sendCursor(info);
        } else if (imeField != null) {
            android.view.inputmethod.InputConnection ic = connection(imeField);
            if (ic == null || ic == monitored) return;
            monitored = ic;
            Runnable ask = () -> ic.requestCursorUpdates(android.view.inputmethod.InputConnection.CURSOR_UPDATE_IMMEDIATE
                    | android.view.inputmethod.InputConnection.CURSOR_UPDATE_MONITOR);
            android.os.Handler handler = ic.getHandler();
            if (handler == null || handler.getLooper() == android.os.Looper.myLooper()) ask.run();
            else handler.post(ask);
        }
    }

    /** The insertion marker in screen pixels (the coordinates input arrives in) to the shell, when it moved. */
    private void sendCursor(android.view.inputmethod.CursorAnchorInfo info) {
        float x = info.getInsertionMarkerHorizontal(), top = info.getInsertionMarkerTop(), bottom = info.getInsertionMarkerBottom();
        if (Float.isNaN(x) || Float.isNaN(top) || Float.isNaN(bottom)) return;
        float[] p = {x, top, x, bottom};
        info.getMatrix().mapPoints(p);
        String state = Math.round(p[0]) + "," + Math.round(p[1]) + "," + Math.round(p[3]);
        if (state.equals(cursor) || shell == null) return;
        cursor = state;
        shell.sendCursor(Math.round(p[0]), Math.round(p[1]), Math.round(p[3]));
        if (Boolean.getBoolean("apklayer.debugkeys")) System.out.println("[apklayer] text cursor " + state);
    }

    /** The focused field's text around the cursor and its selection, when they change: the phones' keyboards (Maliit) need them for Backspace
     * after a cursor move or with a selection, and for capitals at a sentence's start. Not while composing (Qt's excludes the preedit), not a password.
     * 500 characters each side; a WebView's field is asked through its InputConnection (followWebSurrounding) */
    private void followSurrounding() {
        if (imeField != null && !(imeField instanceof android.widget.TextView)) { followWebSurrounding(); return; }
        if (!(imeField instanceof android.widget.TextView tv) || !(tv.getText() instanceof android.text.Spannable text)) return;
        int s = tv.getSelectionStart(), e = tv.getSelectionEnd();
        if (s < 0 || android.view.inputmethod.BaseInputConnection.getComposingSpanStart(text) >= 0) return;
        int variation = tv.getInputType() & (android.text.InputType.TYPE_MASK_CLASS | android.text.InputType.TYPE_MASK_VARIATION);
        boolean hidden = variation == 0x81 || variation == 0x91 || variation == 0xe1 || variation == 0x12;  // the password variations
        int from = hidden ? s : Math.max(0, Math.min(s, e) - 500), to = hidden ? s : Math.min(text.length(), Math.max(s, e) + 500);
        if (hidden) e = s;
        String around = text.subSequence(from, to).toString(), state = (s - from) + "," + (e - from) + "," + around;
        if (state.equals(surrounding)) return;
        surrounding = state;
        shell.sendSurrounding(e - from, s - from, around);  // Qt's cursor is the selection's moving end (Android's end), its anchor the start
    }

    private long webAt;                                       // when it was last asked
    private volatile boolean webBusy;

    /** The text around the cursor of a field that is no TextView (Chromium's), from its InputConnection on the thread it names, at most every 300 ms
     * (each answer is a round trip to the renderer). Not for passwords. */
    private void followWebSurrounding() {
        long now = System.nanoTime();
        if (webBusy || now - webAt < 300_000_000L) return;
        webAt = now;
        android.view.inputmethod.InputConnection ic = connection(imeField);  // the one ime() edits through
        int variation = icInfo.inputType & (android.text.InputType.TYPE_MASK_CLASS | android.text.InputType.TYPE_MASK_VARIATION);
        if (ic == null || variation == 0x81 || variation == 0x91 || variation == 0xe1 || variation == 0x12) return;
        View field = imeField;
        Runnable ask = () -> {
            try {
                CharSequence before = ic.getTextBeforeCursor(500, 0), after = ic.getTextAfterCursor(500, 0), selected = ic.getSelectedText(0);
                if (before == null || after == null || field != imeField) return;
                int s = before.length(), e = s + (selected == null ? 0 : selected.length());
                String state = s + "," + e + "," + before + (selected == null ? "" : selected) + after;
                primary.selected(selected == null ? "" : selected.toString());
                if (state.equals(surrounding)) return;
                surrounding = state;
                shell.sendSurrounding(e, s, before.toString() + (selected == null ? "" : selected) + after);
            } finally {
                webBusy = false;
            }
        };
        android.os.Handler handler = ic.getHandler();
        webBusy = true;
        if (handler == null || handler.getLooper() == android.os.Looper.myLooper()) ask.run();
        else if (!handler.post(ask)) webBusy = false;
    }

    /** InputMethodManager.showSoftInput (TextView's tap in a focused field, or the app's own call): the shell shows a keyboard the user closed again;
     * hideSoftInputFromWindow (ImeShadow): the shell hides it, the field keeps focus. */
    void followShowRequests() {
        ImeShadow.bridge = this;
        Shadows.shadowOf(RuntimeEnvironment.getApplication().getSystemService(InputMethodManager.class)).setSoftInputVisibilityHandler(visible -> {
            ReflectionHelpers.setStaticField(ShadowInputMethodManager.class, "softInputVisible", false);  // the shadow reports changes only: every call counts
            if (shell == null) return;
            // after the current message: an app asks as its field takes focus (Compose), before followTextInput saw that field
            new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> showRequest(visible));
        });
    }

    private long showWanted;  // a show that came before its field was seen: followTextInput sends it with the field

    private void showRequest(boolean visible) {
        followTextInput();
        showWanted = visible && imeField == null ? android.os.SystemClock.uptimeMillis() : 0;
        if (imeField == null) return;
        if (visible) HostInputMethodClient.show(); else HostImeWindow.hide();
        shell.sendTextInput(visible ? 2 : 4, 0, 0);
        if (Boolean.getBoolean("apklayer.debugkeys")) System.out.println("[apklayer] text input " + (visible ? "show" : "hide") + " request");
    }

    /** Every hideSoftInputFromWindow reaches the visibility handler (the stock shadow reports only a change from visible, which the handler resets).
     * shortcut: any window token hides it (Android ignores a token of a window that is not the served one); check the token if an app needs it */
    @org.robolectric.annotation.Implements(value = InputMethodManager.class, isInAndroidSdk = false)
    public static final class ImeShadow extends ShadowInputMethodManager {
        static HostTextBridge bridge;

        /** A WebView's report (Chromium, asked by followCursor), on the thread its InputConnection names. */
        @org.robolectric.annotation.Implementation
        protected void updateCursorAnchorInfo(View view, android.view.inputmethod.CursorAnchorInfo info) {
            HostTextBridge b = bridge;
            if (b != null && info != null) new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
                if (view == b.imeField && !(view instanceof android.widget.TextView)) b.sendCursor(info);
            });
        }

        /** restartInput: the field's connection is made again, as the IMM does (Chromium: the page moved focus to another field) */
        @org.robolectric.annotation.Implementation
        @Override protected void restartInput(View view) {
            restarts++;
            super.restartInput(view);
        }

        @org.robolectric.annotation.Implementation
        @Override protected boolean hideSoftInputFromWindow(android.os.IBinder token, int flags, android.os.ResultReceiver receiver) {
            ReflectionHelpers.setStaticField(ShadowInputMethodManager.class, "softInputVisible", true);
            return super.hideSoftInputFromWindow(token, flags, receiver);
        }
    }

    private static volatile int restarts;  // InputMethodManager.restartInput calls (ImeShadow)
    private View icView;                   // the field ime() edits through ic, made for it at icRestarts
    private android.view.inputmethod.InputConnection ic;
    private final EditorInfo icInfo = new EditorInfo();
    private int icRestarts;

    /** The focused field's connection, made once per focus (and per restartInput), as the IMM's startInput does. One per typed character
     * re-initialized Chromium's input connection on every key (a WebView field: the Google sign-in page typed slowly, owner 2026-12-06). */
    private android.view.inputmethod.InputConnection connection(View f) {
        if (f != icView || icRestarts != restarts || ic == null) {
            icView = f;
            icRestarts = restarts;
            icInfo.imeOptions = 0;
            icInfo.inputType = 0;
            ic = f.onCreateInputConnection(icInfo);
        }
        return ic;
    }

    /**
     * IME event (zwp_text_input_v3 done): delete surrounding text, commit, then the new preedit,
     * through the focused field's InputConnection (PLAN archive P2.6).
     */
    void ime(int before, int after, String commit, String preedit) {
        View f = HostWindows.focusedEditor();
        if (f == null) return;
        android.view.inputmethod.InputConnection ic = connection(f);
        if (ic == null) return;
        EditorInfo info = icInfo;
        boolean hadPreedit = composingIn == f;
        composingIn = preedit.isEmpty() ? null : f;
        Runnable edit = () -> {
            ic.beginBatchEdit();
            CharSequence selected = (before > 0 || after > 0) && commit.isEmpty() && preedit.isEmpty() && !hadPreedit ? ic.getSelectedText(0) : null;
            // a keyboard's Backspace or Delete with text selected deletes the selection (Android's IMEs know it; ours send a plain deletion)
            if (selected != null && selected.length() > 0) ic.commitText("", 1);
            else if (before > 0 || after > 0) ic.deleteSurroundingText(before, after);
            int action = info.imeOptions & EditorInfo.IME_MASK_ACTION;
            // a keyboard's Enter (maliit.c commits "\n"): the field's editor action unless it takes newlines, as LatinIME does
            if (commit.equals("\n") && (info.imeOptions & EditorInfo.IME_FLAG_NO_ENTER_ACTION) == 0 && action != EditorInfo.IME_ACTION_NONE
                    && action != EditorInfo.IME_ACTION_UNSPECIFIED) ic.performEditorAction(action);
            else if (!commit.isEmpty()) ic.commitText(commit, 1);
            if (!preedit.isEmpty()) ic.setComposingText(preedit, 1);
            // preedit cancelled; with none placed an empty done (the desktop's IME on enable) is no edit: setComposingText("") would replace the selection
            else if (commit.isEmpty() && hadPreedit) ic.setComposingText("", 1);
            ic.endBatchEdit();
        };
        // an InputConnection names the thread its methods must run on (getHandler): Chromium's (a WebView text field) asserts it. Posted, not
        // waited for, as an IME's calls arrive: Chromium's blocking calls on that thread (getSelectedText here, the surrounding text's queries) need
        // this main thread to answer, and waiting for the edit here stalled both until a timeout. Order holds: Chromium sends the window's key
        // events through the same thread (ThreadedInputConnection.sendKeyEventOnUiThread), and ime() events queue there in turn.
        android.os.Handler handler = ic.getHandler();
        if (handler == null || handler.getLooper() == android.os.Looper.myLooper()) edit.run();
        else handler.post(edit);
        if (Boolean.getBoolean("apklayer.debugkeys") && f instanceof android.widget.TextView tv)
            System.out.println("[apklayer] ime applied, field text: " + tv.getText());
    }

    /** The system selection changed (from the shell): make it the app's primary clip. */
    void clipboardIn(String text) {
        if (text.equals(lastClipboard)) return;
        lastClipboard = text;
        System.out.println("[apklayer] clipboard from the system (" + text.length() + " chars)");
        android.content.ClipboardManager cm =
                RuntimeEnvironment.getApplication().getSystemService(android.content.ClipboardManager.class);
        cm.setPrimaryClip(android.content.ClipData.newPlainText("apklayer", text));
    }

    /** The app changed its primary clip: hand the text to the system selection. */
    void onAppClipboardChanged() {
        android.content.ClipboardManager cm =
                RuntimeEnvironment.getApplication().getSystemService(android.content.ClipboardManager.class);
        android.content.ClipData clip = cm.getPrimaryClip();
        if (clip == null || clip.getItemCount() == 0 || HostClipboard.SYSTEM.equals(clip.getDescription().getLabel())) return;
        if (clipboard.out(clip)) return;
        CharSequence text = clip.getItemAt(0).getText();  // not coerceToText: an item with only a Uri would send its content:// string
        if (text == null || text.length() == 0 || text.toString().equals(lastClipboard)) return;
        lastClipboard = text.toString();
        System.out.println("[apklayer] clipboard to the system (" + text.length() + " chars)");
        if (shell != null) shell.sendClipboard(lastClipboard);
    }

    /** Script step: the app itself copies text. */
    void clipboardCopy(String text) {
        RuntimeEnvironment.getApplication().getSystemService(android.content.ClipboardManager.class)
                .setPrimaryClip(android.content.ClipData.newPlainText("apklayer", text));
    }
}
