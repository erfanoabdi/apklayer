package apklayer.host;

import android.text.Selection;
import android.text.Spannable;
import android.view.View;
import android.widget.TextView;

/** The primary selection (X11's PRIMARY, bridge/shell/primary.c): the app's text selection goes to the desktop's, a middle click pastes the desktop's. */
final class HostPrimary {
    ShellClient shell;
    private String last = "";  // the selection as last sent; "" once nothing is selected, so the same text selected again is sent again

    /** A turn of the loop: the focused TextView's selection (not a password's). */
    void follow() {
        View f = HostWindows.focusedView();
        if (!(f instanceof TextView tv)) return;  // other fields report theirs (HostTextBridge.followWebSurrounding)
        int s = tv.getSelectionStart(), e = tv.getSelectionEnd();
        int variation = tv.getInputType() & (android.text.InputType.TYPE_MASK_CLASS | android.text.InputType.TYPE_MASK_VARIATION);
        boolean hidden = variation == 0x81 || variation == 0x91 || variation == 0xe1 || variation == 0x12;  // the password variations
        selected(s < 0 || e < 0 || hidden || Math.abs(e - s) > 60000 ? "" :  // more than a message takes: not copied at every turn
                tv.getText().subSequence(Math.min(s, e), Math.max(s, e)).toString());
    }

    void selected(String text) {
        if (shell == null || text.equals(last)) return;
        last = text;
        if (!text.isEmpty()) shell.sendPrimary(text);
    }

    /** A middle click at (x, y): the text field there takes the text at that place, as on a desktop. */
    void paste(HostTextBridge field, int x, int y, String text) {
        View v = HostWindows.editorAt(x, y);
        if (v == null || text.equals("\n") || !v.requestFocus() && !v.isFocused()) return;
        if (v instanceof TextView tv && tv.getText() instanceof Spannable s) {
            int[] at = new int[2];
            tv.getLocationOnScreen(at);
            Selection.setSelection(s, tv.getOffsetForPosition(x - at[0], y - at[1]));
        }
        field.ime(0, 0, text, "");  // as a keyboard commits it: a WebView's field through its InputConnection, at its cursor
    }
}
