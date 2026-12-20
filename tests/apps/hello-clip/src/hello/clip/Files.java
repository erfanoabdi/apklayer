package hello.clip;

import android.content.ContentProvider;
import android.content.ContentValues;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.OpenableColumns;
import java.io.File;
import java.io.FileNotFoundException;

/** A FileProvider-like provider: content://hello.clip.files/<name> is <cache>/shared/<name> (read only; DISPLAY_NAME and SIZE). */
public class Files extends ContentProvider {
    private File file(Uri uri) { return new File(new File(getContext().getCacheDir(), "shared"), uri.getLastPathSegment()); }
    @Override public boolean onCreate() { return true; }
    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        return ParcelFileDescriptor.open(file(uri), ParcelFileDescriptor.MODE_READ_ONLY);
    }
    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] args, String sort) {
        MatrixCursor c = new MatrixCursor(new String[] {OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE});
        c.addRow(new Object[] {uri.getLastPathSegment(), file(uri).length()});
        return c;
    }
    @Override public String getType(Uri uri) { return uri.getLastPathSegment().endsWith(".txt") ? "text/plain" : "application/octet-stream"; }
    @Override public Uri insert(Uri uri, ContentValues v) { return null; }
    @Override public int delete(Uri uri, String s, String[] a) { return 0; }
    @Override public int update(Uri uri, ContentValues v, String s, String[] a) { return 0; }
}
