package hello.print2;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.pdf.PdfDocument;
import android.graphics.pdf.PdfRenderer;
import android.net.Uri;
import android.os.Bundle;
import android.os.ParcelFileDescriptor;
import android.print.PrintJob;
import android.print.PrintManager;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import androidx.print.PrintHelper;
import java.io.File;
import java.io.FileOutputStream;
import java.lang.reflect.Method;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicReference;

/**
 * Printing beyond PrintManager.print: "android.intent.action.PRINT" (PDF and image, handled by org.apklayer.print), androidx PrintHelper, a PdfRenderer page printed
 * as a bitmap, printer discovery (the hidden PrintManager.createPrinterDiscoverySession over the CUPS print service), and window.print() of the real WebView.
 * Prints "[print2] PASS|FAIL <what>", then "[print2] END".
 */
public final class Main extends Activity {
    private int failures;
    private final CountDownLatch result = new CountDownLatch(1);
    private volatile int resultCode = -99;

    private void report(boolean ok, String what) { if (!ok) failures++; System.out.println("[print2] " + (ok ? "PASS " : "FAIL ") + what); }

    private PrintManager manager() { return (PrintManager) getSystemService(Context.PRINT_SERVICE); }

    private PrintJob job(String label, boolean wait) throws Exception {
        PrintJob found = null;
        for (int i = 0; i < 400; i++) {
            found = null;
            for (PrintJob j : manager().getPrintJobs()) if (label.equals(j.getInfo().getLabel())) found = j;
            if (found != null && (!wait || found.isCompleted() || found.isFailed() || found.isCancelled())) return found;
            Thread.sleep(100);
        }
        return found;
    }

    private File pdf(int pages) throws Exception {
        PdfDocument doc = new PdfDocument();
        Paint paint = new Paint(); paint.setTextSize(36); paint.setColor(Color.BLACK);
        for (int i = 0; i < pages; i++) {
            PdfDocument.Page page = doc.startPage(new PdfDocument.PageInfo.Builder(595, 842, i + 1).create());
            page.getCanvas().drawColor(Color.WHITE);
            page.getCanvas().drawText("apklayer print2 page " + (i + 1), 60, 120, paint);
            doc.finishPage(page);
        }
        File f = new File(getCacheDir(), "input-" + pages + "p.pdf");
        try (FileOutputStream out = new FileOutputStream(f)) { doc.writeTo(out); }
        doc.close();
        return f;
    }

    private Bitmap bitmap() {
        Bitmap b = Bitmap.createBitmap(300, 200, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(b);
        c.drawColor(Color.RED);
        Paint p = new Paint(); p.setColor(Color.BLUE);
        c.drawRect(50, 50, 250, 150, p);
        return b;
    }

    private final java.util.concurrent.ConcurrentHashMap<Integer, Integer> results = new java.util.concurrent.ConcurrentHashMap<>();

    @Override protected void onActivityResult(int request, int code, Intent data) { results.put(request, code); }

    /** ACTION_PRINT of a content URI of this app: the handler's result code (RESULT_OK once its job completed), -98 without one. */
    private int actionPrint(File file, String type, int request) throws Exception {
        runOnUiThread(() -> startActivityForResult(new Intent("android.intent.action.PRINT").setDataAndType(Uri.parse("content://hello.print2.files/" + file.getName()), type), request));
        for (int i = 0; i < 900 && !results.containsKey(request); i++) Thread.sleep(100);
        return results.getOrDefault(request, -98);
    }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        new Thread(this::runAll).start();
    }

    private void runAll() {
        try {
            File doc = pdf(2);
            report(actionPrint(doc, "application/pdf", 1) == RESULT_OK, "ACTION_PRINT of a PDF: the handler's job completed, RESULT_OK");
            actionPrintImage();
            printBitmap("bitmap-job", bitmap());
            renderAndPrint(doc);
            discovery();
            windowPrint();
        } catch (Throwable e) { Throwable c = e.getCause() != null ? e.getCause() : e; report(false, "exception " + c); c.printStackTrace(System.out); }
        System.out.println("[print2] " + (failures == 0 ? "PASS summary" : "FAIL summary") + "\n[print2] END");
    }

    private void actionPrintImage() throws Exception {
        File png = new File(getCacheDir(), "input.png");
        try (FileOutputStream out = new FileOutputStream(png)) { bitmap().compress(Bitmap.CompressFormat.PNG, 100, out); }
        report(actionPrint(png, "image/png", 2) == RESULT_OK, "ACTION_PRINT of an image: PrintHelper in the handler, job completed, RESULT_OK");
    }

    private void printBitmap(String name, Bitmap bitmap) throws Exception {
        runOnUiThread(() -> new PrintHelper(this).printBitmap(name, bitmap));
        PrintJob j = job(name, true);
        report(j != null && j.isCompleted(), "PrintHelper.printBitmap " + name + " completed, state " + (j == null ? -1 : j.getInfo().getState()));
    }

