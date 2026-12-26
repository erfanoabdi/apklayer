package hello.earlystorage;

import android.app.Application;
import android.content.Context;
import android.os.Environment;
import java.io.File;

/** The shared storage as an app sees it before its Application is attached, and keeps it. */
public class App extends Application {
    private static File early;
    private static String state;

    @Override protected void attachBaseContext(Context base) {
        early = Environment.getExternalStorageDirectory();
        state = Environment.getExternalStorageState() + "," + Environment.getExternalStorageState(new File(early, "games/x"));
        super.attachBaseContext(base);
    }

    static void report(Context context) {
        System.out.println("[earlystorage] same=" + early.equals(Environment.getExternalStorageDirectory()) + " early=" + state
                + " files=" + Environment.getExternalStorageState(context.getExternalFilesDir(null)) + " data=" + Environment.getExternalStorageState(context.getDataDir()));
    }
}
