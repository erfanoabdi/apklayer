package hello.slowsvc;

import android.app.Service;
import android.content.Intent;
import android.os.Binder;
import android.os.IBinder;
import android.os.Parcel;

/** Answers a oneway call on the caller's callback binder 5 s after onBind returned, from a worker thread, whatever became of the binding meanwhile. */
public class SlowService extends Service {
    @Override public IBinder onBind(Intent intent) {
        return new Binder() {
            @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) {
                IBinder callback = data.readStrongBinder();
                new Thread(() -> {
                    try {
                        Thread.sleep(5000);
                        Parcel answer = Parcel.obtain();
                        answer.writeInt(42);
                        callback.transact(1, answer, null, FLAG_ONEWAY);
                        answer.recycle();
                    } catch (Exception failure) { failure.printStackTrace(System.out); }
                }, "slow-answer").start();
                return true;
            }
        };
    }
}
