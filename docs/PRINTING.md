# Printing

Apps print as on Android: `PrintManager.print(name, PrintDocumentAdapter, attrs)`, `WebView.createPrintDocumentAdapter`, androidx `PrintHelper`
(all end in `PrintManager.print`). There is no print spooler service on the host; the job runs in the app's JVM.

- `ShadowHostPrintManager` replaces `PrintManager.print`, `getPrintJob(s)`, `cancelPrintJob` and the job state listeners; the `print` service
  exists as Robolectric's fake binder only so that `getSystemService("print")` is not null.
- `HostPrint` drives the adapter through the framework's own `PrintManager$PrintDocumentAdapterDelegate` (so threading, `CancellationSignal`
  and the adapter's callbacks are the real ones): `onStart`, `onLayout` (attributes: the app's, with A4 or Letter for a US locale, 300 dpi, colour,
  no margins, one side where it named none), `onWrite` (all pages, into a temp PDF in the app's cache directory), `onFinish`.
- States follow `PrintJobInfo`: STARTED while the adapter runs and the desktop dialog is open, then COMPLETED, FAILED or CANCELED. They reach
  `PrintJob.isCompleted()/isCancelled()/getInfo()` and `PrintManager.PrintJobStateChangeListener`s. `PrintJob.cancel()` cancels the adapter's
  layout/write signal and ends the job CANCELED.
- The finished PDF goes to the desktop through `bridge/portal/print.py`: the `org.freedesktop.portal.Print` portal (PreparePrint dialog, then
  Print with the PDF's fd), else `lp` (CUPS default printer), else `xdg-open` of a copy in `~/.cache/apklayer/print/`. Closing the portal dialog is
  CANCELED. In the per-app sandbox the helper runs through `apklayer portal helper print.py`.
- Tests: `APKLAYER_PRINT_SINK=<dir or file>` makes the host write the PDF there instead (no dialog). Group `print` (`tests/vm/print.sh`,
  app `tests/apps/hello-print`) asserts `%PDF` and the page count.

- Desktop hand-off, proven by group `print-desktop` (`tests/vm/print-desktop.sh`; needs `cups`, `printer-driver-cups-pdf` (queue `PDF`, output `~/PDF`), PyGObject,
  poppler-utils): print.py by `lp`, by the Print portal (against `tests/vm/print-portal-mock.py` on a private bus: the real GNOME dialog cannot be answered headless; the
  real portal's dialog is opened and closed from the backend -> `cancelled`), by `apklayer portal helper print.py` (also `-`: the PDF on stdin), and from the app itself
  (also with `APKLAYER_SANDBOX=1`: a sandboxed JVM's cache path is not the user's, so HostPrint sends the PDF on the helper's stdin). `lp` uses CUPS' default printer:
  a desktop with a real default printer prints there (the tests set `PRINTER=PDF`).
- `APKLAYER_PRINTER=<CUPS queue>`: no dialog; the job goes through `CupsPrintService` (the framework's own `android.printservice.PrintService`, driven through its
  IPrintService binder by `HostCups` as the spooler would): printers from `lpstat -p`, capabilities from `lpoptions -p X -l`, state idle/busy/unavailable, a job queued
  with `lp` and followed with `lpstat` to COMPLETED. Apps reach the discovery through the hidden `PrintManager.createPrinterDiscoverySession()` (the framework's
  PrinterDiscoverySession over that service).
- `Intent.ACTION_PRINT` (`android.intent.action.PRINT`, not in the SDK's android.jar): handled by `org.apklayer.print` (`tests/apps/apklayer-print-handler`: a PDF through a
  PrintDocumentAdapter, an image through androidx PrintHelper); it returns RESULT_OK when the job completed. androidx `PrintHelper` works (UNKNOWN_PORTRAIT/LANDSCAPE media
  sizes, which PrintHelper asks for, become A4/Letter as the print dialog would choose). `PdfRenderer` runs on poppler (`ShadowHostPdfProcessor`: the framework's pdfclient
  library is not in the runtime). Group `print2` (`tests/vm/print2.sh`, app `tests/apps/hello-print2`) checks all of it to a sink and to CUPS.
- `window.print()` in the WebView starts no job (the WebView has no print hook for it, as upstream); the supported pattern, a JavaScript bridge that prints
  `createPrintDocumentAdapter`, works (print2).
