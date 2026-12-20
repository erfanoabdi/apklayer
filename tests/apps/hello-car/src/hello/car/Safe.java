package hello.car;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;

/** Declares distractionOptimized: starts while driving. */
public class Safe extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        System.out.println("[car] SAFE created");
        setContentView(new TextView(this));
    }
}
