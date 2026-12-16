package hello.slowsvc;

import android.app.Activity;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Bundle;
import android.os.IBinder;
import android.os.Parcel;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;

/** Binds SlowService (own process), sends it a callback, unbinds at once (its last service ends) and waits for the answer it sends 5 s later. */
public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try { run(); } catch (Throwable failure) { failure.printStackTrace(System.out); System.out.println("[ss] FAIL " + failure); }
        }, "ss-caller").start();
    }

    private void run() throws Exception {
        CountDownLatch connected = new CountDownLatch(1), answered = new CountDownLatch(1);
        IBinder[] service = new IBinder[1];
        int[] value = new int[1];
        ServiceConnection connection = new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName name, IBinder binder) { service[0] = binder; connected.countDown(); }
            @Override public void onServiceDisconnected(ComponentName name) { }
        };
        if (!bindService(new Intent(this, SlowService.class), connection, Context.BIND_AUTO_CREATE)) throw new AssertionError("bind");
        if (!connected.await(20, TimeUnit.SECONDS)) throw new AssertionError("no connection");
        Binder callback = new Binder() {
            @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) { value[0] = data.readInt(); answered.countDown(); return true; }
        };
        Parcel data = Parcel.obtain();
        data.writeStrongBinder(callback);
        service[0].transact(1, data, null, IBinder.FLAG_ONEWAY);
        data.recycle();
        unbindService(connection);
        System.out.println("[ss] unbound, waiting for the answer");
        if (!answered.await(30, TimeUnit.SECONDS)) throw new AssertionError("the service's answer never came (its process ended with its last service?)");
        if (value[0] != 42) throw new AssertionError("answer " + value[0]);
        System.out.println("[ss] PASS slow: the callback arrived 5 s after the unbind");
    }
}
