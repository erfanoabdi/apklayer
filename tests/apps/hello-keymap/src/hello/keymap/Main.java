package hello.keymap;

import android.app.Activity;
import android.os.Bundle;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

/** tests/vm/keymap.py: logs every touch (each pointer: its id and its place as a share of the view) and every key that reaches the app. */
public class Main extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        View v = new View(this) {
            @Override protected void onSizeChanged(int w, int h, int ow, int oh) { System.out.println("[hello-keymap] size " + w + "x" + h); }
            @Override public boolean onTouchEvent(MotionEvent e) {
                StringBuilder s = new StringBuilder("[hello-keymap] touch " + MotionEvent.actionToString(e.getActionMasked()) + " n=" + e.getPointerCount() + " h=" + e.getHistorySize() + " t=" + e.getEventTime());  // h: batched moves: the samples between two frames
                for (int i = 0; i < e.getPointerCount(); i++)
                    s.append(String.format(" p%d=%.3f,%.3f", e.getPointerId(i), e.getX(i) / getWidth(), e.getY(i) / getHeight()));
                System.out.println(s);
                return true;
            }
        };
        setContentView(v);
        System.out.println("[hello-keymap] ready");
    }

    /** a mouse, a stick or a trigger that reaches the app (the mapping eats the ones it maps) */
    @Override public boolean dispatchGenericMotionEvent(MotionEvent e) {
        System.out.println("[hello-keymap] generic src=" + Integer.toHexString(e.getSource()) + " " + MotionEvent.actionToString(e.getActionMasked()));
        return super.dispatchGenericMotionEvent(e);
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        if (e.getAction() == KeyEvent.ACTION_DOWN) System.out.println("[hello-keymap] key " + e.getKeyCode());
        return super.dispatchKeyEvent(e);
    }
}
