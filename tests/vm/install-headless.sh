#!/bin/sh
# `apklayer install` where no compositor runs (ssh, CI): the services start without the display ones and the app installs.
cd "$(dirname "$0")/../.." || exit 1
dir=$(mktemp -d /tmp/apklayer-headless.XXXXXX) && chmod 700 "$dir" || exit 1
nodisplay() { env -u WAYLAND_DISPLAY -u DISPLAY -u DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR="$dir" bin/apklayer "$@"; }
nodisplay stop >/dev/null 2>&1
out=$(nodisplay install build/hello-input.apk 2>&1); rc=$?
[ -f "$dir/apklayer/shell.sock" ] && echo "FAIL a window shell started" && rc=1
nodisplay stop >/dev/null 2>&1
rm -rf "$dir"
if [ $rc = 0 ] && echo "$out" | grep -q '^apklayer: installed hello.input'; then echo "PASS install without a compositor"; else echo "$out" | tail -15; echo FAIL; exit 1; fi
