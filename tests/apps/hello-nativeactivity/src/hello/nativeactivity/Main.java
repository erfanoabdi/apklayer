package hello.nativeactivity;

import android.app.NativeActivity;

/** A NativeActivity whose library (hello.c) reads its input through the InputQueue and ends with finish(); the Java side only reports the lifecycle. */
public class Main extends NativeActivity {
    @Override protected void onResume() {
        super.onResume();
        System.out.println("[hello-nativeactivity] java onResume");
    }

    @Override public boolean onKeyDown(int code, android.view.KeyEvent event) {  // a key the library did not handle
        System.out.println("[hello-nativeactivity] java onKeyDown " + code);
        if (code != android.view.KeyEvent.KEYCODE_R) return super.onKeyDown(code, event);
        recreate();
        return true;
    }

    @Override protected void onDestroy() {
        System.out.println("[hello-nativeactivity] java onDestroy isFinishing=" + isFinishing());
        super.onDestroy();
    }
}
