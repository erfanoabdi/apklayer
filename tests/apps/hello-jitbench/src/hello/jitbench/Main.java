package hello.jitbench;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Steady-state speed of the app's JVM (JIT tiers): for -Dhello.benchms (default 90000) a worker thread runs app-style Java (strings, maps,
 * boxing, sorting, lambdas, double math) and the main thread builds, measures and lays out a 40-view tree (framework code) back to back.
 * Every 5 s: "[bench] t=<s> compute <batches> ui <trees>" (work done in that window); "[bench] END" at the end. -Dhello.mode=compute|ui|both.
 */
public final class Main extends Activity {
    private static volatile long computeDone, uiDone;
    private static volatile boolean stop;
    private static long sink;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        String mode = System.getProperty("hello.mode", "both");
        long ms = Long.getLong("hello.benchms", 90000);
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        setContentView(root);
        if (!mode.equals("ui")) new Thread(() -> { while (!stop) { sink += computeBatch(); computeDone++; } }, "bench-compute").start();
        Handler h = new Handler(Looper.getMainLooper());
        if (!mode.equals("compute")) h.post(new Runnable() {
            int n;
            @Override public void run() {
                if (stop) return;
                sink += uiBatch(n++);
                uiDone++;
                h.post(this);
            }
        });
        new Thread(() -> {
            long start = System.nanoTime(), c0 = 0, u0 = 0;
            for (int w = 5; w * 1000L <= ms; w += 5) {
                long until = start + w * 1_000_000_000L;
                while (System.nanoTime() < until) { try { Thread.sleep(Math.max(1, (until - System.nanoTime()) / 1_000_000)); } catch (InterruptedException e) { return; } }
                long c = computeDone, u = uiDone;
                System.out.println("[bench] t=" + w + " compute " + (c - c0) + " ui " + (u - u0));
                c0 = c; u0 = u;
            }
            stop = true;
            System.out.println("[bench] END " + (sink & 1));
            System.out.flush();
        }, "bench-report").start();
    }

    /** One batch of app-style work: parse and build records, count words in maps, sort boxed values, a little float math. */
    static long computeBatch() {
        long acc = 0;
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 200; i++) sb.append("item").append(i).append(',').append(i * 31 % 97).append(';');
        String[] recs = sb.toString().split(";");
        Map<String, Integer> counts = new HashMap<>();
        List<Integer> values = new ArrayList<>();
        for (String r : recs) {
            String[] kv = r.split(",");
            int v = Integer.parseInt(kv[1]);
            counts.merge(kv[0].substring(0, 5), v, Integer::sum);
            values.add(v);
        }
        Collections.sort(values, (x, y) -> Integer.compare(y, x));
        for (int v : values) acc += v;
        for (Map.Entry<String, Integer> e : counts.entrySet()) acc += e.getKey().hashCode() ^ e.getValue();
        double x = 0.5, vx = 0.1;
        for (int i = 0; i < 2000; i++) { vx += -x * 0.01; x += vx * 0.01; }
        return acc + (long) (x * 1000);
    }

    /** One view tree: 40 TextViews in a vertical LinearLayout, measured and laid out at 720 px wide. */
    long uiBatch(int n) {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        for (int i = 0; i < 40; i++) {
            TextView t = new TextView(this);
            t.setText("Row " + (n + i) + " of the bench");
            t.setPadding(8, 4, 8, 4);
            l.addView(t, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        }
        l.measure(View.MeasureSpec.makeMeasureSpec(720, View.MeasureSpec.EXACTLY), View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
        l.layout(0, 0, 720, l.getMeasuredHeight());
        return l.getMeasuredHeight();
    }
}
