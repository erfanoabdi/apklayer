package hello.density;

import android.app.Application;
import android.content.Context;
import android.content.res.Configuration;

/** The density each process has before its window: in attachBaseContext, in a configuration copied there (as an app that sets its locale does) and in onCreate. */
public class App extends Application {
    private static int attach;
    private static Context copied;

    @Override protected void attachBaseContext(Context base) {
        attach = base.getResources().getDisplayMetrics().densityDpi;
        copied = base.createConfigurationContext(new Configuration(base.getResources().getConfiguration()));
        super.attachBaseContext(base);
    }

    @Override public void onCreate() {
        super.onCreate();
        report("onCreate", this);
    }

    static void report(String where, Context context) {
        System.out.println("[density] " + (getProcessName().endsWith(":bg") ? "bg" : "main") + " " + where + " attach=" + attach
                + " copied=" + copied.getResources().getDisplayMetrics().densityDpi + " now=" + context.getResources().getDisplayMetrics().densityDpi);
    }
}
