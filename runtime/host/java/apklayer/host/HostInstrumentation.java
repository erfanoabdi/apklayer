package apklayer.host;

import android.app.Application;
import android.app.Instrumentation;
import android.content.ComponentName;
import android.content.Context;
import android.os.Bundle;
import java.io.FileWriter;
import java.io.IOException;
import java.io.PrintWriter;
import java.nio.file.Files;
import java.nio.file.Path;
import org.robolectric.RuntimeEnvironment;

/**
 * `adb shell am instrument -w <test package>/<runner>` (cli/adb_instrument.cpp): this process is the target app with the test package's classes in its loader
 * (Main.appLoader) and the runner started in place of the launcher activity, as Android's bindApplication does for an instrumentation. The runner's
 * sendStatus and finish (ShadowHostInstrumentation) are written the way Android's `am` prints them (-r: every key; otherwise the "stream" text) into the file
 * the CLI follows (-Dapklayer.instrumentout); finish ends it with outFile + ".done". -Dapklayer.instrument=<test package>/<runner>, ...args = key<TAB>value lines.
 */
final class HostInstrumentation {
    private static Instrumentation runner;
    private static PrintWriter out;
    private static boolean raw;
    private static String outPath;

    private HostInstrumentation() {}

    static boolean enabled() { return System.getProperty("apklayer.instrument") != null; }

    /** The instrumentation being run, as the package manager of the target would list it; null for any other component. */
    static android.content.pm.InstrumentationInfo info(ComponentName component) {
        String spec = System.getProperty("apklayer.instrument");
        if (spec == null || !spec.equals(component.getPackageName() + "/" + component.getClassName())) return null;
        android.content.pm.InstrumentationInfo info = new android.content.pm.InstrumentationInfo();
        info.name = component.getClassName();
        info.packageName = component.getPackageName();
        info.targetPackage = System.getProperty("apklayer.package");
        info.metaData = new Bundle();
        return info;
    }

    static boolean is(Instrumentation instrumentation) { return runner != null && runner == instrumentation; }

    /** Called where the launcher activity would start. */
    static void start(Application app) {
        active = true;
        String spec = System.getProperty("apklayer.instrument");
        String testPackage = spec.substring(0, spec.indexOf('/')), name = spec.substring(spec.indexOf('/') + 1);
        outPath = System.getProperty("apklayer.instrumentout");
        raw = Boolean.getBoolean("apklayer.instrumentraw");
        try {
            out = new PrintWriter(new FileWriter(outPath, true), true);
            Bundle args = new Bundle();
            String file = System.getProperty("apklayer.instrumentargs");
            if (file != null) for (String line : Files.readAllLines(Path.of(file))) {
                int tab = line.indexOf('\t');
                if (tab > 0) args.putString(line.substring(0, tab), line.substring(tab + 1));
            }
            Class<?> type = Class.forName(name, true, Thread.currentThread().getContextClassLoader());
            Instrumentation instrumentation = (Instrumentation) type.getDeclaredConstructor().newInstance();
            Object thread = RuntimeEnvironment.getActivityThread();
            java.lang.reflect.Method init = Instrumentation.class.getDeclaredMethod("init", android.app.ActivityThread.class, Context.class, Context.class, ComponentName.class,
                    android.app.IInstrumentationWatcher.class, android.app.IUiAutomationConnection.class);
            init.setAccessible(true);
            init.invoke(instrumentation, thread, app, app, new ComponentName(testPackage, name), null, null);
            runner = instrumentation;
            instrumentation.onCreate(args);
        } catch (Throwable failure) {
            Throwable cause = failure instanceof java.lang.reflect.InvocationTargetException && failure.getCause() != null ? failure.getCause() : failure;
            failure.printStackTrace(System.out);
            Bundle result = new Bundle();
            result.putString("shortMsg", "Process crashed.");
            result.putString("longMsg", String.valueOf(cause));
            finish(0, result);
        }
    }

    private static synchronized void write(String text) {
        if (out != null) { out.print(text); out.flush(); }
    }

    private static String entries(String prefix, Bundle bundle) {
        StringBuilder text = new StringBuilder();
        if (bundle != null) for (String key : new java.util.TreeSet<>(bundle.keySet())) text.append(prefix).append(key).append('=').append(bundle.get(key)).append('\n');
        return text.toString();
    }

    private static String stream(Bundle bundle) {
        String stream = bundle == null ? null : bundle.getString("stream");
        return stream == null ? "" : stream;
    }

    static volatile boolean active;  // the runner has not called finish: keep the app running without an activity

    static void status(int resultCode, Bundle results) {
        if (raw) write(entries("INSTRUMENTATION_STATUS: ", results) + "INSTRUMENTATION_STATUS_CODE: " + resultCode + "\n");
        else write(stream(results));
    }

    static void finish(int resultCode, Bundle results) {
        active = false;
        if (raw) write(entries("INSTRUMENTATION_RESULT: ", results) + "INSTRUMENTATION_CODE: " + resultCode + "\n");
        else write(stream(results));
        try { Files.writeString(Path.of(outPath + ".done"), resultCode + "\n"); } catch (IOException ignored) { }
    }
}
