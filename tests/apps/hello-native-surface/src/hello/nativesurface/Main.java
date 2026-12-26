package hello.nativesurface;

import android.app.Activity;
import hello.nativecodec.AvcCheck;
import android.media.MediaCodec;
import android.media.MediaFormat;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.io.InputStream;
import java.nio.ByteBuffer;

/** Real MediaCodec output Surface, BufferQueue and SurfaceFlinger child layer. */
public class Main extends Activity implements SurfaceHolder.Callback {
    private TextView status;
    private boolean started;
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout layout = new LinearLayout(this);
        layout.setOrientation(LinearLayout.VERTICAL);
        status = new TextView(this);
        status.setText("Waiting for real SurfaceView…");
        layout.addView(status, new LinearLayout.LayoutParams(-1, 70));
        SurfaceView video = new SurfaceView(this);
        video.getHolder().addCallback(this);
        layout.addView(video, new LinearLayout.LayoutParams(-1, -1));
        setContentView(layout);
    }
    public void surfaceCreated(SurfaceHolder holder) {
        System.out.println("[hello-native-surface] created valid=" + holder.getSurface().isValid());
    }
    public void surfaceChanged(SurfaceHolder holder, int format, int width, int height) {
        System.out.println("[hello-native-surface] changed " + width + "x" + height);
        if (started) return;
        started = true;
        new Thread(() -> decode(holder), "surface-codec-check").start();
    }
    public void surfaceDestroyed(SurfaceHolder holder) {
        System.out.println("[hello-native-surface] destroyed");
    }
    private static long le(byte[] b, int start, int count) {
        long value = 0;
        for (int i = 0; i < count; i++) value |= (long)(b[start + i] & 255) << (8 * i);
        return value;
    }
    private static void require(boolean yes, String message) {
        if (!yes) throw new AssertionError(message);
    }
    private void decode(SurfaceHolder holder) {
        try {
            TextureCheck.run(this, "VP9", TextureCheck.red(), (surface, frameCheck) -> decodeStream(surface, "red-vp9.ivf",
                    -1, "c2.apklayer.vp9.decoder", frameCheck));
            // 1280x720, eight colours, once as BT.709 and once as BT.601
            TextureCheck.run(this, "720p BT.709", TextureCheck.grid(true), (surface, frameCheck) -> decodeStream(surface, "grid-vp9.ivf",
                    -1, "c2.apklayer.vp9.decoder", frameCheck, MediaFormat.COLOR_STANDARD_BT709));
            TextureCheck.run(this, "720p BT.601", TextureCheck.grid(false), (surface, frameCheck) -> decodeStream(surface, "grid-vp9.ivf",
                    -1, "c2.apklayer.vp9.decoder", frameCheck, MediaFormat.COLOR_STANDARD_BT601_PAL));
            decodeStream(holder.getSurface(), "red-vp8.ivf", -1, null, null);
            decodeStream(holder.getSurface(), "red-vp9.ivf", -1, null, null);
            decodeStream(holder.getSurface(), "red-vp9-multi.ivf", 2, null, null);
            liveCodec = AvcCheck.run(this, holder.getSurface());
            System.out.println("[hello-native-surface] DECODE PASS");
        } catch (Throwable error) {
            System.out.println("[hello-native-surface] FAIL " + error);
            error.printStackTrace();
        }
    }
    /** Decodes an IVF stream into the surface and renders each picture before checking EOS. */
    private void decodeStream(Surface surface, String asset, int duplicatedIndex, String decoder,
            TextureCheck.FrameCheck frameCheck) throws Exception {
        decodeStream(surface, asset, duplicatedIndex, decoder, frameCheck, 0);
    }
    /** standard: a MediaFormat.COLOR_STANDARD_* the stream is declared as (limited range), 0: not declared. */
    private void decodeStream(Surface surface, String asset, int duplicatedIndex, String decoder,
            TextureCheck.FrameCheck frameCheck, int standard) throws Exception {
        MediaCodec codec = null;
        try (InputStream input = getAssets().open(asset)) {
            byte[] header = input.readNBytes(32);
            int count = (int)le(header, 24, 4);
            String kind = header[10] == '9' ? "vp9" : "vp8";
            String mime = "video/x-vnd.on2." + kind;
            codec = decoder == null ? MediaCodec.createDecoderByType(mime) : MediaCodec.createByCodecName(decoder);
            System.out.println("[hello-native-surface] codec=" + codec.getName());
            codec.setOnFrameRenderedListener((c, pts, time) -> {
                System.out.println("[hello-native-surface] rendered pts=" + pts + " codec=" + kind);
                status.setText("PASS: native " + kind + " → SurfaceView");
            }, new Handler(Looper.getMainLooper()));
            MediaFormat format = MediaFormat.createVideoFormat(mime, (int)le(header, 12, 2), (int)le(header, 14, 2));
            if (standard != 0) {
                format.setInteger(MediaFormat.KEY_COLOR_STANDARD, standard);
                format.setInteger(MediaFormat.KEY_COLOR_RANGE, MediaFormat.COLOR_RANGE_LIMITED);
                format.setInteger(MediaFormat.KEY_COLOR_TRANSFER, MediaFormat.COLOR_TRANSFER_SDR_VIDEO);
            }
            codec.configure(format, surface, null, 0);
            codec.start();
            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            boolean eos = false;
            for (int frame = 0; frame < count; frame++) {
                byte[] packet = input.readNBytes(12);
                int size = (int)le(packet, 0, 4);
                byte[] data = input.readNBytes(size);
                require(data.length == size, "packet");
                long pts = le(packet, 4, 8) * le(header, 20, 4) * 1000000 / le(header, 16, 4);
                int index = codec.dequeueInputBuffer(2000000);
                require(index >= 0, "input " + index);
                ByteBuffer buffer = codec.getInputBuffer(index);
                require(buffer != null, "input buffer");
                buffer.put(data);
                codec.queueInputBuffer(index, 0, size, pts,
                        frame + 1 == count ? MediaCodec.BUFFER_FLAG_END_OF_STREAM : 0);
                int pictures = frame == duplicatedIndex ? 2 : 1;
                for (int part = 0; part < pictures; part++) {
                    int output = -1;
                    for (int event = 0; event < 4; event++) {
                        output = codec.dequeueOutputBuffer(info, 2000000);
                        if (output >= 0) break;
                        require(output == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED || output == MediaCodec.INFO_OUTPUT_BUFFERS_CHANGED,
                                "output " + output);
                    }
                    require(output >= 0 && info.presentationTimeUs == pts, "output PTS");
                    eos |= (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                    codec.releaseOutputBuffer(output, true);
                    if (frameCheck != null) frameCheck.await(pts);
                    System.out.println("[hello-native-surface] queued frame=" + frame + " pts=" + pts);
                }
            }
            for (int event = 0; !eos && event < 4; event++) {
                int output = codec.dequeueOutputBuffer(info, 2000000);
                require(output >= 0 && info.size == 0, "EOS buffer");
                eos = (info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0;
                codec.releaseOutputBuffer(output, false);
            }
            require(eos, "EOS");
            codec.stop();
        } finally {
            if (codec != null) codec.release();
        }
    }
    private volatile MediaCodec liveCodec;
    @Override protected void onDestroy() {
        MediaCodec codec = liveCodec;
        if (codec != null) { codec.stop(); codec.release(); }
        super.onDestroy();
    }
}
