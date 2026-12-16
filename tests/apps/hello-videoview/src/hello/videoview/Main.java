package hello.videoview;

import android.app.Activity;
import android.net.Uri;
import android.os.Bundle;
import android.os.Handler;
import android.widget.VideoView;
import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;

/** A real VideoView plays the same 3 s clip (red | green halves) from a file:// URI, a content:// URI (provider with asset offset/length) and an
 *  android.resource:// URI; each case: onPrepared, position advances, a 3 s pause for the test's screenshot (HOLD), onCompletion without onError. */
public class Main extends Activity {
    private final Handler h = new Handler();
    private VideoView vv;
    private Uri[] uris;
    private final String[] names = {"file", "content", "resource"};
    private int n = -1, failed;

    private void log(String s) { System.out.println("[videoview] " + s); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        vv = new VideoView(this);
        setContentView(vv);
        try {
            File f = new File(getCacheDir(), "clip.mp4");
            try (InputStream in = getAssets().open("clip.mp4"); FileOutputStream out = new FileOutputStream(f)) { in.transferTo(out); }
            uris = new Uri[] {Uri.fromFile(f), Uri.parse("content://hello.videoview.clips/clip.mp4"),
                Uri.parse("android.resource://" + getPackageName() + "/" + getResources().getIdentifier("clip", "raw", getPackageName()))};
        } catch (Exception e) { log("FAIL setup " + e); log("END"); return; }
        vv.setOnErrorListener((mp, what, extra) -> { log("onError " + names[n] + " what=" + what + " extra=" + extra); failed++; next(); return true; });
        vv.setOnCompletionListener(mp -> { log("onCompletion " + names[n] + " pos=" + vv.getCurrentPosition()); next(); });
    }

    @Override protected void onResume() { super.onResume(); if (n < 0 && uris != null) next(); }

    private void next() {
        h.removeCallbacksAndMessages(null);
        if (++n == uris.length) {
            log((failed == 0 ? "PASS" : "FAIL") + " cases=" + n + " errors=" + failed);
            log("END");
            return;
        }
        final int c = n;
        log("case " + names[c] + " " + uris[c]);
        vv.setOnPreparedListener(mp -> { log("onPrepared " + names[c] + " duration=" + vv.getDuration() + " size=" + mp.getVideoWidth() + "x" + mp.getVideoHeight()); vv.start(); watch(c); });
        vv.setVideoURI(uris[c]);
    }

    /** Waits for the position to pass 1 s, then pauses 3 s (HOLD: the test screenshots the frame) and plays on. */
    private void watch(int c) {
        h.postDelayed(() -> {
            if (n != c) return;
            int pos = vv.getCurrentPosition();
            if (pos < 1000) { watch(c); return; }
            log("HOLD " + names[c] + " pos=" + pos);
            vv.pause();
            h.postDelayed(() -> { if (n == c) { vv.start(); log("RESUME " + names[c]); } }, 3000);
        }, 100);
    }
}
