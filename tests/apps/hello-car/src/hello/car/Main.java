package hello.car;

import android.app.Activity;
import android.app.UiModeManager;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.res.Configuration;
import android.os.Bundle;
import android.widget.Button;
import android.widget.LinearLayout;

/** Car mode (docs/CAR.md): logs the uiMode type, UiModeManager's mode type, the density, the enter/exit and driving broadcasts, and starts a plain and a distraction-optimized activity (other processes: the hub starts them) on its buttons. */
public class Main extends Activity {
    private void log(String s) { System.out.println("[car] " + s); }

    private static String prop(String key) {
        try { return (String) Class.forName("android.os.SystemProperties").getMethod("get", String.class, String.class).invoke(null, key, "0"); }
        catch (ReflectiveOperationException e) { return "err"; }
    }

    private void state(String why) {
        Configuration c = getResources().getConfiguration();
        UiModeManager m = getSystemService(UiModeManager.class);
        log(why + " uiType=" + (c.uiMode & Configuration.UI_MODE_TYPE_MASK) + " modeType=" + m.getCurrentModeType() + " dpi=" + c.densityDpi
                + " driving=" + prop("sys.apklayer.driving") + " car=" + prop("sys.apklayer.car"));
    }

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        for (String name : new String[] {"Plain", "Safe"}) {
            Button button = new Button(this);
            button.setText("start-" + name);
            button.setOnClickListener(v -> startActivity(new Intent().setClassName(getPackageName(), "hello.car." + name)));
            l.addView(button);
        }
        setContentView(l);
        BroadcastReceiver r = new BroadcastReceiver() {
            @Override public void onReceive(Context c, Intent i) { log("broadcast " + i.getAction() + (i.hasExtra("driving") ? " driving=" + i.getBooleanExtra("driving", false) : "")); state("after-broadcast"); }
        };
        IntentFilter f = new IntentFilter();
        f.addAction(UiModeManager.ACTION_ENTER_CAR_MODE);
        f.addAction(UiModeManager.ACTION_EXIT_CAR_MODE);
        f.addAction("apklayer.intent.action.DRIVING_STATE_CHANGED");
        registerReceiver(r, f, Context.RECEIVER_EXPORTED);
        state("created");
    }

    @Override public void onConfigurationChanged(Configuration c) { super.onConfigurationChanged(c); state("configuration"); }
}
