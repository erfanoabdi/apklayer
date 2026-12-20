#!/bin/bash
# print-desktop.sh: a finished print job reaches the desktop's CUPS (a cups-pdf queue named PDF, package printer-driver-cups-pdf: its output is ~/PDF/<title>-job_N.pdf)
# through bridge/portal/print.py, on every path: lp (no desktop portal), the Print portal (a mock of org.freedesktop.portal.Print on a private bus, tests/vm/print-portal-mock.py:
# the real GNOME dialog cannot be answered headless), the helper as the CLI runs it for a sandboxed app (`apklayer portal helper print.py`), and from the Android app (hello.print
# with no sink: HostPrint runs the helper). The real portal's dialog is opened and closed from the backend (Request.Close) -> "cancelled". Needs cups, cups-pdf, PyGObject, qpdf-less: pdfinfo.
# lp's default printer on a desktop can be a real one: PRINTER=PDF everywhere here. In the group's instance (tests/run print-desktop).
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
export PRINTER=PDF
outdir=$HOME/PDF
status=0
pdf=/usr/share/cups/data/default-testpage.pdf
dead=unix:path=/nonexistent
mock=tests/vm/print-portal-mock.py

# result NAME GLOB PAGES: the cups-pdf output file appears (the queue writes it a moment after lp returns) and has PAGES pages
result() {
    local f
    for i in $(seq 80); do f=$(ls -t $outdir/$2 2>/dev/null | head -1); [ -n "$f" ] && break; sleep 0.25; done
    local pages=$(pdfinfo "$f" 2>/dev/null | awk '/^Pages:/ {print $2}')
    if [ -n "$f" ] && [ "$pages" = "$3" ]; then echo "[print-desktop] PASS $1: $(basename "$f"), $pages pages"; else echo "[print-desktop] FAIL $1: file '${f:-none}', pages '$pages' (want $3)"; status=1; fi
}
said() { if grep -aq "$2" "$3"; then echo "[print-desktop] PASS $1: $2"; else echo "[print-desktop] FAIL $1: no '$2' in $3"; status=1; fi; }
# on a private session bus: the mock portal, then the command
with_mock() { dbus-run-session -- sh -c "python3 $mock > $APKLY_STATE/mock.out 2>&1 & m=\$!; while ! grep -q ready $APKLY_STATE/mock.out; do :; done; $1; kill \$m"; }

lpstat -p PDF >/dev/null 2>&1 || { echo "[print-desktop] FAIL no CUPS queue PDF (apt install cups printer-driver-cups-pdf)"; exit 1; }
rm -f $outdir/PD-*.pdf
mkdir -p "$APKLY_STATE"

o=$(DBUS_SESSION_BUS_ADDRESS=$dead python3 bridge/portal/print.py $pdf PD-lp | tail -1)
[ "$o" = "printed lp" ] && result "print.py without a portal (lp)" 'PD-lp*.pdf' 1 || { echo "[print-desktop] FAIL print.py lp said '$o'"; status=1; }

o=$(with_mock "python3 bridge/portal/print.py $pdf PD-portal" | tail -1)
[ "$o" = "printed portal" ] && result "print.py through the Print portal (PreparePrint, Print with the fd)" 'PD-portal*.pdf' 1 || { echo "[print-desktop] FAIL print.py portal said '$o'"; status=1; }
said "mock portal saw both calls" "Print title=PD-portal bytes=" "$APKLY_STATE/mock.out"

o=$(DBUS_SESSION_BUS_ADDRESS=$dead bin/apklayer portal helper print.py $pdf PD-helperlp | tail -1)
[ "$o" = "printed lp" ] && result "apklayer portal helper print.py (lp)" 'PD-helperlp*.pdf' 1 || { echo "[print-desktop] FAIL helper lp said '$o'"; status=1; }
o=$(with_mock "bin/apklayer portal helper print.py $pdf PD-helperportal" | tail -1)
[ "$o" = "printed portal" ] && result "apklayer portal helper print.py (portal)" 'PD-helperportal*.pdf' 1 || { echo "[print-desktop] FAIL helper portal said '$o'"; status=1; }

