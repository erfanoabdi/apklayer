package hello.vdisplay;

import android.app.Activity;
import android.app.Presentation;
import android.content.Context;
import android.graphics.Color;
import android.graphics.PixelFormat;
import android.hardware.HardwareBuffer;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.Image;
import android.media.ImageReader;
import android.os.Bundle;
import android.util.Log;
import android.view.View;
import android.view.Window;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.nio.ByteBuffer;

/** A VirtualDisplay over an ImageReader's Surface with a Presentation (a coloured view) on it: the frames the reader gets are the Presentation's
 *  (docs/ANDROID-AUTO.md "virtual display"). Prints [vdisplay] lines; PASS when the colour read back is the view's, then again after it turns green. */
public class Main extends Activity {
    static final int W = 480, H = 270;
    private View panel;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        new Thread(() -> {
            try { run(); } catch (Throwable t) { Log.e("vdisplay", "FAIL", t); System.out.println("[vdisplay] FAIL " + t); }
            System.out.println("[vdisplay] end");
        }).start();
    }

    void run() throws Exception {
        ImageReader reader = ImageReader.newInstance(W, H, PixelFormat.RGBA_8888, 3, HardwareBuffer.USAGE_GPU_COLOR_OUTPUT | HardwareBuffer.USAGE_CPU_READ_OFTEN);
        DisplayManager dm = (DisplayManager) getSystemService(DISPLAY_SERVICE);
        VirtualDisplay vd = dm.createVirtualDisplay("vdtest", W, H, 160, reader.getSurface(),
            DisplayManager.VIRTUAL_DISPLAY_FLAG_PRESENTATION | DisplayManager.VIRTUAL_DISPLAY_FLAG_OWN_CONTENT_ONLY);
        System.out.println("[vdisplay] display " + vd.getDisplay().getDisplayId() + " " + vd.getDisplay().getWidth() + "x" + vd.getDisplay().getHeight());
        android.util.DisplayMetrics m = new android.util.DisplayMetrics();
        vd.getDisplay().getRealMetrics(m);
        Context dc = createDisplayContext(vd.getDisplay());
        System.out.println("[vdisplay] display metrics " + m.densityDpi + " " + m.widthPixels + "x" + m.heightPixels + ", display context " + dc.getResources().getDisplayMetrics().densityDpi
            + " " + dc.getResources().getConfiguration().screenWidthDp + "dp");
        runOnUiThread(() -> {
            Presentation p = new Presentation(this, vd.getDisplay());
            FrameLayout root = new FrameLayout(p.getContext());
            panel = new View(p.getContext());
            panel.setBackgroundColor(Color.rgb(0x20, 0x60, 0xE0));
            root.addView(panel);
            TextView t = new TextView(p.getContext());
            t.setText("car screen");
            root.addView(t);
            p.setContentView(root);
            p.show();
            int dpi = p.getContext().getResources().getDisplayMetrics().densityDpi;  // the display's own (160), not the phone's: else a car screen drawn 2.5x
            System.out.println("[vdisplay] " + (dpi == 160 ? "PASS" : "FAIL") + " Presentation density " + dpi + " (the app's " + getResources().getDisplayMetrics().densityDpi + ")");
            System.out.println("[vdisplay] presentation shown on display " + p.getDisplay().getDisplayId() + ", its context's " + p.getContext().getDisplay().getDisplayId() + ", window manager " + p.getContext().getSystemService(Context.WINDOW_SERVICE));
        });
        System.out.println("[vdisplay] " + (check(reader, 0x20, 0x60, 0xE0) ? "PASS" : "FAIL") + " blue Presentation frame read back");
        runOnUiThread(() -> panel.setBackgroundColor(Color.rgb(0x10, 0xC0, 0x30)));
        System.out.println("[vdisplay] " + (check(reader, 0x10, 0xC0, 0x30) ? "PASS" : "FAIL") + " green Presentation frame read back");
        vd.release();
        reader.close();
    }

    /** Waits up to 15 s for a frame whose pixels (a row near the top: the text is lower) are the colour. */
    static boolean check(ImageReader reader, int r, int g, int bl) throws Exception {
        long end = System.currentTimeMillis() + 15000;
        int frames = 0;
        while (System.currentTimeMillis() < end) {
            Image img = reader.acquireLatestImage();
            if (img == null) { Thread.sleep(50); continue; }
            frames++;
            Image.Plane plane = img.getPlanes()[0];
            ByteBuffer buf = plane.getBuffer();
            int stride = plane.getRowStride(), good = 0, total = 0;
            for (int y = 8; y < 40; y += 4) for (int x = 8; x < img.getWidth() - 8; x += 8) {
                int o = y * stride + x * 4;
                total++;
                if (Math.abs((buf.get(o) & 255) - r) < 12 && Math.abs((buf.get(o + 1) & 255) - g) < 12 && Math.abs((buf.get(o + 2) & 255) - bl) < 12) good++;
            }
            int o = 20 * stride + 20 * 4;
            System.out.println("[vdisplay] frame " + frames + " " + img.getWidth() + "x" + img.getHeight() + " pixel(20,20)=" + (buf.get(o) & 255) + "," + (buf.get(o + 1) & 255) + "," + (buf.get(o + 2) & 255) + " match " + good + "/" + total);
            img.close();
            if (good * 10 >= total * 9) return true;
        }
        return false;
    }
}
