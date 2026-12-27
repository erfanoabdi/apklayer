package hello.appprocess;

public class Bound extends android.app.Service {
    static class Local extends android.os.Binder {}
    @Override public void onCreate() { super.onCreate(); App.say("bound"); }
    @Override public android.os.IBinder onBind(android.content.Intent intent) { return new Local(); }
}
