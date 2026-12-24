#!/bin/bash
# nsc.sh: hello.nsc's default trust manager, taken in a content provider and in Application.onCreate, trusts the CA of its network_security_config and refuses
# another private CA, in its own process and in one without a window. In the group's instance (tests/run nsc).
cd "$(dirname "$0")/../.." || exit 1
state=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:?}
work=$(mktemp -d "${XDG_STATE_HOME:-$HOME/.local/state}/nsc.XXXXXX"); trap 'bin/apklayer stop >/dev/null 2>&1; rm -rf "$work"' EXIT
bin/apklayer stop >/dev/null 2>&1; rm -f "$state"/component-hello.nsc*
APKLAYER_JOPTS="-Dapklayer.runms=6000" bin/apklayer run hello.nsc > "$work/out" 2>&1 < /dev/null
cat "$state"/component-hello.nsc* >> "$work/out" 2>/dev/null
grep -a '^\[nsc\]' "$work/out" | sort -u
fail=0
for p in "main provider" "main onCreate" "main activity" "bg onCreate"; do
    if grep -aq "^\[nsc\] $p own=true other=false$" "$work/out"; then echo "PASS $p"; else echo "FAIL $p"; fail=1; fi
done
[ $fail = 0 ] || tail -20 "$work/out"
exit $fail
