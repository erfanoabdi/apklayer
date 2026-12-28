package hello.resize;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.res.Configuration;
import android.os.Bundle;
import android.os.Handler;
import android.widget.TextView;

/** No configChanges: a settled resize recreates it, with the saved state and without the old instance's dialog (tests/vm/resize-relaunch.py).
 *  A press of Enter starts Handled, which declares them and only gets onConfigurationChanged. */
public class Main extends Activity {
    private static AlertDialog dialog;
    private int creates;

    static String size(Activity a) {
        Configuration c = a.getResources().getConfiguration();
        return c.screenWidthDp + "x" + c.screenHeightDp + " " + (c.orientation == 2 ? "landscape" : "portrait");
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        creates = state == null ? 1 : state.getInt("creates") + 1;
        setContentView(new TextView(this));
        AlertDialog old = dialog;
        dialog = new AlertDialog.Builder(this).setMessage("resize").show();
        System.out.println("[resize] onCreate #" + creates + " " + size(this));
        if (old != null) new Handler(getMainLooper()).postDelayed(() -> System.out.println(
                "[resize] old dialog attached=" + old.getWindow().getDecorView().isAttachedToWindow()), 200);
    }

    @Override protected void onSaveInstanceState(Bundle out) { super.onSaveInstanceState(out); out.putInt("creates", creates); }

    @Override public void onConfigurationChanged(Configuration c) { super.onConfigurationChanged(c); System.out.println("[resize] Main onConfigurationChanged " + size(this)); }

    @Override public boolean dispatchKeyEvent(android.view.KeyEvent e) { return handover(e) || super.dispatchKeyEvent(e); }

    private boolean handover(android.view.KeyEvent e) {
        if (e.getKeyCode() != android.view.KeyEvent.KEYCODE_ENTER) return false;
        if (e.getAction() == android.view.KeyEvent.ACTION_UP) { dialog.dismiss(); startActivity(new Intent(this, Handled.class)); }
        return true;
    }

    @Override public void onAttachedToWindow() { dialog.setOnKeyListener((d, k, e) -> handover(e)); }
}
