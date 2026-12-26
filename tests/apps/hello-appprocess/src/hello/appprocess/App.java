package hello.appprocess;

/** Each process of the app says so once. */
public class App extends android.app.Application {
    static void say(String what) { System.out.println("[appprocess] " + what + " pid=" + android.os.Process.myPid()); }
    @Override public void onCreate() { super.onCreate(); say("app"); }
}
