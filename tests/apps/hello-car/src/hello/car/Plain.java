package hello.car;

import android.app.Activity;
import android.os.Bundle;
import android.widget.TextView;

/** Not distraction optimized: blocked while driving. */
public class Plain extends Activity {
    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        System.out.println("[car] PLAIN created");
        setContentView(new TextView(this));
    }
}
