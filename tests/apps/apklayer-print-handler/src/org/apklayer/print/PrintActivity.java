package org.apklayer.print;

import android.app.Activity;
import android.content.Context;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.print.PageRange;
import android.print.PrintAttributes;
import android.print.PrintDocumentAdapter;
import android.print.PrintDocumentInfo;
import android.print.PrintJob;
import android.print.PrintManager;
import androidx.print.PrintHelper;
import java.io.FileOutputStream;
import java.io.InputStream;

/** The handler of Intent.ACTION_PRINT: a PDF goes through a PrintDocumentAdapter that copies it, an image through androidx PrintHelper. Finishes with RESULT_OK once the job completed. */
public final class PrintActivity extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        Uri uri = getIntent().getData();
        String type = getIntent().getType();
        String name = uri == null ? "print" : String.valueOf(uri.getLastPathSegment());
        PrintManager manager = (PrintManager) getSystemService(Context.PRINT_SERVICE);
        try {
            if ("application/pdf".equals(type)) manager.print(name, new PdfAdapter(uri, name), null);
            else if (type != null && type.startsWith("image/")) new PrintHelper(this).printBitmap(name, uri);
            else { setResult(RESULT_CANCELED); finish(); return; }
        } catch (Exception e) { System.out.println("[printh] FAIL " + e); setResult(RESULT_CANCELED); finish(); return; }
        System.out.println("[printh] printing " + name + " " + type);
        new Thread(() -> {
            PrintJob job = null;
            for (int i = 0; i < 600; i++) {
                for (PrintJob j : manager.getPrintJobs()) if (name.equals(j.getInfo().getLabel())) job = j;
                if (job != null && (job.isCompleted() || job.isFailed() || job.isCancelled())) break;
                try { Thread.sleep(100); } catch (InterruptedException e) { break; }
            }
            System.out.println("[printh] job " + name + " state " + (job == null ? -1 : job.getInfo().getState()));
            setResult(job != null && job.isCompleted() ? RESULT_OK : RESULT_CANCELED);
            finish();
        }).start();
    }

    private final class PdfAdapter extends PrintDocumentAdapter {
        private final Uri uri;
        private final String name;
        PdfAdapter(Uri uri, String name) { this.uri = uri; this.name = name; }
        @Override public void onLayout(PrintAttributes old, PrintAttributes now, CancellationSignal cancel, LayoutResultCallback callback, Bundle extras) {
            callback.onLayoutFinished(new PrintDocumentInfo.Builder(name).setContentType(PrintDocumentInfo.CONTENT_TYPE_DOCUMENT).setPageCount(PrintDocumentInfo.PAGE_COUNT_UNKNOWN).build(), true);
        }
        @Override public void onWrite(PageRange[] pages, ParcelFileDescriptor out, CancellationSignal cancel, WriteResultCallback callback) {
            try (InputStream in = getContentResolver().openInputStream(uri); FileOutputStream stream = new FileOutputStream(out.getFileDescriptor())) {
                in.transferTo(stream);
                callback.onWriteFinished(new PageRange[] {PageRange.ALL_PAGES});
            } catch (Exception e) { callback.onWriteFailed(e.toString()); }
        }
    }
}
