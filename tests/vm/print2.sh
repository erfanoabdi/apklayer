#!/bin/bash
# print2.sh: hello.print2 (tests/apps/hello-print2) with the ACTION_PRINT handler org.apklayer.print (tests/apps/apklayer-print-handler): twice, once with APKLAYER_PRINT_SINK (the
# PDFs land in a folder) and once with APKLAYER_PRINTER=PDF (CupsPrintService queues each job on the cups-pdf CUPS queue and follows it to COMPLETED; the PDFs land in ~/PDF).
# Every [print2] line must PASS. In the group's instance (tests/run print2).
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
sink=$APKLY_STATE/print2-sink
mkdir -p "$sink"; rm -f "$sink"/*.pdf
status=0
bin/apklayer install .tests/apks/apklayer-print-handler.apk 2>&1 | grep -aq installed || { echo "install apklayer-print-handler failed"; exit 1; }
run() {  # run NAME ENV...
    local name=$1; shift
    bin/apklayer stop >/dev/null 2>&1
    grep -aq -m1 '^\[print2\] END' < <(env "$@" APKLAYER_JOPTS="-Dapklayer.runms=120000" bin/apklayer run hello.print2 2>&1 | tee "$APKLY_STATE/print2-$name.out")
    bin/apklayer stop >/dev/null 2>&1
    grep -a '^\[print2\]\|^\[printh\]\|apklayer\] print:' "$APKLY_STATE/print2-$name.out"
    if grep -aq '^\[print2\] FAIL' "$APKLY_STATE/print2-$name.out" || ! grep -aq '^\[print2\] PASS summary' "$APKLY_STATE/print2-$name.out"; then echo "[print2-$name] FAIL"; status=1; else echo "[print2-$name] PASS all"; fi
}
run sink APKLAYER_PRINT_SINK="$sink"
for f in input-2p.pdf input.png bitmap-job renderer-job winprint; do
    n=$(ls "$sink" | grep -c "^$f.*\.pdf$")
    if [ "$n" -ge 1 ] && head -c4 "$sink"/$f*.pdf | grep -aq '%PDF'; then echo "[print2-sink] PASS $f -> PDF in the sink"; else echo "[print2-sink] FAIL $f: no PDF in the sink ($(ls "$sink" | tr '\n' ' '))"; status=1; fi
done
lpstat -p PDF >/dev/null 2>&1 || { echo "[print2-cups] FAIL no CUPS queue PDF"; exit 1; }
rm -f $HOME/PDF/input*.pdf $HOME/PDF/bitmap-job*.pdf $HOME/PDF/renderer-job*.pdf $HOME/PDF/winprint*.pdf
run cups APKLAYER_PRINTER=PDF
for f in input-2p input-job bitmap-job renderer-job winprint; do
    for i in $(seq 40); do ls $HOME/PDF/$f*.pdf >/dev/null 2>&1 && break; sleep 0.25; done
    if ls $HOME/PDF/$f*.pdf >/dev/null 2>&1; then echo "[print2-cups] PASS $f: $(ls $HOME/PDF/$f*.pdf | head -1 | xargs basename), $(pdfinfo $(ls $HOME/PDF/$f*.pdf | head -1) | awk '/^Pages:/ {print $2}') pages"; else echo "[print2-cups] FAIL $f: no PDF in ~/PDF"; status=1; fi
done
grep -aq 'CUPS service state STATE_COMPLETED' "$APKLY_STATE/print2-cups.out" && echo "[print2-cups] PASS job state COMPLETED came from CUPS (lpstat), through the print service" || { echo "[print2-cups] FAIL no CUPS COMPLETED state"; status=1; }
rm -f $HOME/PDF/input*.pdf $HOME/PDF/bitmap-job*.pdf $HOME/PDF/renderer-job*.pdf $HOME/PDF/winprint*.pdf "$sink"/*.pdf
exit $status
