package hello.ndkcodec;

import android.app.Activity;
import android.content.res.AssetManager;
import android.os.Bundle;

/** The codec NDK from a native app (codec.c): H.264 through a data source of its own, into byte buffers, then with callbacks into an AImageReader. */
public class Main extends Activity {
    static { System.loadLibrary("hello"); }
    private static native String bytes(AssetManager assets);
    private static native String images(AssetManager assets);

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            System.out.println("[ndkcodec] bytes " + bytes(getAssets()));
            System.out.println("[ndkcodec] images " + images(getAssets()));
        }, "ndk-codec").start();
    }
}
