package hello.resize;

import android.app.Activity;
import android.content.res.Configuration;
import android.os.Bundle;
import android.widget.TextView;

public class Handled extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(new TextView(this));
        System.out.println("[resize] Handled onCreate " + Main.size(this));
    }
    @Override public void onConfigurationChanged(Configuration c) { super.onConfigurationChanged(c); System.out.println("[resize] Handled onConfigurationChanged " + Main.size(this)); }
}
