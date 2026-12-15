package hello.nativeactivity;

import android.app.NativeActivity;

/** A NativeActivity whose library (hello.c) reads its input through the InputQueue and ends with finish(); the Java side only reports the lifecycle. */
public class Main extends NativeActivity {
    @Override protected void onResume() {
        super.onResume();
        System.out.println("[hello-nativeactivity] java onResume");
    }

    @Override protected void onDestroy() {
        System.out.println("[hello-nativeactivity] java onDestroy isFinishing=" + isFinishing());
        super.onDestroy();
    }
}
