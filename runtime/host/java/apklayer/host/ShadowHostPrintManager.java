package apklayer.host;

import android.print.PrintAttributes;
import android.print.PrintDocumentAdapter;
import android.print.PrintJob;
import android.print.PrintJobId;
import android.print.PrintJobInfo;
import android.print.PrintManager;
import java.util.ArrayList;
import java.util.List;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/** PrintManager without a print spooler service: the jobs are HostPrint's. */
@Implements(value = PrintManager.class, isInAndroidSdk = false)
public class ShadowHostPrintManager {
    @RealObject private PrintManager real;

    @Implementation protected PrintJob print(String printJobName, PrintDocumentAdapter documentAdapter, PrintAttributes attributes) {
        return HostPrint.print(real, printJobName, documentAdapter, attributes);
    }

    @Implementation protected PrintJobInfo getPrintJobInfo(PrintJobId id) { return HostPrint.info(id); }

    @Implementation protected void cancelPrintJob(PrintJobId id) { HostPrint.cancel(id); }

    /** Hidden API: the framework's PrinterDiscoverySession over CupsPrintService's CUPS printers. */
    @Implementation protected android.print.PrinterDiscoverySession createPrinterDiscoverySession() {
        return HostCups.discoverySession(ReflectionHelpers.getField(real, "mContext"));
    }

    @Implementation protected void restartPrintJob(PrintJobId id) {}

    @Implementation protected PrintJob getPrintJob(PrintJobId id) {
        PrintJobInfo info = HostPrint.info(id);
        return info == null ? null : wrap(info);
    }

    @Implementation protected List<PrintJob> getPrintJobs() {
        List<PrintJob> jobs = new ArrayList<>();
        for (PrintJobInfo info : HostPrint.all()) jobs.add(wrap(info));
        return jobs;
    }

    @Implementation protected void addPrintJobStateChangeListener(PrintManager.PrintJobStateChangeListener listener) { HostPrint.listeners.add(listener); }

    @Implementation protected void removePrintJobStateChangeListener(PrintManager.PrintJobStateChangeListener listener) { HostPrint.listeners.remove(listener); }

    private PrintJob wrap(PrintJobInfo info) {
        return ReflectionHelpers.callConstructor(PrintJob.class, ClassParameter.from(PrintJobInfo.class, info), ClassParameter.from(PrintManager.class, real));
    }
}
