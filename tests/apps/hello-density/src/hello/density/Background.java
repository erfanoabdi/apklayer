package hello.density;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;

/** A process without a window. */
public class Background extends Service {
    @Override public IBinder onBind(Intent intent) { return null; }
    @Override public int onStartCommand(Intent intent, int flags, int id) { App.report("service", this); return START_NOT_STICKY; }
}