    private void renderAndPrint(File doc) throws Exception {
        Bitmap rendered;
        try (ParcelFileDescriptor fd = ParcelFileDescriptor.open(doc, ParcelFileDescriptor.MODE_READ_ONLY); PdfRenderer renderer = new PdfRenderer(fd)) {
            PdfRenderer.Page page = renderer.openPage(0);
            rendered = Bitmap.createBitmap(page.getWidth(), page.getHeight(), Bitmap.Config.ARGB_8888);
            rendered.eraseColor(Color.WHITE);
            page.render(rendered, null, null, PdfRenderer.Page.RENDER_MODE_FOR_PRINT);
            page.close();
            int dark = 0;
            for (int x = 0; x < rendered.getWidth(); x += 2) for (int y = 0; y < 200; y += 2) if ((rendered.getPixel(x, y) & 0xff) < 128) dark++;
            report(renderer.getPageCount() == 2 && dark > 20, "PdfRenderer: " + renderer.getPageCount() + " pages, page 0 has " + dark + " dark samples");
        }
        printBitmap("renderer-job", rendered);
    }

    /** The hidden PrinterDiscoverySession: the CUPS queues with capabilities and status. */
    private void discovery() throws Exception {
        Class<?> sessionClass = Class.forName("android.print.PrinterDiscoverySession");
        AtomicReference<Object> session = new AtomicReference<>();
        runOnUiThread(() -> { try { session.set(PrintManager.class.getMethod("createPrinterDiscoverySession").invoke(manager())); } catch (Exception e) { System.out.println("[print2] " + e); } });
        for (int i = 0; i < 50 && session.get() == null; i++) Thread.sleep(100);
        report(session.get() != null, "createPrinterDiscoverySession");
        Method start = sessionClass.getMethod("startPrinterDiscovery", List.class), getPrinters = sessionClass.getMethod("getPrinters");
        runOnUiThread(() -> { try { start.invoke(session.get(), (Object) null); } catch (Exception e) { System.out.println("[print2] " + e); } });
        List<?> printers = List.of();
        for (int i = 0; i < 100 && printers.isEmpty(); i++) {
            Thread.sleep(100);
            AtomicReference<List<?>> now = new AtomicReference<>(List.of());
            CountDownLatch read = new CountDownLatch(1);
            runOnUiThread(() -> { try { now.set((List<?>) getPrinters.invoke(session.get())); } catch (Exception e) { System.out.println("[print2] " + e.getCause()); } read.countDown(); });  // the session answers on the main thread
            read.await(5, TimeUnit.SECONDS);
            printers = now.get();
        }
        report(!printers.isEmpty(), "discovery found " + printers.size() + " CUPS printers");
        String wanted = System.getenv("APKLAYER_PRINTER");
        boolean found = false;
        for (Object printer : printers) {
            android.print.PrinterInfo info = (android.print.PrinterInfo) printer;
            android.print.PrinterCapabilitiesInfo caps = info.getCapabilities();
            System.out.println("[print2] printer " + info.getName() + " status=" + info.getStatus() + " media=" + (caps == null ? -1 : caps.getMediaSizes().size()) + " resolutions=" + (caps == null ? -1 : caps.getResolutions().size()) + " colors=" + (caps == null ? -1 : caps.getColorModes()));
            if (wanted == null || info.getName().equals(wanted)) found = caps != null && !caps.getMediaSizes().isEmpty() && !caps.getResolutions().isEmpty();
        }
        report(found, "printer " + wanted + " has capabilities (media sizes, resolutions) and status");
        Method destroy = sessionClass.getMethod("destroy");
        runOnUiThread(() -> { try { destroy.invoke(session.get()); } catch (Exception ignored) {} });
    }

    /** The page's print button: window.print() (Android's WebView has no print hook for it, as in Chrome's WebView upstream: no job) and the pattern apps use, a JavaScript
     *  bridge that prints the WebView's createPrintDocumentAdapter through PrintManager. */
    private void windowPrint() throws Exception {
        CountDownLatch loaded = new CountDownLatch(1);
        AtomicReference<WebView> web = new AtomicReference<>();
        runOnUiThread(() -> {
            WebView w = new WebView(this);
            w.getSettings().setJavaScriptEnabled(true);
            w.addJavascriptInterface(new Object() {
                @android.webkit.JavascriptInterface public void print() {
                    runOnUiThread(() -> manager().print("winprint", w.createPrintDocumentAdapter("winprint"), null));
                }
            }, "AndroidPrint");
            w.setWebViewClient(new WebViewClient() { @Override public void onPageFinished(WebView v, String url) { loaded.countDown(); } });
            setContentView(w);
            w.loadDataWithBaseURL("https://example.invalid/", "<html><head><title>winprint</title></head><body><h1>print me</h1><button onclick='AndroidPrint.print()'>print</button></body></html>", "text/html", "UTF-8", null);
            web.set(w);
        });
        report(loaded.await(30, TimeUnit.SECONDS), "WebView page loaded");
        int before = manager().getPrintJobs().size();
        runOnUiThread(() -> web.get().evaluateJavascript("(function(){ try { window.print(); return 'called'; } catch (e) { return 'threw ' + e; } })()", value -> System.out.println("[print2] window.print() script returned " + value)));
        Thread.sleep(3000);
        report(manager().getPrintJobs().size() == before, "window.print() returns and starts no job (the WebView has no print hook for it)");
        runOnUiThread(() -> web.get().evaluateJavascript("AndroidPrint.print()", null));
        PrintJob done = job("winprint", true);
        report(done != null && done.isCompleted(), "the page's print button (JavaScript bridge -> createPrintDocumentAdapter) job completed, state " + (done == null ? -1 : done.getInfo().getState()));
    }
}