o=$(DBUS_SESSION_BUS_ADDRESS=$dead bin/apklayer portal helper print.py - PD-stdin < $pdf | tail -1)
[ "$o" = "printed lp" ] && result "apklayer portal helper print.py - (the PDF on stdin, as a sandboxed app's JVM sends it)" 'PD-stdin*.pdf' 1 || { echo "[print-desktop] FAIL helper stdin said '$o'"; status=1; }

# the real desktop portal: its dialog opens; the backend closes it (as portal.sh does) -> the helper says cancelled
backends=$(gdbus call --session --dest org.freedesktop.DBus --object-path /org/freedesktop/DBus --method org.freedesktop.DBus.ListNames | grep -o "org\.freedesktop\.impl\.portal\.desktop\.[a-z]*")
python3 bridge/portal/print.py $pdf PD-real > "$APKLY_STATE/real.out" 2>&1 &
helper=$!
for i in $(seq 40); do
    kill -0 $helper 2>/dev/null || break
    for h in $(busctl --user tree org.freedesktop.portal.Desktop --list 2>/dev/null | grep "/request/.*apklayer"); do
        for b in $backends; do gdbus call --session --dest $b --object-path $h --method org.freedesktop.impl.portal.Request.Close >/dev/null 2>&1; done
    done
    sleep 0.5
done
kill $helper 2>/dev/null; wait $helper 2>/dev/null
said "the real portal's dialog closed by the backend" "cancelled" "$APKLY_STATE/real.out"

# from the Android app: no sink, HostPrint runs print.py: lp path, the portal path, and the helper as a sandboxed app's JVM calls it
bin/apklayer stop >/dev/null 2>&1
app() {  # app NAME ENV...: hello.print to the end, its log into $APKLY_STATE/app-NAME.out
    local name=$1; shift
    grep -aq -m1 '^\[print\] END' < <(env "$@" APKLAYER_JOPTS="-Dapklayer.runms=90000" bin/apklayer run hello.print 2>&1 | tee "$APKLY_STATE/app-$name.out")
    bin/apklayer stop >/dev/null 2>&1
}
rm -f $outdir/pdf-3pages*.pdf $outdir/webview*.pdf
app lp DBUS_SESSION_BUS_ADDRESS=$dead
said "app: hello.print job to the desktop" "desktop said 'printed lp'" "$APKLY_STATE/app-lp.out"
result "app: Android PrintDocumentAdapter job is a PDF in the cups-pdf output" 'pdf-3pages*.pdf' 3
result "app: the real WebView page too" 'webview*.pdf' 1
rm -f $outdir/pdf-3pages*.pdf $outdir/webview*.pdf
dbus-run-session -- bash -c "python3 $mock > $APKLY_STATE/mock.out 2>&1 & m=\$!; while ! grep -q ready $APKLY_STATE/mock.out; do :; done; \
    grep -aq -m1 '^\\[print\\] END' < <(APKLAYER_JOPTS=-Dapklayer.runms=90000 bin/apklayer run hello.print 2>&1 | tee $APKLY_STATE/app-portal.out); bin/apklayer stop >/dev/null 2>&1; kill \$m" 2>/dev/null
said "app: hello.print job through the Print portal" "desktop said 'printed portal'" "$APKLY_STATE/app-portal.out"
result "app: portal path, PDF in the cups-pdf output" 'pdf-3pages*.pdf' 3
rm -f $outdir/pdf-3pages*.pdf $outdir/webview*.pdf
if sh tests/vm/sandbox-ready.sh; then
    app sandbox APKLAYER_SANDBOX=1 DBUS_SESSION_BUS_ADDRESS=$dead
    said "app (sandboxed route): the CLI's portal helper" "desktop said 'printed lp'" "$APKLY_STATE/app-sandbox.out"
    result "app (sandboxed route): PDF in the cups-pdf output" 'pdf-3pages*.pdf' 3
else echo "[print-desktop] SKIP sandboxed route (needs tools/host-setup/sandbox.sh once)"; fi
rm -f $outdir/PD-*.pdf $outdir/pdf-3pages*.pdf $outdir/webview*.pdf
exit $status
