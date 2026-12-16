package hello.videoview;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import java.io.FileNotFoundException;

/** Serves assets/clip.mp4 as an AssetFileDescriptor with the asset's offset and length inside the APK (what Gameloft's provider does). */
public class Clips extends ContentProvider {
    @Override public boolean onCreate() { return true; }
    @Override public AssetFileDescriptor openAssetFile(Uri uri, String mode) throws FileNotFoundException {
        try { return getContext().getAssets().openFd("clip.mp4"); } catch (java.io.IOException e) { throw new FileNotFoundException(e.toString()); }
    }
    @Override public String getType(Uri uri) { return "video/mp4"; }
    @Override public Cursor query(Uri u, String[] p, String s, String[] a, String o) { return null; }
    @Override public Uri insert(Uri u, ContentValues v) { return null; }
    @Override public int delete(Uri u, String s, String[] a) { return 0; }
    @Override public int update(Uri u, ContentValues v, String s, String[] a) { return 0; }
}
