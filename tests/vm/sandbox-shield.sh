#!/bin/bash
# sandbox-shield.sh: hostile broker requests and print-helper calls of a sandboxed app, against throwaway data and state dirs under $t (never the real ones): apklayer's own folders and the
# folders above them stay put (tests/vm/sandbox-shield.py), `portal helper print.py` takes stdin only, atspi.py the caller's own package only and bluez.py not at all. lp
# is a fake. Start-up files are read-only to it (a second phase with a throwaway HOME in /tmp: never the user's own). STORE=1: the data dir is a link. CHAIN=1: the data dir
# behind two links. Group sandbox.
inst=${APKLAYER_INSTANCE:-default}; t=$PWD/.shield-$inst
rm -rf "$t"; mkdir -p "$t/bin" "$t/.local/share" "$t/.local/state"
printf '#!/bin/sh\nshift 2; { echo "lp: $1"; cat "$1"; echo; } >> %s/lp.log\n' "$t" > "$t/bin/lp"; chmod +x "$t/bin/lp"
repo=$PWD apk=$PWD/.tests/apks/hello-sandbox.apk
bin/apklayer stop >/dev/null 2>&1; sh tests/vm/kill-instance.sh "$inst" "[a]pklayer daemon --on-demand"  # its environment has other data dirs
# a runtime dir the app's uid can reach, as /run/user is: tests/run's lies in the user's home, closed to it (0750) once HOME is the throwaway one
rt=$(mktemp -d /tmp/apklayer-shield-$inst.XXXXXX); export XDG_RUNTIME_DIR=$rt
export XDG_DATA_HOME=$t/.local/share XDG_STATE_HOME=$t/.local/state XDG_CACHE_HOME=$t/.cache APKLAYER_SANDBOX=1 PATH=$t/bin:$PATH DBUS_SESSION_BUS_ADDRESS=unix:path=/nonexistent
bin/apklayer install "$apk" 2>&1 | grep -aq installed || { echo "install hello-sandbox failed"; exit 1; }
mkdir -p "$t/.local/share/apklayer/$inst/app-data/hello.other"; echo secret > "$t/.local/share/apklayer/$inst/app-data/hello.other/secret.txt"
[ -z "${CHAIN:-}" ] || STORE=1
[ -z "${STORE:-}" ] || { mkdir "$t/store" && mv "$t/.local/share/apklayer" "$t/store/" && ln -s "$t/store/apklayer" "$t/.local/share/apklayer"; }
[ -z "${CHAIN:-}" ] || { ln -s "$t/store/apklayer" "$t/l1" && ln -sfn "$t/l1" "$t/.local/share/apklayer"; }
echo private-pdf > "$t/private.pdf"; chmod 600 "$t/private.pdf"
sx() { timeout 30 bin/apklayer sandbox-exec hello.sandbox -- "$@" 2>&1; }
bin/apklayer home-access hello.sandbox off >/dev/null
sx "$repo/bin/apklayer" portal helper print.py "$t/private.pdf" T | grep -a 'printed\|takes\|unavailable\|denied'
r=ok; grep -qs private-pdf "$t/lp.log" && r=leaked; [ $r = ok ] && echo "[shield] PASS print.py with a path: refused" || echo "[shield] FAIL print.py with a path: printed the user's file"
echo from-stdin | sx "$repo/bin/apklayer" portal helper print.py - T2 | grep -a 'printed\|takes\|unavailable\|denied'
grep -qs from-stdin "$t/lp.log" && echo "[shield] PASS print.py on stdin" || echo "[shield] FAIL print.py on stdin"
# (no bus here: a helper that does start fails on it, without the refusal)
a11y() { sx "$repo/bin/apklayer" portal helper atspi.py "$@" | grep -aq "takes the app's own package"; }
r=PASS; a11y hello.other && a11y --auto hello.other && a11y hello.sandbox hello.other || r=FAIL; echo "[shield] $r atspi.py for another app: refused" | tee "$t/a11y.log"
r=PASS; ! a11y hello.sandbox && ! a11y --auto hello.sandbox || r=FAIL; echo "[shield] $r atspi.py for its own package" | tee -a "$t/a11y.log"
r=PASS; sx "$repo/bin/apklayer" portal helper bluez.py < /dev/null | grep -aq "bluez.py is for the hub only" || r=FAIL; echo "[shield] $r bluez.py from an app: refused" | tee -a "$t/a11y.log"
bin/apklayer home-access hello.sandbox on >/dev/null
sx python3 - "$t" "$inst" < "$repo/tests/vm/sandbox-shield.py" | tee "$t/broker.log" | grep -a '^\[shield\]\|Error'
# start-up files: a file, a ~/.ssh, a link to a dotfiles target not there yet, and two links into a folder anyone may write; apklayerd anew with that HOME
h=$(mktemp -d /tmp/apklayer-startup-$inst.XXXXXX); chmod 755 "$h"
echo rc > "$h/.bashrc"; mkdir "$h/.ssh" "$h/dotfiles" "$h/open"; ln -s "$h/.bashrc" "$h/rclink"; ln -s "$h/dotfiles/zshrc" "$h/.zshrc"
echo rc > "$h/open/bashrc"; chmod 666 "$h/open/bashrc"; chmod 777 "$h/open"; ln -s "$h/open/bashrc" "$h/.bash_login"; ln -s "$h/open/profile" "$h/.bash_logout"
sh tests/vm/kill-instance.sh "$inst" "[a]pklayer daemon --on-demand"
sock=$XDG_RUNTIME_DIR/apklayer/apklayerd.sock; rm -f "$sock"
HOME=$h XDG_CONFIG_HOME=$h/xdg bin/apklayer daemon --on-demand </dev/null >"$t/daemon.log" 2>&1 & daemon=$!
for _ in $(seq 100); do [ -S "$sock" ] && break; sleep 0.05; done  # the view binds it only when it is there
HOME=$h XDG_CONFIG_HOME=$h/xdg sx python3 - "$h" "$inst" startup < "$repo/tests/vm/sandbox-shield.py" | tee "$t/startup.log" | grep -a '^\[shield\]\|Error'
kill $daemon 2>/dev/null; rm -rf "$h"
out=0; grep -aq '^\[shield\] PASS normal' "$t/broker.log" && grep -aq '^\[shield\] PASS write an ordinary' "$t/startup.log" && ! grep -aq '^\[shield\] FAIL' "$t/broker.log" "$t/startup.log" "$t/a11y.log" && grep -qs from-stdin "$t/lp.log" && ! grep -qs private-pdf "$t/lp.log" || out=1
bin/apklayer stop >/dev/null 2>&1; sh tests/vm/kill-instance.sh "$inst" "[a]pklayer daemon --on-demand"
rm -rf "$t" "$rt"
[ $out = 0 ] && echo "sandbox-shield: PASS" || echo "sandbox-shield: FAIL"
exit $out
