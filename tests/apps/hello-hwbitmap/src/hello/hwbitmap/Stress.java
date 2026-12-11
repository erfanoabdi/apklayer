package hello.hwbitmap;

import android.app.Activity;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.view.Choreographer;
import android.view.View;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/** Hardware-bitmap uploads while the window animates (the cost of sharing one GPU queue between HWUI's RenderThread and its upload thread):
 *  a full-window view redrawn every frame, 2 s idle as the baseline, then a worker uploads 60 bitmaps of 1907x1207 (Bitmap.copy HARDWARE),
 *  one every 50 ms. Prints the uploads' latency and the frame intervals of both phases (Choreographer), animates 6 s more, then "[hwstress] DONE". */
public class Stress extends Activity {
    static final int UPLOADS = 60, W = 1907, H = 1207;
    final List<Long> frames = new ArrayList<>();  // frame times (ns), guarded by itself
    volatile long uploadStart, uploadEnd;
    Bitmap shown;  // the last uploaded bitmap, drawn by the view

    class Spinner extends View {
        final Paint paint = new Paint();
        int n;
        Spinner(Context c) { super(c); }
        @Override protected void onDraw(Canvas canvas) {
            n++;
            int w = getWidth(), h = getHeight();
            canvas.drawColor(0xff202020);
            Bitmap b = shown;
            if (b != null) canvas.drawBitmap(b, null, new android.graphics.Rect(0, 0, w, h), null);
            for (int i = 0; i < 40; i++) {
                paint.setColor(0xff000000 | (i * 6151 + n * 977) & 0xffffff);
                float x = (float) ((Math.sin(n * 0.05 + i) * 0.5 + 0.5) * w), y = (float) ((Math.cos(n * 0.07 + i * 1.3) * 0.5 + 0.5) * h);
                canvas.drawCircle(x, y, 30 + i, paint);
            }
            invalidate();
        }
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        setContentView(new Spinner(this));
        Choreographer.getInstance().postFrameCallback(new Choreographer.FrameCallback() {
            @Override public void doFrame(long t) {
                synchronized (frames) { frames.add(t); }
                Choreographer.getInstance().postFrameCallback(this);
            }
        });
        new Thread(this::run, "hwstress").start();
    }

    void run() {
        try {
            Thread.sleep(3000);  // start-up out of the way, then the idle baseline
            long idleStart = System.nanoTime();
            Thread.sleep(2000);
            long idleEnd = System.nanoTime();
            Bitmap sw = Bitmap.createBitmap(W, H, Bitmap.Config.ARGB_8888);
            Canvas c = new Canvas(sw);
            Paint p = new Paint();
            double[] ms = new double[UPLOADS];
            uploadStart = System.nanoTime();
            for (int i = 0; i < UPLOADS; i++) {
                p.setColor(0xff000000 | (i * 40503) & 0xffffff);
                c.drawRect(0, 0, W, H / 2, p);  // new content every time
                long t0 = System.nanoTime();
                Bitmap hw = sw.copy(Bitmap.Config.HARDWARE, false);
                ms[i] = (System.nanoTime() - t0) / 1e6;
                if (hw == null) { System.out.println("[hwstress] FAIL copy " + i + " returned null"); return; }
                shown = hw;
                Thread.sleep(50);
            }
            uploadEnd = System.nanoTime();
            Arrays.sort(ms);
            System.out.printf("[hwstress] uploads %d of %dx%d: p50 %.2f ms, p90 %.2f ms, max %.2f ms%n", UPLOADS, W, H, ms[UPLOADS / 2], ms[UPLOADS * 9 / 10], ms[UPLOADS - 1]);
            phase("idle", idleStart, idleEnd);
            phase("uploading", uploadStart, uploadEnd);
            Thread.sleep(6000);  // still animating: the HAL's 5 s shared-queue statistics (APKLAYER_VULKAN_SHARED_QUEUE_STATS) then cover the uploads
            System.out.println("[hwstress] DONE");
        } catch (InterruptedException e) {
            System.out.println("[hwstress] FAIL interrupted");
        }
    }

    void phase(String name, long from, long to) {
        List<Long> in = new ArrayList<>();
        synchronized (frames) { for (long t : frames) if (t >= from && t <= to) in.add(t); }
        if (in.size() < 3) { System.out.println("[hwstress] " + name + ": " + in.size() + " frames"); return; }
        double[] d = new double[in.size() - 1];
        int over = 0;
        for (int i = 1; i < in.size(); i++) { d[i - 1] = (in.get(i) - in.get(i - 1)) / 1e6; if (d[i - 1] > 25) over++; }
        Arrays.sort(d);
        double secs = (to - from) / 1e9;
        System.out.printf("[hwstress] %s: %.1f fps, frame interval p50 %.2f ms, p95 %.2f ms, max %.2f ms, %d over 25 ms%n", name, in.size() / secs,
                          d[d.length / 2], d[d.length * 95 / 100], d[d.length - 1], over);
    }
}
