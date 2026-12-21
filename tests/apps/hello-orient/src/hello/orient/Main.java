package hello.orient;

import android.app.Activity;
import android.content.pm.ActivityInfo;
import android.os.Bundle;
import android.widget.TextView;

/** A landscape-locked activity without configChanges: onCreate must run once, already in a landscape configuration (as Android starts it); after
 *  the app asks for portrait (a real change while it runs) it is recreated once, in a portrait configuration. */
public final class Main extends Activity {
    private static int creates;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        android.content.res.Configuration c = getResources().getConfiguration();
        System.out.println("[orient] onCreate #" + ++creates + " " + (c.orientation == 2 ? "landscape" : "portrait") + " " + c.screenWidthDp + "x" + c.screenHeightDp + "dp");
        setContentView(new TextView(this));
        if (creates == 1) new android.os.Handler(getMainLooper()).postDelayed(() -> setRequestedOrientation(ActivityInfo.SCREEN_ORIENTATION_PORTRAIT), 4000);
    }
}
