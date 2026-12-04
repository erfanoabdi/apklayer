package hello.idle;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

/** tests/vm/hostidle.py: puts a service into each state that keeps, or does not keep, a process without a window. */
public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        startService(new Intent(this, Services.Started.class));
        startForegroundService(new Intent(this, Services.Foreground.class));
        bindService(new Intent(this, Services.Bound.class), Services.NONE, Context.BIND_AUTO_CREATE);
        android.content.ServiceConnection cycle = new android.content.ServiceConnection() {
            @Override public void onServiceConnected(android.content.ComponentName name, android.os.IBinder binder) {
                // long after both processes of the cycle have started and bound each other
                new Handler(Looper.getMainLooper()).postDelayed(() -> { unbindService(this); System.out.println("[idle] window left the cycle"); }, 8000);
            }
            @Override public void onServiceDisconnected(android.content.ComponentName name) { }
        };
        bindService(new Intent(this, Services.CycleA.class), cycle, Context.BIND_AUTO_CREATE);
    }
}
