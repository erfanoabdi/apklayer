package apklayer.host;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Matrix;
import android.graphics.Rect;
import android.graphics.pdf.LoadParams;
import android.graphics.pdf.PdfProcessor;
import android.graphics.pdf.RenderParams;
import android.os.ParcelFileDescriptor;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;
import java.util.WeakHashMap;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;

/**
 * PdfRenderer's engine (android.graphics.pdf.PdfProcessor) on the desktop's poppler (pdfinfo, pdftoppm): the framework's own pdfclient library is not part of the
 * runtime's native libraries. PdfRenderer and PdfRenderer.Page stay the framework's; only the document is poppler's. No annotations, forms or text queries (the
 * Page methods that need them are not reached by PdfRenderer's plain use: openPage, getWidth/getHeight, render).
 */
@Implements(value = PdfProcessor.class, isInAndroidSdk = false)
public class ShadowHostPdfProcessor {
    @RealObject private PdfProcessor real;
    private static final Map<PdfProcessor, Doc> docs = new WeakHashMap<>();

    private static final class Doc {
        File file;
        final List<int[]> sizes = new ArrayList<>();  // page size in points
    }

    private static String run(String... command) throws IOException {
        Process p = new ProcessBuilder(command).redirectErrorStream(true).start();
        p.getOutputStream().close();
        String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
        try { p.waitFor(); } catch (InterruptedException e) { Thread.currentThread().interrupt(); }
        if (p.exitValue() != 0) throw new IOException(command[0] + ": " + out.trim());
        return out;
    }

    @Implementation protected void create(ParcelFileDescriptor fileDescriptor, LoadParams params) throws IOException {
        ensurePdfDestroyed();
        Doc doc = new Doc();
        doc.file = File.createTempFile("pdf", ".pdf");
        try (FileInputStream in = new FileInputStream(fileDescriptor.getFileDescriptor())) {
            in.getChannel().position(0);
            Files.copy(in, doc.file.toPath(), StandardCopyOption.REPLACE_EXISTING);
        }
        String info = run("pdfinfo", "-f", "1", "-l", "100000", doc.file.getPath());
        Matcher m = Pattern.compile("Page\\s+\\d+\\s+size:\\s+([\\d.]+) x ([\\d.]+) pts").matcher(info);
        while (m.find()) doc.sizes.add(new int[] {(int) Math.round(Double.parseDouble(m.group(1))), (int) Math.round(Double.parseDouble(m.group(2)))});
        if (doc.sizes.isEmpty()) { doc.file.delete(); throw new IOException("Unable to load the document!"); }
        synchronized (docs) { docs.put(real, doc); }
    }

    private Doc doc() { synchronized (docs) { return docs.get(real); } }

    @Implementation protected int getNumPages() { return doc().sizes.size(); }

    @Implementation protected int getPageWidth(int page) { return doc().sizes.get(page)[0]; }

    @Implementation protected int getPageHeight(int page) { return doc().sizes.get(page)[1]; }

    /** The page into the bitmap: scaled to the clip (or the whole bitmap) when the app gave no matrix, else at 72 dpi through its matrix. */
    @Implementation protected void renderPage(int page, Bitmap bitmap, Rect clip, Matrix transform, RenderParams params, boolean forPrint) {
        Doc d = doc();
        int[] size = d.sizes.get(page);
        Rect target = clip != null ? clip : new Rect(0, 0, bitmap.getWidth(), bitmap.getHeight());
        int w = transform == null ? target.width() : size[0], h = transform == null ? target.height() : size[1];
        File prefix = null;
        try {
            prefix = File.createTempFile("pdfpage", "");
            run("pdftoppm", "-f", String.valueOf(page + 1), "-l", String.valueOf(page + 1), "-scale-to-x", String.valueOf(w), "-scale-to-y", String.valueOf(h), "-singlefile", "-png", d.file.getPath(), prefix.getPath());
            Bitmap rendered = BitmapFactory.decodeFile(prefix.getPath() + ".png");
            Canvas canvas = new Canvas(bitmap);
            canvas.clipRect(target);
            if (transform == null) canvas.drawBitmap(rendered, target.left, target.top, null);
            else canvas.drawBitmap(rendered, transform, null);
        } catch (IOException e) {
            throw new IllegalStateException(e);
        } finally {
            if (prefix != null) { prefix.delete(); new File(prefix.getPath() + ".png").delete(); }
        }
    }

    @Implementation protected void retainPage(int page) {}

    @Implementation protected void releasePage(int page) {}

    @Implementation protected int getDocumentLinearizationType() { return 0; }

    @Implementation protected int getPdfFormType() { return 0; }

    @Implementation protected boolean scaleForPrinting() { return true; }

    @Implementation protected void ensurePdfDestroyed() {
        Doc d;
        synchronized (docs) { d = docs.remove(real); }
        if (d != null) d.file.delete();
    }
}
