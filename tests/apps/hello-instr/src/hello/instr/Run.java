package hello.instr;

import android.app.Activity;
import android.app.Instrumentation;
import android.os.Bundle;

/** An instrumentation as the test runners are: onCreate starts a thread, onStart reports each "test" with sendStatus (what AndroidJUnitRunner sends: 1 started, 0 ok, -2 failed) and ends with finish. Run in hello.input's process (am instrument -w -r hello.instr/.Run). */
public final class Run extends Instrumentation {
    private Bundle args;

    @Override public void onCreate(Bundle arguments) {
        args = arguments;
        super.onCreate(arguments);
        start();
    }

    private void report(int code, String test, String stream) {
        Bundle b = new Bundle();
        b.putString("id", "Run");
        b.putString("class", "hello.instr.Run");
        b.putString("test", test);
        b.putString("numtests", "2");
        if (stream != null) b.putString("stream", stream);
        sendStatus(code, b);
    }

    @Override public void onStart() {
        String target = getTargetContext().getPackageName();
        report(1, "targetPackage", "\nhello.instr.Run:");
        report(target.equals("hello.input") ? 0 : -2, "targetPackage", ".");
        String arg = args == null ? null : args.getString("who");  // -e who <value>
        report(1, "argument", null);
        report("apklayer".equals(arg) ? 0 : -2, "argument", ".");
        Bundle result = new Bundle();
        result.putString("stream", "\nOK (2 tests)\n");
        finish(Activity.RESULT_OK, result);
    }
}
