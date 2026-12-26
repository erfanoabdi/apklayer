package hello.appprocess;

/** Stopped right after its start: created, given its start and destroyed, in that order. */
public class Brief extends android.app.Service {
    private String calls = "";
    @Override public void onCreate() { super.onCreate(); calls += "create"; }
    @Override public int onStartCommand(android.content.Intent intent, int flags, int id) { calls += ",start"; return START_NOT_STICKY; }
    @Override public void onDestroy() { super.onDestroy(); System.out.println("[appprocess] brief " + calls + ",destroy"); }
    @Override public android.os.IBinder onBind(android.content.Intent intent) { return null; }
}
