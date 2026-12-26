#!/bin/bash
# appprocess.sh: <application android:process=":launcher"> names the app's main process: its activity and its services (started and bound) share one
# process, and only the service with an android:process of its own gets a second one.
# startService returns before the service's onCreate, and a stop made right after it runs after it. In the group's instance (tests/run appprocess).
cd "$(dirname "$0")/../.." || exit 1
log="${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}"
rm -f "$log"/component-hello.appprocess*.log
out=$(APKLAYER_JOPTS="-Dapklayer.runms=8000" bin/apklayer run hello.appprocess 2>&1 < /dev/null)
bin/apklayer stop >/dev/null 2>&1
all=$(grep -a '^\[appprocess\]' <<< "$out"; grep -ah '^\[appprocess\]' "$log"/component-hello.appprocess*.log 2>/dev/null)
echo "$all"
pid() { sed -n "s/^\[appprocess\] $1 .*pid=//p;s/^\[appprocess\] $1 pid=//p" <<< "$all" | sort -u; }
main=$(pid activity)
if [ -n "$main" ] && [ "$(pid started)" = "$main" ] && [ "$(pid bound)" = "$main" ] && grep -q 'connected local=true' <<< "$all" \
    && grep -q 'start returned first=true stopped=true' <<< "$all" && grep -q 'brief create,start,destroy' <<< "$all" \
    && [ -n "$(pid other)" ] && [ "$(pid other)" != "$main" ] && [ "$(pid app | wc -l)" = 2 ]; then echo PASS; else echo FAIL; tail -20 <<< "$out"; exit 1; fi
