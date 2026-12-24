#!/bin/bash
# density.sh: hello.density has the display's density before its window is configured (Application.attachBaseContext, a configuration copied there, onCreate),
# in its own process and in one without a window. In the group's instance (tests/run density).
cd "$(dirname "$0")/../.." || exit 1
cli=bin/apklayer
state=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:?}
work=$(mktemp -d "${XDG_STATE_HOME:-$HOME/.local/state}/density.XXXXXX"); trap '"$cli" stop >/dev/null 2>&1; rm -rf "$work"' EXIT
want=$(b/bridge/shell/apklayer-shell --display-info | sed -n 's/^density //p')
"$cli" stop >/dev/null 2>&1; rm -f "${XDG_DATA_HOME:-$HOME/.local/share}/apklayer/$APKLAYER_INSTANCE/display.prop"  # as an instance's first launch: the stack finds the density
fail=0
check() { if [ "$2" = 1 ]; then echo "PASS $1"; else echo "FAIL $1"; fail=1; fi; }
for run in first second; do  # the second may start from the spare
    rm -f "$state"/component-hello.density*
    APKLAYER_JOPTS="-Dapklayer.runms=6000" "$cli" run hello.density > "$work/$run" 2>&1 < /dev/null
    cat "$state"/component-hello.density* >> "$work/$run" 2>/dev/null
    grep -a '^\[density\]' "$work/$run" | sort -u
    for p in "main onCreate" "bg onCreate"; do
        [ "$run $p" = "second bg onCreate" ] && continue  # its process still runs since the first
        check "$run run, $p: density $want" "$(grep -aq "^\[density\] $p attach=$want copied=$want now=$want$" "$work/$run" && echo 1)"
    done
done
[ $fail = 0 ] || { tail -20 "$work/second"; }
exit $fail
