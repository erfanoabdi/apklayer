package hello.redraw;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.os.Bundle;
import android.os.SystemClock;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import java.util.Arrays;

/** Times Surface.lockCanvas(dirty) on a SurfaceView for full-window and partial (band) redraws: "redraw: <pattern> lock p50/p90/max ms, frame p50 ms". */
public final class Main extends Activity implements SurfaceHolder.Callback2 {
    private static final int FRAMES = Integer.getInteger("hello.redraw.frames", 40);
    private boolean started;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        // hello.redraw.surface: "window" (the activity window's own surface, takeSurface), "565" (a SurfaceView's default RGB_565),
        // "8888" (a SurfaceView set to RGBA_8888), "opaque" (a SurfaceView set to OPAQUE)
        String surface = System.getProperty("hello.redraw.surface", "565");
        if (surface.equals("views")) { views(); return; }
        if (surface.equals("window")) { getWindow().takeSurface(this); return; }
        SurfaceView view = new SurfaceView(this);
        view.getHolder().addCallback(this);
        if (surface.equals("8888")) view.getHolder().setFormat(PixelFormat.RGBA_8888);
        if (surface.equals("opaque")) view.getHolder().setFormat(PixelFormat.OPAQUE);
        setContentView(view);
    }

    @Override public void surfaceCreated(SurfaceHolder holder) {
        if (started) return;
        started = true;
        new Thread(() -> run(holder), "redraw").start();
    }

    private void run(SurfaceHolder holder) {
        String only = System.getProperty("hello.redraw.only", "");
        String[] patterns = {"full", "fullrect", "half", "band-moving", "band-fixed", "band-fixed-paced", "full-paced"};
        for (String p : patterns) if (only.isEmpty() || only.contains(p)) pattern(holder, p);
        System.out.println("redraw: done");
        runOnUiThread(this::finish);
    }

    private void pattern(SurfaceHolder holder, String name) {
        Rect frame = holder.getSurfaceFrame();
        int w = frame.width(), h = frame.height(), band = Math.max(1, h / 8);
        Paint paint = new Paint();
        System.out.println("redraw: start " + name);
        double[] lock = new double[FRAMES], total = new double[FRAMES];
        for (int i = 0; i < FRAMES; i++) {
            Rect dirty = null;
            switch (name) {
                case "fullrect": case "full-paced": dirty = new Rect(0, 0, w, h); break;
                case "half": dirty = new Rect(0, 0, w / 2, h); break;
                case "band-moving": { int top = (i * band) % (h - band); dirty = new Rect(0, top, w, top + band); break; }
                case "band-fixed": case "band-fixed-paced": dirty = new Rect(0, 0, w, band); break;
                default: break;
            }
            long t0 = System.nanoTime();
            Canvas c = dirty == null ? holder.lockCanvas() : holder.lockCanvas(dirty);
            long t1 = System.nanoTime();
            if (c == null) { System.out.println("redraw: " + name + " lockCanvas null"); return; }
            paint.setColor(0xff000000 | (i * 0x0a1f33));
            c.drawRect(dirty == null ? new Rect(0, 0, w, h) : dirty, paint);
            holder.unlockCanvasAndPost(c);
            long t2 = System.nanoTime();
            lock[i] = (t1 - t0) / 1e6; total[i] = (t2 - t0) / 1e6;
            if (name.endsWith("-paced")) SystemClock.sleep(16);
        }
        double[] l = lock.clone(); Arrays.sort(l); double[] t = total.clone(); Arrays.sort(t);
        System.out.println(String.format("redraw: %s %dx%d lock p50 %.1f p90 %.1f max %.1f ms, lock+draw+post p50 %.1f ms, first 6 locks %s",
                name, w, h, l[FRAMES / 2], l[FRAMES * 9 / 10], l[FRAMES - 1], t[FRAMES / 2], Arrays.toString(Arrays.copyOf(lock, 6))));
    }

    /** "views": the window drawn by the view system in software (ViewRootImpl.drawSoftware locks the invalidated rect), with an indeterminate
     *  ProgressBar, a focused EditText (blinking cursor) and a small view invalidating only itself every frame, which logs its frame intervals;
     *  hello.redraw.hw=true: the same with HWUI. */
    private void views() {
        if (Boolean.getBoolean("hello.redraw.hw"))
            getWindow().setFlags(android.view.WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED, android.view.WindowManager.LayoutParams.FLAG_HARDWARE_ACCELERATED);
        android.widget.LinearLayout root = new android.widget.LinearLayout(this);
        root.setOrientation(android.widget.LinearLayout.VERTICAL);
        root.setBackgroundColor(0xfff0f0f0);
        android.widget.TextView text = new android.widget.TextView(this);
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < 40; i++) sb.append("Line ").append(i).append(": some static text that is not redrawn.\n");
        text.setText(sb);
        android.widget.EditText edit = new android.widget.EditText(this);
        edit.setText("cursor here");
        final android.widget.ProgressBar bar = new android.widget.ProgressBar(this);
        root.addView(bar);
        bar.postDelayed(() -> { android.graphics.drawable.Drawable d = bar.getIndeterminateDrawable();
            System.out.println("redraw: progressbar drawable " + d.getClass().getName() + " running="
                + (d instanceof android.graphics.drawable.Animatable && ((android.graphics.drawable.Animatable) d).isRunning()) + " attached=" + bar.isAttachedToWindow()
                + " shown=" + bar.isShown() + " " + bar.getWidth() + "x" + bar.getHeight()); }, 1500);
        root.addView(edit);
        root.addView(new Ticker(this), new android.widget.LinearLayout.LayoutParams(200, 40));
        root.addView(text);
        setContentView(root);
        edit.requestFocus();
    }

    /** Redraws only itself every frame; after 2 s logs 3 s of frame intervals. */
    private final class Ticker extends android.view.View {
        private final Paint paint = new Paint();
        private final java.util.ArrayList<Double> intervals = new java.util.ArrayList<>();
        private long start, last;
        private boolean done;
        Ticker(android.content.Context c) { super(c); }
        @Override protected void onDraw(Canvas c) {
            long now = System.nanoTime();
            if (start == 0) start = now;
            if (now - start > 2_000_000_000L && last != 0) intervals.add((now - last) / 1e6);
            last = now;
            paint.setColor(0xff000000 | (int) (now / 1_000_000 * 0x10307));
            c.drawRect(0, 0, getWidth(), getHeight(), paint);
            if (now - start < 5_000_000_000L) { postInvalidateOnAnimation(); return; }
            if (done) return;
            done = true;
            double[] v = new double[intervals.size()];
            for (int i = 0; i < v.length; i++) v[i] = intervals.get(i);
            Arrays.sort(v);
            System.out.println(String.format("redraw: views hw=%s %d frames in 3 s, interval p50 %.1f p90 %.1f max %.1f ms",
                    isHardwareAccelerated(), v.length, v[v.length / 2], v[v.length * 9 / 10], v[v.length - 1]));
            System.out.println("redraw: done");
            postDelayed(Main.this::finish, 300);
        }
    }

    @Override public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {}
    @Override public void surfaceDestroyed(SurfaceHolder holder) {}
    @Override public void surfaceRedrawNeeded(SurfaceHolder holder) {}
}
