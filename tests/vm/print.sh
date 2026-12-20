#!/bin/bash
# print.sh: hello.print (tests/apps/hello-print) prints through PrintManager with APKLAYER_PRINT_SINK set (the host writes each job's PDF there instead of opening the desktop's
# print dialog); every [print] line must PASS and the PDFs must be real: %PDF header, 3 pages for the PDF adapter. In the group's instance (tests/run print).
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
sink=$APKLY_STATE/print-sink; out=$APKLY_STATE/print.out
mkdir -p "$sink"
grep -aq -m1 '^\[print\] END' < <(APKLAYER_PRINT_SINK="$sink" APKLAYER_JOPTS="-Dapklayer.runms=90000" bin/apklayer run hello.print 2>&1 | tee "$out")
bin/apklayer stop >/dev/null 2>&1
wait $! 2>/dev/null
grep -a '^\[print\]\|apklayer\] print:' "$out"
status=0
if grep -aq '^\[print\] FAIL' "$out" || ! grep -aq '^\[print\] PASS summary' "$out"; then grep -a 'Exception\|Error\|warning' "$out" | head -5; status=1; fi
python3 - "$sink" <<'PY' || status=1
import re, sys, pathlib
bad = 0
for name, pages in (('pdf-3pages.pdf', 3), ('webview.pdf', None)):
    f = pathlib.Path(sys.argv[1]) / name
    data = f.read_bytes() if f.exists() else b''
    n = len(re.findall(rb'/Type\s*/Page[^s]', data))
    ok = data.startswith(b'%PDF') and n >= 1 and (pages is None or n == pages)
    print('[print-sink] %s %s: %d bytes, %d pages' % ('PASS' if ok else 'FAIL', name, len(data), n)); bad += not ok
sys.exit(bad)
PY
rm -f "$sink"/*.pdf
exit $status
