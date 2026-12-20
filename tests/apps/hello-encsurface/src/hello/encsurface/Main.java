package hello.encsurface;

import android.app.Activity;
import android.graphics.Canvas;
import android.graphics.Color;
import android.hardware.display.DisplayManager;
import android.hardware.display.VirtualDisplay;
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.util.Log;
import android.view.Surface;

/** H.264 encoder with Surface input (Android Auto's path): configure with KEY_PREPEND_HEADER_TO_SYNC_FRAMES (the software encoder refuses it, as on a device: MediaCodec.CodecException,
 *  not a crash), configure again without, draw frames into the input surface (and a VirtualDisplay on it), count the encoded output. */
public class Main extends Activity {
    static final int W = 640, H = 360;

    @Override protected void onCreate(Bundle b) {
        super.onCreate(b);
        new Thread(() -> {
            try { run(); } catch (Throwable t) { Log.e("encsurface", "FAIL", t); System.out.println("[encsurface] FAIL " + t); }
            System.out.println("[encsurface] end");
        }).start();
    }

    static MediaFormat format(boolean prepend) {
        MediaFormat f = MediaFormat.createVideoFormat("video/avc", W, H);
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, 0x7f000789);  // COLOR_FormatSurface
        f.setInteger(MediaFormat.KEY_BIT_RATE, 1_000_000);
        f.setInteger(MediaFormat.KEY_FRAME_RATE, 30);
        f.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2);
        if (prepend) f.setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1);
        return f;
    }

    void run() throws Exception {
        MediaCodec c = MediaCodec.createEncoderByType("video/avc");
        System.out.println("[encsurface] encoder " + c.getName());
        try {
            c.configure(format(true), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
            System.out.println("[encsurface] configure with prepend: accepted");
        } catch (MediaCodec.CodecException | IllegalArgumentException e) {
            System.out.println("[encsurface] configure with prepend: refused (" + e.getClass().getSimpleName() + ") as on a device");
            c.reset();
            c.configure(format(false), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE);
        }
        Surface in = c.createInputSurface();
        c.start();
        System.out.println("[encsurface] started");
        VirtualDisplay vd = null;
        int frames = 0, keys = 0, configs = 0, bytes = 0;
        MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
        for (int i = 0; i < 90; i++) {
            Canvas cv = in.lockCanvas(null);
            cv.drawColor(Color.rgb(i * 2 % 256, 80, 255 - i * 2 % 256));
            in.unlockCanvasAndPost(cv);
            for (;;) {
                int ix = c.dequeueOutputBuffer(info, i == 89 ? 2_000_000 : 20_000);
                if (ix < 0) break;
                if ((info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0) configs++;
                else { frames++; bytes += info.size; if ((info.flags & MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0) keys++; }
                c.releaseOutputBuffer(ix, false);
            }
        }
        System.out.println("[encsurface] " + (frames > 0 ? "PASS" : "FAIL") + " canvas frames=" + frames + " key=" + keys + " config=" + configs + " bytes=" + bytes);
        // the same input surface as a VirtualDisplay's: what AARE does for the car screen
        int before = frames;
        DisplayManager dm = (DisplayManager) getSystemService(DISPLAY_SERVICE);
        vd = dm.createVirtualDisplay("encsurface", W, H, 160, in, 0);
        System.out.println("[encsurface] virtual display " + (vd != null));
        for (int i = 0; i < 20; i++) {
            int ix = c.dequeueOutputBuffer(info, 100_000);
            if (ix >= 0) { frames++; c.releaseOutputBuffer(ix, false); }
        }
        System.out.println("[encsurface] " + (frames > before ? "PASS" : "INFO none") + " virtual-display frames=" + (frames - before));
        if (vd != null) vd.release();
        c.stop(); c.release();
    }
}
