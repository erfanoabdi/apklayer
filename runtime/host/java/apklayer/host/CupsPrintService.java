package apklayer.host;

import android.os.Handler;
import android.os.Looper;
import android.os.ParcelFileDescriptor;
import android.print.PrintAttributes;
import android.print.PrinterCapabilitiesInfo;
import android.print.PrinterId;
import android.print.PrinterInfo;
import android.printservice.PrintDocument;
import android.printservice.PrintJob;
import android.printservice.PrintService;
import android.printservice.PrinterDiscoverySession;
import java.io.File;
import java.io.InputStream;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * An Android PrintService (the framework's own android.printservice classes) whose printers are the desktop's CUPS queues: discovery from `lpstat -p`,
 * capabilities from `lpoptions -p NAME -l`, status idle/busy/unavailable from the queue's state, jobs queued with `lp` and followed with `lpstat`
 * until CUPS has finished them. HostCups drives it through its IPrintService binder as the print spooler would (docs/PRINTING.md).
 */
public final class CupsPrintService extends PrintService {
    private final Handler main = new Handler(Looper.getMainLooper());

    @Override protected PrinterDiscoverySession onCreatePrinterDiscoverySession() {
        return new PrinterDiscoverySession() {
            @Override public void onStartPrinterDiscovery(List<PrinterId> priority) { addPrinters(printers(null)); }
            @Override public void onStopPrinterDiscovery() {}
            @Override public void onValidatePrinters(List<PrinterId> ids) {}
            @Override public void onStartPrinterStateTracking(PrinterId id) { addPrinters(printers(id.getLocalId())); }  // the same printer again: its state now
            @Override public void onStopPrinterStateTracking(PrinterId id) {}
            @Override public void onDestroy() {}
        };
    }

    /** The CUPS queues (or just `only`) as PrinterInfo with capabilities. */
    private List<PrinterInfo> printers(String only) {
        List<PrinterInfo> list = new ArrayList<>();
        for (String line : HostCups.run("lpstat", "-p").split("\n")) {
            Matcher m = Pattern.compile("^printer (\\S+) (.*)$").matcher(line);
            if (!m.matches() || (only != null && !only.equals(m.group(1)))) continue;
            String rest = m.group(2);
            int status = rest.startsWith("disabled") ? PrinterInfo.STATUS_UNAVAILABLE : rest.startsWith("now printing") ? PrinterInfo.STATUS_BUSY : PrinterInfo.STATUS_IDLE;
            PrinterId id = generatePrinterId(m.group(1));
            list.add(new PrinterInfo.Builder(id, m.group(1), status).setDescription(rest.trim()).setCapabilities(capabilities(id)).build());
        }
        return list;
    }

    private static PrinterCapabilitiesInfo capabilities(PrinterId id) {
        PrinterCapabilitiesInfo.Builder b = new PrinterCapabilitiesInfo.Builder(id);
        boolean media = false, resolution = false;
        int colors = 0, duplex = 0;
        for (String line : HostCups.run("lpoptions", "-p", id.getLocalId(), "-l").split("\n")) {
            int colon = line.indexOf(':');
            if (colon < 0) continue;
            String key = line.substring(0, line.indexOf('/') < 0 ? colon : line.indexOf('/'));
            for (String value : line.substring(colon + 1).trim().split("\\s+")) {
                boolean def = value.startsWith("*");
                String v = def ? value.substring(1) : value;
                switch (key) {
                    case "PageSize" -> {
                        PrintAttributes.MediaSize size = switch (v) {
                            case "A4" -> PrintAttributes.MediaSize.ISO_A4; case "A3" -> PrintAttributes.MediaSize.ISO_A3; case "A5" -> PrintAttributes.MediaSize.ISO_A5;
                            case "Letter" -> PrintAttributes.MediaSize.NA_LETTER; case "Legal" -> PrintAttributes.MediaSize.NA_LEGAL; default -> null; };
                        if (size != null) { b.addMediaSize(size, def); media = true; }
                    }
                    case "Resolution" -> {
                        Matcher r = Pattern.compile("(\\d+)(?:x(\\d+))?dpi").matcher(v);
                        if (r.matches()) { int x = Integer.parseInt(r.group(1)), y = r.group(2) == null ? x : Integer.parseInt(r.group(2)); b.addResolution(new PrintAttributes.Resolution(v, v, x, y), def); resolution = true; }
                    }
                    case "ColorModel", "PrintoutMode", "print-color-mode" -> colors |= v.toLowerCase().contains("gray") || v.toLowerCase().contains("mono") ? PrintAttributes.COLOR_MODE_MONOCHROME : PrintAttributes.COLOR_MODE_COLOR;
                    case "Duplex" -> duplex |= v.equals("None") ? PrintAttributes.DUPLEX_MODE_NONE : v.contains("Tumble") && !v.contains("No") ? PrintAttributes.DUPLEX_MODE_SHORT_EDGE : PrintAttributes.DUPLEX_MODE_LONG_EDGE;
                    default -> {}
                }
            }
        }
        if (!media) b.addMediaSize(PrintAttributes.MediaSize.ISO_A4, true);
        if (!resolution) b.addResolution(new PrintAttributes.Resolution("300dpi", "300 dpi", 300, 300), true);
        if (colors == 0) colors = PrintAttributes.COLOR_MODE_COLOR | PrintAttributes.COLOR_MODE_MONOCHROME;
        b.setColorModes(colors, (colors & PrintAttributes.COLOR_MODE_COLOR) != 0 ? PrintAttributes.COLOR_MODE_COLOR : PrintAttributes.COLOR_MODE_MONOCHROME);
        b.setMinMargins(PrintAttributes.Margins.NO_MARGINS);
        if (duplex != 0) b.setDuplexModes(duplex | PrintAttributes.DUPLEX_MODE_NONE, PrintAttributes.DUPLEX_MODE_NONE);
        return b.build();
    }

    @Override protected void onPrintJobQueued(PrintJob job) {
        job.start();
        try {
            PrintDocument document = job.getDocument();
            File file = File.createTempFile("cups", ".pdf", getCacheDir());
            try (ParcelFileDescriptor data = document.getData(); InputStream in = new ParcelFileDescriptor.AutoCloseInputStream(data)) {
                Files.copy(in, file.toPath(), StandardCopyOption.REPLACE_EXISTING);
            }
            String printer = job.getInfo().getPrinterId().getLocalId();
            System.out.println("[apklayer] print: CUPS service got " + file.length() + " bytes for " + printer);
            String out = HostCups.run("lp", "-d", printer, "-t", String.valueOf(job.getInfo().getLabel()), file.getPath());
            Matcher m = Pattern.compile("request id is (\\S+)").matcher(out);
            if (!m.find()) { job.fail("lp: " + out.trim()); file.delete(); return; }
            String cupsId = m.group(1);
            job.setTag(cupsId);
            System.out.println("[apklayer] print: CUPS job " + cupsId + " queued on " + printer);
            Thread follow = new Thread(() -> {
                while (HostCups.run("lpstat", "-W", "not-completed", "-o", printer).contains(cupsId + " ")) {
                    try { Thread.sleep(300); } catch (InterruptedException e) { return; }
                }
                boolean done = HostCups.run("lpstat", "-W", "completed", "-o", printer).contains(cupsId + " ");
                file.delete();
                main.post(() -> { if (job.isCancelled()) return; if (done) job.complete(); else job.cancel(); });
            }, "cups-follow");
            follow.setDaemon(true);
            follow.start();
        } catch (Exception e) {
            job.fail(e.toString());
        }
    }

    @Override protected void onRequestCancelPrintJob(PrintJob job) {
        String tag = job.getTag();
        if (tag != null) HostCups.run("cancel", tag);
        job.cancel();
    }
}
