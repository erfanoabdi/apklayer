package hello.appprocess;

public class Started extends android.app.Service {
    static boolean created;
    @Override public void onCreate() { created = true; super.onCreate(); App.say("started"); }
    @Override public android.os.IBinder onBind(android.content.Intent intent) { return null; }
}
