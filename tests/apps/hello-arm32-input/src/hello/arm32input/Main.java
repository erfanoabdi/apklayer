package hello.arm32input;

import android.app.Activity;
import android.content.Context;
import android.opengl.GLSurfaceView;
import android.os.Bundle;
import android.text.Editable;
import android.text.TextWatcher;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.widget.EditText;
import android.widget.LinearLayout;
import javax.microedition.khronos.egl.EGLConfig;
import javax.microedition.khronos.opengles.GL10;

/** An armeabi-v7a-only app that reports its input from native code: every MotionEvent (action, position, pointer count) and KeyEvent (action, keycode),
 *  the text of its field and Back, through JNI into libhello.so (input.c), also through the queue the GLSurfaceView's render thread reads (SDL style). */
public class Main extends Activity {
    static native void onTouch(int action, int x, int y, int count, int x1, int y1);
    static native void onKey(int action, int code, int unicode, int meta);
    static native void onText(String text);
    static native void onBack();
    static native void nativeSize(int w, int h);
    static native void nativeDraw();

    static class Surface extends GLSurfaceView {
        Surface(Context c) {
            super(c);
            setEGLContextClientVersion(2);
            setRenderer(new Renderer() {
                @Override public void onSurfaceCreated(GL10 gl, EGLConfig config) {}
                @Override public void onSurfaceChanged(GL10 gl, int w, int h) { nativeSize(w, h); }
                @Override public void onDrawFrame(GL10 gl) { nativeDraw(); }
            });
            setRenderMode(RENDERMODE_CONTINUOUSLY);
        }

        @Override public boolean onTouchEvent(MotionEvent e) {
            boolean two = e.getPointerCount() > 1;
            onTouch(e.getActionMasked(), (int) e.getX(), (int) e.getY(), e.getPointerCount(), two ? (int) e.getX(1) : -1, two ? (int) e.getY(1) : -1);
            return true;
        }
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        System.loadLibrary("hello");
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        EditText field = new EditText(this);
        field.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            public void onTextChanged(CharSequence s, int a, int b, int c) {}
            public void afterTextChanged(Editable s) { onText(s.toString()); }
        });
        root.addView(field, new LinearLayout.LayoutParams(-1, 100));
        root.addView(new Surface(this), new LinearLayout.LayoutParams(-1, -1));
        setContentView(root);
        System.out.println("[hello-arm32-input] created, jvm " + System.getProperty("os.arch"));
    }

    @Override public boolean dispatchKeyEvent(KeyEvent e) {
        onKey(e.getAction(), e.getKeyCode(), e.getUnicodeChar(), e.getMetaState());
        return super.dispatchKeyEvent(e);
    }

    @Override public void onBackPressed() { onBack(); }  // does not finish: the test goes on
}
