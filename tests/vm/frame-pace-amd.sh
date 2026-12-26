#!/bin/sh
# frame-pace-amd: what FramePace.h (aosp/hals/graphics) does on a real AMD GPU that a game fills: framegen-load.py's bound-long and game40, old against paced, at most
# 10 s of load each. ASK THE OWNER FIRST: such loads made mp100's Vega reset its compute ring, which also hits the desktop. The kernel log is read after every run
# (as the owner's user: needs the journal), and the first "ring ... timeout" ends the script.
#   BUILD=<meson build dir> tests/vm/frame-pace-amd.sh
set -u
cd "$(dirname "$0")/../.."
resets() { journalctl -k -b --no-pager 2>/dev/null | grep -c 'ring .*timeout'; }
journalctl -k -b -n 1 --no-pager >/dev/null 2>&1 || { echo "FAIL no access to the kernel log: a reset would go unseen"; exit 1; }
[ "$(journalctl -k -b --no-pager 2>/dev/null | wc -l)" -gt 10 ] || { echo "FAIL the kernel log is empty for this user"; exit 1; }
was=$(resets)
run() {  # pace case
    if [ "$1" = none ]; then unset FG_PACE; else export FG_PACE=$1; fi
    echo "== pace $1, $2"
    python3 tests/vm/framegen-load.py --hz 60 --fg 2 --fps 60 --seconds 4 "$2" 2>&1 | tail -n 4
    now=$(resets)
    [ "$now" = "$was" ] || { echo "STOP: the kernel reset a GPU ring ($was -> $now)"; exit 1; }
}
run none bound-long
run auto bound-long
run none game40
run auto game40
run none bound-long
run auto bound-long
