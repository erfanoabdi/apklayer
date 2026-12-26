package hello.appprocess;

import android.content.Intent;

/** Starts one service and binds another of the application's process, starts one it stops at once, and one of a process of its own. */
public class Main extends android.app.Activity {
    @Override protected void onCreate(android.os.Bundle state) {
        super.onCreate(state);
        App.say("activity");
        startService(new Intent(this, Started.class));
        startService(new Intent(this, Brief.class));
        System.out.println("[appprocess] start returned first=" + !Started.created + " stopped=" + stopService(new Intent(this, Brief.class)));
        startService(new Intent(this, Other.class));
        bindService(new Intent(this, Bound.class), new android.content.ServiceConnection() {
            @Override public void onServiceConnected(android.content.ComponentName name, android.os.IBinder binder) {
                App.say("connected local=" + (binder instanceof Bound.Local));
            }
            @Override public void onServiceDisconnected(android.content.ComponentName name) {}
        }, BIND_AUTO_CREATE);
    }
}
