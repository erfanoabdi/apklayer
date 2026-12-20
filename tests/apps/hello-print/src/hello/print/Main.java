package hello.print;

import android.app.Activity;
import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.print.PageRange;
import android.print.PrintAttributes;
import android.print.PrintDocumentAdapter;
import android.print.PrintDocumentInfo;
import android.print.PrintJob;
import android.print.PrintManager;
import android.print.pdf.PrintedPdfDocument;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import java.io.FileOutputStream;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

/** PrintManager.print through the host's print path: a PrintedPdfDocument adapter (3 pages), a cancelled job, a WebView page. Prints "[print] PASS|FAIL <what>", then "[print] END". */
public final class Main extends Activity {
    private int failures;
    private final StringBuilder calls = new StringBuilder();

    private void report(boolean ok, String what) { if (!ok) failures++; System.out.println("[print] " + (ok ? "PASS " : "FAIL ") + what); }

    /** An adapter that lays out and writes `pages` pages with PrintedPdfDocument; hang: onWrite never answers (until cancelled). */
    private PrintDocumentAdapter adapter(int pages, boolean hang) {
        return new PrintDocumentAdapter() {
            PrintedPdfDocument doc;
            @Override public void onStart() { calls.append("start "); }
            @Override public void onLayout(PrintAttributes old, PrintAttributes now, CancellationSignal cancel, LayoutResultCallback callback, Bundle extras) {
                calls.append("layout ");
                doc = new PrintedPdfDocument(Main.this, now);
                callback.onLayoutFinished(new PrintDocumentInfo.Builder("doc.pdf").setContentType(PrintDocumentInfo.CONTENT_TYPE_DOCUMENT).setPageCount(pages).build(), true);
            }
            @Override public void onWrite(PageRange[] range, ParcelFileDescriptor out, CancellationSignal cancel, WriteResultCallback callback) {
                calls.append("write ");
                if (hang) { cancel.setOnCancelListener(callback::onWriteCancelled); return; }
                Paint paint = new Paint(); paint.setTextSize(24);
                for (int i = 0; i < pages; i++) {
                    android.graphics.pdf.PdfDocument.Page page = doc.startPage(i);
                    Canvas c = page.getCanvas(); c.drawText("apklayer print page " + (i + 1), 72, 120, paint);
                    doc.finishPage(page);
                }
                try (FileOutputStream stream = new FileOutputStream(out.getFileDescriptor())) { doc.writeTo(stream); } catch (Exception e) { callback.onWriteFailed(e.toString()); return; }
                doc.close();
                callback.onWriteFinished(new PageRange[] {PageRange.ALL_PAGES});
            }
            @Override public void onFinish() { calls.append("finish "); }
        };
    }

    private PrintJob print(String name, PrintDocumentAdapter adapter) throws Exception {
        AtomicReference<PrintJob> job = new AtomicReference<>();
        CountDownLatch done = new CountDownLatch(1);
        runOnUiThread(() -> { job.set(((PrintManager) getSystemService(Context.PRINT_SERVICE)).print(name, adapter, null)); done.countDown(); });
        done.await(10, TimeUnit.SECONDS);
        return job.get();
    }

    private boolean wait(PrintJob job, boolean cancelled) throws Exception {
        for (int i = 0; i < 300; i++) { if (cancelled ? job.isCancelled() : job.isCompleted()) return true; if (job.isFailed()) return false; Thread.sleep(100); }
        return false;
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(() -> {
            try {
                PrintJob job = print("pdf-3pages", adapter(3, false));
                report(job != null && job.getInfo().getLabel().equals("pdf-3pages"), "print returns a PrintJob");
                report(wait(job, false), "PDF adapter job completed, state " + job.getInfo().getState());
                report(calls.toString().equals("start layout write finish "), "adapter calls: " + calls);
                report(job.getInfo().getDocumentInfo().getPageCount() == 3, "document info: 3 pages");
                report(job.getInfo().getAttributes().getMediaSize() != null && job.getInfo().getAttributes().getResolution() != null, "default attributes " + job.getInfo().getAttributes().getMediaSize());

                PrintJob cancel = print("cancel-me", adapter(1, true));
                Thread.sleep(1000);
                cancel.cancel();
                report(wait(cancel, true), "cancelled job is cancelled, state " + cancel.getInfo().getState());

                CountDownLatch loaded = new CountDownLatch(1);
                AtomicReference<WebView> web = new AtomicReference<>();
                runOnUiThread(() -> {
                    WebView w = new WebView(this);
                    w.setWebViewClient(new WebViewClient() { @Override public void onPageFinished(WebView v, String url) { loaded.countDown(); } });
                    setContentView(w);
                    w.loadDataWithBaseURL(null, "<html><body><h1>apklayer print</h1><p>A WebView page.</p></body></html>", "text/html", "UTF-8", null);
                    web.set(w);
                });
                report(loaded.await(30, TimeUnit.SECONDS), "WebView page loaded");
                AtomicReference<PrintDocumentAdapter> webAdapter = new AtomicReference<>();
                CountDownLatch made = new CountDownLatch(1);
                runOnUiThread(() -> { webAdapter.set(web.get().createPrintDocumentAdapter("webview")); made.countDown(); });
                made.await(10, TimeUnit.SECONDS);
                PrintJob page = print("webview", webAdapter.get());
                report(wait(page, false), "WebView job completed, state " + page.getInfo().getState());
            } catch (Throwable e) { report(false, "exception " + e); e.printStackTrace(System.out); }
            System.out.println("[print] " + (failures == 0 ? "PASS summary" : "FAIL summary") + "\n[print] END");
        }).start();
    }
}
