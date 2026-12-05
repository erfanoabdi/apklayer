package hello.idle;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.Service;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.Binder;
import android.os.Handler;
import android.os.IBinder;
import android.os.Looper;

/** One service per process; each says in its process's log what happens to it. */
public class Services {
    static final ServiceConnection NONE = new ServiceConnection() {
        @Override public void onServiceConnected(ComponentName name, IBinder binder) { System.out.println("[idle] connected " + name.getShortClassName()); }
        @Override public void onServiceDisconnected(ComponentName name) { System.out.println("[idle] disconnected " + name.getShortClassName()); }
    };

    public static class Base extends Service {
        @Override public void onCreate() { System.out.println("[idle] created " + getClass().getSimpleName() + " pid=" + android.os.Process.myPid()); }
        @Override public int onStartCommand(Intent intent, int flags, int startId) { return START_STICKY; }
        @Override public IBinder onBind(Intent intent) { return new Binder(); }
        @Override public void onDestroy() { System.out.println("[idle] destroyed " + getClass().getSimpleName()); }
    }

    /** Started in the background, never stopped: Android stops it once the app has left the screen. */
    public static class Started extends Base { }

    /** A foreground service, which binds a service of another process: both stay, and keep the app's started services, until it stops itself. */
    public static class Foreground extends Base {
        @Override public int onStartCommand(Intent intent, int flags, int startId) {
            getSystemService(NotificationManager.class).createNotificationChannel(new NotificationChannel("fg", "fg", NotificationManager.IMPORTANCE_LOW));
            startForeground(1, new Notification.Builder(this, "fg").setSmallIcon(android.R.drawable.ic_dialog_info).setContentTitle("idle-check").build());
            bindService(new Intent(this, Held.class), NONE, Context.BIND_AUTO_CREATE);
            new Handler(Looper.getMainLooper()).postDelayed(() -> { System.out.println("[idle] foreground work done"); stopForeground(STOP_FOREGROUND_REMOVE); stopSelf(); }, 50_000);
            return START_NOT_STICKY;
        }
    }

    public static class Held extends Base { }

    /** Bound by the window only: stays as long as the window does. */
    public static class Bound extends Base { }

    /** Two processes that bind each other: nothing else needs them (once the window unbinds). */
    public static class CycleA extends Base {
        @Override public void onCreate() { super.onCreate(); bindService(new Intent(this, CycleB.class), NONE, Context.BIND_AUTO_CREATE); }
    }

    public static class CycleB extends Base {
        @Override public void onCreate() { super.onCreate(); bindService(new Intent(this, CycleA.class), NONE, Context.BIND_AUTO_CREATE); }
    }
}
