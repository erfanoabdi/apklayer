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

Not covered: `Intent.ACTION_PRINT` has no handler activity, printer discovery (`createPrinterDiscoverySession`) and print services
(`PrintService`) do not exist; a real portal dialog cannot be verified headless (written from the portal's documented API).
