package hello.density;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        startService(new Intent(this, Background.class));
    }

    @Override public void onWindowFocusChanged(boolean focused) { App.report("window", this); }
}
