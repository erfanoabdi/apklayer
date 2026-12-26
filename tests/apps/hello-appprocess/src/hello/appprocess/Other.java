package hello.appprocess;

public class Other extends android.app.Service {
    @Override public void onCreate() { super.onCreate(); App.say("other"); }
    @Override public android.os.IBinder onBind(android.content.Intent intent) { return null; }
}
