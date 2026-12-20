package apklayer.host;

import android.content.Context;
import android.content.Intent;
import android.os.ParcelFileDescriptor;
import android.print.IPrintManager;
import android.print.IPrinterDiscoveryObserver;
import android.print.PageRange;
import android.print.PrintAttributes;
import android.print.PrintJobId;
import android.print.PrintJobInfo;
import android.print.PrinterDiscoverySession;
import android.print.PrinterId;
import android.printservice.IPrintService;
import android.printservice.IPrintServiceClient;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.lang.reflect.Proxy;
import java.nio.charset.StandardCharsets;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.function.BiConsumer;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * The print spooler's side towards CupsPrintService: binds the service (its IPrintService binder), gives it the client the framework gives a print
 * service (job info, job data, state changes, printers found), and hands PrintManager.createPrinterDiscoverySession the same service's printers.
 */
final class HostCups {
    private HostCups() {}

    private static CupsPrintService service;
    private static IPrintService binder;
    private static volatile IPrinterDiscoveryObserver observer;
    private static final java.util.Map<PrintJobId, Job> jobs = new java.util.concurrent.ConcurrentHashMap<>();

    private static final class Job {
        PrintJobInfo info;
        File pdf;
        BiConsumer<Integer, String> state;
    }

    /** A command's output (stdout and stderr), "" when it cannot run. */
    static String run(String... command) {
        try {
            Process p = new ProcessBuilder(command).redirectErrorStream(true).start();
            p.getOutputStream().close();
            String out = new String(p.getInputStream().readAllBytes(), StandardCharsets.UTF_8);
            p.waitFor();
            return out;
        } catch (Exception e) {
            return "";
        }
    }

    private static synchronized IPrintService bind(Context context) throws Exception {
        if (binder != null) return binder;
        service = new CupsPrintService();
        ReflectionHelpers.callInstanceMethod(service, "attachBaseContext", ClassParameter.from(Context.class, context.getApplicationContext() != null ? context.getApplicationContext() : context));
        binder = IPrintService.Stub.asInterface(service.onBind(new Intent()));
        binder.setClient((IPrintServiceClient) Proxy.newProxyInstance(IPrintServiceClient.class.getClassLoader(), new Class<?>[] {IPrintServiceClient.class}, (proxy, method, args) -> {
            switch (method.getName()) {
                case "getPrintJobInfos": return jobs.values().stream().map(j -> j.info).toList();
                case "getPrintJobInfo": { Job j = jobs.get((PrintJobId) args[1 - 1]); return j == null ? null : j.info; }
                case "setPrintJobState": {
                    Job j = jobs.get((PrintJobId) args[0]);
                    if (j == null) return false;
                    j.info.setState((Integer) args[1]);
                    j.state.accept((Integer) args[1], (String) args[2]);
                    return true;
                }
                case "setPrintJobTag": { Job j = jobs.get((PrintJobId) args[0]); if (j != null) j.info.setTag((String) args[1]); return j != null; }
                case "writePrintJobData": {  // into the pipe the service made: on a thread, a PDF is larger than the pipe
                    Job j = jobs.get((PrintJobId) args[1]);
                    ParcelFileDescriptor sink = ((ParcelFileDescriptor) args[0]).dup();  // PrintDocument.getData closes its own copy on return
                    Thread t = new Thread(() -> {
                        try (InputStream in = new FileInputStream(j.pdf); OutputStream out = new ParcelFileDescriptor.AutoCloseOutputStream(sink)) { in.transferTo(out); } catch (Exception ignored) {}
                    }, "cups-data");
                    t.setDaemon(true);
                    t.start();
                    return null;
                }
                case "onPrintersAdded": if (observer != null) observer.onPrintersAdded((android.content.pm.ParceledListSlice) args[0]); return null;
                case "onPrintersRemoved": if (observer != null) observer.onPrintersRemoved((android.content.pm.ParceledListSlice) args[0]); return null;
                default: return method.getReturnType() == boolean.class ? (Object) false : null;
            }
        }));
        return binder;
    }

    /** Queues the PDF on CUPS printer `printer` through the service and waits for its end: "printed cups ...", or why not. */
    static String submit(Context context, File pdf, String label, String printer, PrintAttributes attributes) {
        try {
            IPrintService b = bind(context);
            Job job = new Job();
            job.pdf = pdf;
            job.info = new PrintJobInfo();
            job.info.setId(new PrintJobId());
            job.info.setLabel(label);
            job.info.setPrinterId(new PrinterId(new android.content.ComponentName(context.getPackageName(), CupsPrintService.class.getName()), printer));
            job.info.setAttributes(attributes);
            job.info.setCopies(1);
            job.info.setPages(new PageRange[] {PageRange.ALL_PAGES});
            job.info.setState(PrintJobInfo.STATE_QUEUED);
            CountDownLatch ended = new CountDownLatch(1);
            String[] result = {"failed no end"};
            job.state = (state, why) -> {
                System.out.println("[apklayer] print: CUPS service state " + PrintJobInfo.stateToString(state) + (why == null ? "" : " (" + why + ")"));
                if (state == PrintJobInfo.STATE_COMPLETED) { result[0] = "printed cups " + printer + " " + job.info.getTag(); ended.countDown(); }
                else if (state == PrintJobInfo.STATE_FAILED) { result[0] = "failed " + why; ended.countDown(); }
                else if (state == PrintJobInfo.STATE_CANCELED) { result[0] = "cancelled by CUPS"; ended.countDown(); }
            };
            jobs.put(job.info.getId(), job);
            b.onPrintJobQueued(new PrintJobInfo(job.info));
            if (!ended.await(180, TimeUnit.SECONDS)) result[0] = "failed CUPS did not finish the job";
            jobs.remove(job.info.getId());
            return result[0];
        } catch (Exception e) {
            return "failed " + e;
        }
    }

    /** PrintManager.createPrinterDiscoverySession: the framework's PrinterDiscoverySession over this service (hidden API; apps reach it by reflection). */
    static PrinterDiscoverySession discoverySession(Context context) {
        IPrintManager manager = (IPrintManager) Proxy.newProxyInstance(IPrintManager.class.getClassLoader(), new Class<?>[] {IPrintManager.class}, (proxy, method, args) -> {
            IPrintService b = bind(context);
            switch (method.getName()) {
                case "createPrinterDiscoverySession": observer = (IPrinterDiscoveryObserver) args[0]; b.createPrinterDiscoverySession(); return null;
                case "startPrinterDiscovery": b.startPrinterDiscovery((List<PrinterId>) args[1]); return null;
                case "stopPrinterDiscovery": b.stopPrinterDiscovery(); return null;
                case "validatePrinters": b.validatePrinters((List<PrinterId>) args[0]); return null;
                case "startPrinterStateTracking": b.startPrinterStateTracking((PrinterId) args[0]); return null;
                case "stopPrinterStateTracking": b.stopPrinterStateTracking((PrinterId) args[0]); return null;
                case "destroyPrinterDiscoverySession": b.destroyPrinterDiscoverySession(); observer = null; return null;
                default: return method.getReturnType() == boolean.class ? (Object) false : method.getReturnType() == List.class ? List.of() : null;
            }
        });
        return ReflectionHelpers.callConstructor(PrinterDiscoverySession.class, ClassParameter.from(IPrintManager.class, manager), ClassParameter.from(Context.class, context), ClassParameter.from(int.class, 0));
    }
}
