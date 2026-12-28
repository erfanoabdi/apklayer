#!/bin/bash
# videoview.sh: hello.videoview plays a 3 s clip (left half red, right half green) in a real android.widget.VideoView from a file://, a content:// (provider
# with asset offset/length) and an android.resource:// URI. Checks per case: onPrepared, no onError, the position passes 1 s, onCompletion, and an app
# screenshot taken while the app holds the frame (HOLD) has red and green video pixels. In the group's instance (tests/run videoview).
cd "$(dirname "$0")/../.." || exit 1
work=$(mktemp -d "${XDG_STATE_HOME:-$HOME/.local/state}/videoview.XXXXXX"); trap 'rm -rf "$work"' EXIT
out=$work/run.out
APKLAYER_JOPTS="-Dapklayer.runms=90000" bin/apklayer run hello.videoview > "$out" 2>&1 < /dev/null &
app=$!
for c in file content resource; do
    for i in $(seq 300); do grep -aq "^\[videoview\] HOLD $c " "$out" && break; grep -aq '^\[videoview\] END' "$out" && break; sleep 0.2; done
    bin/apklayer screenshot hello.videoview "$work/$c.png" > "$work/$c.shot" 2>&1
done
for i in $(seq 300); do grep -aq '^\[videoview\] END' "$out" && break; sleep 0.2; done
bin/apklayer stop > /dev/null 2>&1
wait $app 2>/dev/null
grep -a '^\[videoview\]' "$out"
fail=0
check() { if [ "$2" = 1 ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }
for c in file content resource; do
    check "$c: onPrepared" "$(grep -aq "^\[videoview\] onPrepared $c duration=[1-9]" "$out" && echo 1)"
    check "$c: position passed 1 s" "$(grep -aq "^\[videoview\] HOLD $c pos=[1-9][0-9][0-9][0-9]" "$out" && echo 1)"
    check "$c: onCompletion" "$(grep -aq "^\[videoview\] onCompletion $c " "$out" && echo 1)"
    px=$(python3 - "$work/$c.png" <<'E'
import sys
from PIL import Image
red = green = 0
d = Image.open(sys.argv[1]).convert("RGB").tobytes()
for r, g, b in zip(d[0::3], d[1::3], d[2::3]):
    red += r > 150 and g < 90 and b < 90
    green += g > 130 and r < 110 and b < 110
print(red, green)
E
)
    set -- $px
    check "$c: frame drawn (red $1 px, green $2 px)" "$([ "${1:-0}" -gt 3000 ] && [ "${2:-0}" -gt 3000 ] && echo 1)"
done
# the decoder ran on the instance's GPU: the va plugin names the first render node's decoders plainly (vah264dec), the others' after their node
# (varenderD129h264dec). nvcodec, v4l2 and software decoders carry no node: printed, not judged.
decoders=$(grep -ah '\[codec\] decoder ' "${APKLY_STATE:-${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"/*.log | awk '{ for (i = 1; i < NF; i++) if ($i == "decoder") print $(i + 1) }' | sort -u)
node=$(bin/apklayer gpus 2>/dev/null | awk -F'\t' '$6 == "yes" { print $2 }')
first=$(ls /dev/dri/renderD* 2>/dev/null | head -1)
echo "  instance GPU $node, decoders: $(echo $decoders)"
on=1; [ -n "$decoders" ] || on=0
for d in $decoders; do
    case $d in
        varenderD*) case $d in va"$(basename "$node")"*) ;; *) on=0 ;; esac ;;
        va*) [ "$node" = "$first" ] || on=0 ;;
    esac
done
check "decoded on the instance's GPU" "$on"
check "no onError, no FAIL line" "$(grep -aq 'onError\|\] FAIL' "$out" || echo 1)"
check "PASS line" "$(grep -aq '^\[videoview\] PASS cases=3 errors=0' "$out" && echo 1)"
[ $fail = 0 ] || { d="${XDG_STATE_HOME:-$HOME/.local/state}/videoview-last"; rm -rf "$d"; cp -r "$work" "$d"; echo "  screenshots and log: $d"; }
exit $fail
