package apklayer.host;

import android.app.Activity;
import android.content.Context;
import android.os.Bundle;
import android.os.Handler;
import android.os.ICancellationSignal;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.print.ILayoutResultCallback;
import android.print.IPrintDocumentAdapter;
import android.print.IPrintDocumentAdapterObserver;
import android.print.IWriteResultCallback;
import android.print.PageRange;
import android.print.PrintAttributes;
import android.print.PrintDocumentAdapter;
import android.print.PrintDocumentInfo;
import android.print.PrintJobId;
import android.print.PrintJobInfo;
import android.print.PrintManager;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.CopyOnWriteArrayList;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * Android printing without a print spooler (docs/PRINTING.md): PrintManager.print (ShadowHostPrintManager) drives the app's PrintDocumentAdapter through
 * the framework's own PrintDocumentAdapterDelegate (onStart, onLayout with default PrintAttributes, onWrite into a temp PDF, onFinish), then hands the
 * PDF to the desktop (bridge/portal/print.py: the Print portal's dialog, else lp, else xdg-open). PrintJobInfo states follow the job and reach
 * PrintJobStateChangeListeners. APKLAYER_PRINT_SINK (a file or directory) takes the PDF instead of the desktop: tests.
 */
final class HostPrint {
    private HostPrint() {}

    private static final Map<PrintJobId, Job> jobs = new ConcurrentHashMap<>();
    static final List<PrintManager.PrintJobStateChangeListener> listeners = new CopyOnWriteArrayList<>();
    private static final Handler main = new Handler(Looper.getMainLooper());

    /** One print job: the adapter's delegate, the temp PDF, the layout/write cancellation signal. */
    private static final class Job {
        final PrintJobInfo info = new PrintJobInfo();
        IPrintDocumentAdapter delegate;
        File pdf;
        ParcelFileDescriptor out;
        volatile ICancellationSignal cancel;
        Context context;

        void state(int state, String why) {
            synchronized (this) {
                if (info.getState() >= PrintJobInfo.STATE_COMPLETED) return;  // the first end stays
                info.setState(state);
            }
            System.out.println("[apklayer] print: job '" + info.getLabel() + "' " + PrintJobInfo.stateToString(state) + (why == null ? "" : " (" + why + ")"));
            main.post(() -> { for (PrintManager.PrintJobStateChangeListener l : listeners) l.onPrintJobStateChanged(info.getId()); });
        }

        void end(int state, String why) {
            state(state, why);
            try { if (out != null) out.close(); } catch (IOException ignored) {}
            try { if (delegate != null) delegate.finish(); } catch (Exception ignored) {}
            if (pdf != null) pdf.delete();
        }
    }

    static android.print.PrintJob print(PrintManager manager, String name, PrintDocumentAdapter adapter, PrintAttributes asked) {
        Context context = ReflectionHelpers.getField(manager, "mContext");
        if (!(context instanceof Activity activity)) throw new IllegalStateException("Can print only from an activity");
        if (name == null || name.isEmpty()) throw new IllegalArgumentException("printJobName cannot be empty");
        if (adapter == null) throw new NullPointerException("documentAdapter cannot be null");
        Job job = new Job();
        job.context = context;
        job.info.setId(new PrintJobId());
        job.info.setLabel(name);
        job.info.setPrinterName("Desktop");
        job.info.setCreationTime(System.currentTimeMillis());
        job.info.setCopies(1);
        PrintAttributes attributes = complete(asked);
        job.info.setAttributes(attributes);
        job.info.setPages(new PageRange[] {PageRange.ALL_PAGES});
        jobs.put(job.info.getId(), job);
        try {
            job.pdf = File.createTempFile("print", ".pdf", context.getCacheDir());
            job.out = ParcelFileDescriptor.open(job.pdf, ParcelFileDescriptor.MODE_READ_WRITE | ParcelFileDescriptor.MODE_TRUNCATE);
            job.delegate = (IPrintDocumentAdapter) ReflectionHelpers.callConstructor(Class.forName("android.print.PrintManager$PrintDocumentAdapterDelegate"),
                    ClassParameter.from(Activity.class, activity), ClassParameter.from(PrintDocumentAdapter.class, adapter));
            job.delegate.setObserver(new IPrintDocumentAdapterObserver.Stub() { @Override public void onDestroy() { job.end(PrintJobInfo.STATE_CANCELED, "activity destroyed"); } });
            job.state(PrintJobInfo.STATE_STARTED, null);
            job.delegate.start();
            job.delegate.layout(null, attributes, new ILayoutResultCallback.Stub() {
                @Override public void onLayoutStarted(ICancellationSignal signal, int sequence) { job.cancel = signal; }
                @Override public void onLayoutFinished(PrintDocumentInfo info, boolean changed, int sequence) {
                    job.info.setDocumentInfo(info);
                    try { job.delegate.write(new PageRange[] {PageRange.ALL_PAGES}, job.out, writeResult(job), sequence); }
                    catch (Exception e) { job.end(PrintJobInfo.STATE_FAILED, "write: " + e); }
                }
                @Override public void onLayoutFailed(CharSequence error, int sequence) { job.end(PrintJobInfo.STATE_FAILED, "layout: " + error); }
                @Override public void onLayoutCanceled(int sequence) { job.end(PrintJobInfo.STATE_CANCELED, "layout cancelled"); }
            }, new Bundle(), 1);
        } catch (Exception e) {
            job.end(PrintJobInfo.STATE_FAILED, e.toString());
        }
        return ReflectionHelpers.callConstructor(android.print.PrintJob.class,
                ClassParameter.from(PrintJobInfo.class, new PrintJobInfo(job.info)), ClassParameter.from(PrintManager.class, manager));
    }

    private static IWriteResultCallback writeResult(Job job) {
        return new IWriteResultCallback.Stub() {
            @Override public void onWriteStarted(ICancellationSignal signal, int sequence) { job.cancel = signal; }
            @Override public void onWriteFinished(PageRange[] pages, int sequence) {
                Thread desktop = new Thread(() -> {
                    String result = deliver(job.pdf, job.info.getLabel(), job.context, job.info.getAttributes());
                    if (result.startsWith("printed")) job.end(PrintJobInfo.STATE_COMPLETED, result);
                    else if (result.startsWith("cancelled")) job.end(PrintJobInfo.STATE_CANCELED, "dialog cancelled");
                    else job.end(PrintJobInfo.STATE_FAILED, result);
                }, "print-desktop");
                desktop.setDaemon(true);
                desktop.start();
            }
            @Override public void onWriteFailed(CharSequence error, int sequence) { job.end(PrintJobInfo.STATE_FAILED, "write: " + error); }
            @Override public void onWriteCanceled(int sequence) { job.end(PrintJobInfo.STATE_CANCELED, "write cancelled"); }
        };
    }

    /** What the print dialog would have chosen where the app named nothing: A4 (Letter for a US locale), 300 dpi, colour, no margins, one side. */
    private static PrintAttributes complete(PrintAttributes asked) {
        // an UNKNOWN_PORTRAIT/LANDSCAPE size (PrintHelper's: 1 x 1 mil) is "the printer's default": the dialog would pick a real one, its orientation kept
        PrintAttributes.MediaSize size = asked != null && asked.getMediaSize() != null && !asked.getMediaSize().getId().startsWith("UNKNOWN_") ? asked.getMediaSize()
                : "US".equals(java.util.Locale.getDefault().getCountry()) ? PrintAttributes.MediaSize.NA_LETTER : PrintAttributes.MediaSize.ISO_A4;
        if (asked != null && asked.getMediaSize() != null && asked.getMediaSize().getId().equals("UNKNOWN_LANDSCAPE")) size = size.asLandscape();
        return new PrintAttributes.Builder().setMediaSize(size)
                .setResolution(asked != null && asked.getResolution() != null ? asked.getResolution() : new PrintAttributes.Resolution("apklayer", "300 dpi", 300, 300))
                .setMinMargins(asked != null && asked.getMinMargins() != null ? asked.getMinMargins() : PrintAttributes.Margins.NO_MARGINS)
                .setColorMode(asked != null && asked.getColorMode() != 0 ? asked.getColorMode() : PrintAttributes.COLOR_MODE_COLOR)
                .setDuplexMode(asked != null && asked.getDuplexMode() != 0 ? asked.getDuplexMode() : PrintAttributes.DUPLEX_MODE_NONE).build();
    }

    /** The finished PDF to the desktop: "printed ...", "cancelled" or why not. */
    private static String deliver(File pdf, String name, Context context, PrintAttributes attributes) {
        String sink = System.getenv("APKLAYER_PRINT_SINK");
        String printer = System.getenv("APKLAYER_PRINTER");  // a CUPS queue: straight to it through CupsPrintService, no desktop dialog (docs/PRINTING.md)
        try {
            if (printer != null && !printer.isEmpty() && (sink == null || sink.isEmpty())) {
                String result = HostCups.submit(context, pdf, name, printer, attributes);
                System.out.println("[apklayer] print: desktop said '" + result + "'");
                return result;
            }
            if (sink != null && !sink.isEmpty()) {
                File target = new File(sink);
                if (target.isDirectory()) target = new File(target, name.replaceAll("[^A-Za-z0-9._-]", "_") + ".pdf");
                Files.copy(pdf.toPath(), target.toPath(), StandardCopyOption.REPLACE_EXISTING);
                System.out.println("[apklayer] print: wrote " + target + " (" + target.length() + " bytes)");
                return "printed sink";
            }
            boolean sandboxed = "1".equals(System.getenv("APKLAYER_SANDBOX"));  // the app's uid reaches no bus: the CLI runs the helper as the user (cli/portal.cpp)
            List<String> command = sandboxed ? List.of(System.getProperty("apklayer.cli"), "portal", "helper", "print.py", "-", name)  // the PDF on stdin: the app's cache path is not the user's
                    : List.of("python3", HostFilePortal.helper("print.py"), pdf.getPath(), name);
            Process process = new ProcessBuilder(command).redirectErrorStream(true).start();
            if (sandboxed) try (java.io.OutputStream stdin = process.getOutputStream()) { Files.copy(pdf.toPath(), stdin); }
            String last = "unavailable no output";
            try (java.io.BufferedReader reader = new java.io.BufferedReader(new java.io.InputStreamReader(process.getInputStream()))) {
                for (String line; (line = reader.readLine()) != null; ) if (!line.isBlank()) last = line;
            }
            process.waitFor();
            System.out.println("[apklayer] print: desktop said '" + last + "'");
            return last;
        } catch (IOException | InterruptedException e) {
            return "unavailable " + e;
        }
    }

    static PrintJobInfo info(PrintJobId id) { Job job = jobs.get(id); return job == null ? null : new PrintJobInfo(job.info); }

    static List<PrintJobInfo> all() { return jobs.values().stream().map(j -> new PrintJobInfo(j.info)).toList(); }

    /** PrintJob.cancel: the adapter's own cancellation first (onLayout/onWrite), then the job ends CANCELED. */
    static void cancel(PrintJobId id) {
        Job job = jobs.get(id);
        if (job == null) return;
        try { if (job.cancel != null) job.cancel.cancel(); } catch (Exception ignored) {}
        job.end(PrintJobInfo.STATE_CANCELED, "cancelled by the app");
    }
}
