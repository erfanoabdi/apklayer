package hello.nsc;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;

public class Main extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        App.report("activity", this);
        startService(new Intent(this, Background.class));
    }
}
