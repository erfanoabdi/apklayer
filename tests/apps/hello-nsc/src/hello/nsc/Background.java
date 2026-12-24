package hello.nsc;

import android.app.Service;
import android.content.Intent;
import android.os.IBinder;

public class Background extends Service {
    @Override public IBinder onBind(Intent intent) { return null; }
    @Override public int onStartCommand(Intent intent, int flags, int id) { return START_NOT_STICKY; }
}
