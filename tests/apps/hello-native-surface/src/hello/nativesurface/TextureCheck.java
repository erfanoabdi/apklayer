package hello.nativesurface;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.os.Parcel;
import android.view.Surface;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

/** MediaCodec output into a SurfaceTexture of another process (TextureService): its frame-available callbacks fire and updateTexImage latches the frames. */
final class TextureCheck {
    interface Decoder { void decode(Surface surface, FrameCheck frameCheck) throws Exception; }
    interface FrameCheck { void await(long presentationTimeUs) throws Exception; }

    /** grid-vp9.ivf: the limited-range Y, Cb, Cr of its 4x2 cells. */
    private static final int[][] GRID = {{86, 113, 194}, {151, 77, 68}, {68, 194, 122}, {178, 62, 134}, {160, 143, 62}, {96, 179, 188}, {126, 128, 128}, {214, 128, 128}};

    /** What the grid's cells must look like, with the matrix of BT.709 or BT.601 (both limited range). */
    static int[] grid(boolean bt709) {
        double kr = bt709 ? 0.2126 : 0.299, kb = bt709 ? 0.0722 : 0.114;
        int[] colours = new int[GRID.length];
        for (int i = 0; i < colours.length; i++) {
            double y = (GRID[i][0] - 16) / 219.0, cb = (GRID[i][1] - 128) / 224.0, cr = (GRID[i][2] - 128) / 224.0;
            double r = y + 2 * (1 - kr) * cr, b = y + 2 * (1 - kb) * cb, g = (y - kr * r - kb * b) / (1 - kr - kb);
            colours[i] = channel(r) << 16 | channel(g) << 8 | channel(b);
        }
        return colours;
    }

    private static int channel(double value) { return (int) Math.round(255 * Math.max(0, Math.min(1, value))); }

    /** A red stream: the same colour in every cell. */
    static int[] red() {
        int[] colours = new int[GRID.length];
        java.util.Arrays.fill(colours, 0xfe0000);
        return colours;
    }

    /** Decodes a stream of three frames into the texture process; every latched frame must show the expected colours. */
    static void run(Context context, String what, int[] expected, Decoder decoder) throws Exception {
        LinkedBlockingQueue<IBinder> connected = new LinkedBlockingQueue<>();
        ServiceConnection connection = new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName name, IBinder binder) { connected.add(binder); }
            @Override public void onServiceDisconnected(ComponentName name) { }
        };
        require(context.bindService(new Intent(context, TextureService.class), connection, Context.BIND_AUTO_CREATE), "bind TextureService");
        try {
            IBinder service = connected.poll(15, TimeUnit.SECONDS);
            require(service != null, "TextureService did not connect");
            Parcel data = Parcel.obtain(), reply = Parcel.obtain();
            Surface surface;
            try {
                require(service.transact(TextureService.SURFACE, data, reply, 0), "SURFACE");
                require(reply.readInt() != android.os.Process.myPid(), "TextureService must be in another process");
                surface = Surface.CREATOR.createFromParcel(reply);
            } finally { data.recycle(); reply.recycle(); }
            try {
                require(surface.isValid(), "the parcelled Surface is not valid");
                FrameProgress progress = new FrameProgress(service, expected);
                decoder.decode(surface, progress::await);
                require(progress.frames >= 3, "expected at least three latched VP9 frames, got " + progress.frames);
                System.out.println("[hello-native-surface] TEXTURE PASS " + what + " latched " + progress.frames
                        + " frames with advancing timestamps in another process and reached EOS");
            } finally { surface.release(); }
        } finally { context.unbindService(connection); }
    }

    private static final class FrameProgress {
        private final IBinder service;
        private int frames;
        private long timestampNs = Long.MIN_VALUE;

        private final int[] expected;

        FrameProgress(IBinder service, int[] expected) { this.service = service; this.expected = expected; }

        private void compare(int[] colours) {
            StringBuilder text = new StringBuilder();
            int worst = 0;
            for (int i = 0; i < expected.length; i++) {
                text.append(String.format(" %06x/%06x", colours[i], expected[i]));
                for (int shift = 0; shift < 24; shift += 8) worst = Math.max(worst, Math.abs((colours[i] >> shift & 255) - (expected[i] >> shift & 255)));
            }
            System.out.println("[hello-native-surface] sampled/expected" + text + " largest difference " + worst);
            require(worst <= 4, "the sampled colours are wrong:" + text);
        }


        void await(long presentationTimeUs) throws Exception {
            long expectedNs = TimeUnit.MICROSECONDS.toNanos(presentationTimeUs);
            require(expectedNs > timestampNs, "fixture PTS did not advance");
            long deadline = android.os.SystemClock.elapsedRealtime() + 2000;
            // Wait before releasing the next output so SurfaceTexture cannot coalesce our test frames.
            do {
                Parcel data = Parcel.obtain(), reply = Parcel.obtain();
                try {
                    require(service.transact(TextureService.FRAMES, data, reply, 0), "FRAMES");
                    int latched = reply.readInt();
                    long actualNs = reply.readLong();
                    String error = reply.readString();
                    require(error.isEmpty(), "updateTexImage failed in the texture process: " + error);
                    int[] colours = reply.createIntArray();
                    if (actualNs == expectedNs && latched > frames) {
                        compare(colours);
                        timestampNs = actualNs;
                        frames = latched;
                        return;
                    }
                    require(actualNs <= expectedNs, "unexpected SurfaceTexture timestamp " + actualNs);
                } finally { data.recycle(); reply.recycle(); }
                Thread.sleep(20);
            } while (android.os.SystemClock.elapsedRealtime() < deadline);
            throw new AssertionError("SurfaceTexture did not latch VP9 PTS " + expectedNs + " ns");
        }
    }

    private static void require(boolean yes, String message) { if (!yes) throw new AssertionError(message); }
    private TextureCheck() {}
}
