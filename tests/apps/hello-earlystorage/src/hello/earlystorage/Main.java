package hello.earlystorage;

import android.app.Activity;
import android.os.Bundle;

public class Main extends Activity {
    @Override protected void onCreate(Bundle state) { super.onCreate(state); App.report(this); }
}
