#!/bin/sh
# BTI landing pads in the hand-written asm entry points of libart.so (bridge/native/libart_jni.c, libart_symbols.c), proven on emulation:
# qemu-aarch64 -cpu max enforces BTI for a binary and libraries marked with the GNU property. The libart of the commit BEFORE the pads (1a9ce90d^)
# must die with SIGILL, the current one must run. Skips (exit 0) without an aarch64 host with qemu-user and gcc. usage: tests/native/bti-thunks.sh
set -eu
repo=$(cd "$(dirname "$0")/../.." && pwd)
[ "$(uname -m)" = aarch64 ] && command -v qemu-aarch64 >/dev/null && command -v gcc >/dev/null || { echo "skip: needs an aarch64 host with qemu-user (apt install qemu-user) and gcc"; exit 0; }
git -C "$repo" rev-parse -q --verify "${BTI_OLD_REF:-1a9ce90d^}^{commit}" >/dev/null 2>&1 || { echo "skip: the control needs the git history (a pushed tree copy has none)"; exit 0; }
w=$(mktemp -d /tmp/apklayer-bti-XXXXXX)
trap 'rm -rf "$w"' EXIT
cf="-O1 -mbranch-protection=standard -Wl,-z,force-bti"
# Ubuntu's crt1.o/crti.o carry no BTI pads (host _start and a library's _init would trap): the host is not force-bti, the libraries are built -nostartfiles
gcc -mbranch-protection=standard -o "$w/host" "$repo/tests/native/bti-thunks.c" -ldl
mkdir "$w/old" "$w/new"
for f in libart_jni.c libart_symbols.c art_jni_names.inc; do
    git -C "$repo" show "${BTI_OLD_REF:-1a9ce90d^}:bridge/native/$f" > "$w/old/$f"
    cp "$repo/bridge/native/$f" "$w/new/$f"
done
for v in old new; do gcc $cf -shared -nostartfiles -fPIC -o "$w/$v/libart.so" "$w/$v/libart_jni.c" "$w/$v/libart_symbols.c"; done
run() { qemu-aarch64 -cpu max "$w/host" "$w/$1/libart.so"; }
# control: BTI is really enforced (the old library must fail), else the check proves nothing
rc=0; run old >"$w/old.log" 2>&1 || rc=$?
if [ $rc -eq 0 ]; then echo "FAIL: old libart ran: qemu does not enforce BTI here"; exit 1; fi
echo "old libart (no pads): exit $rc, $(head -c 200 "$w/old.log" | tr '\n' ' ')"
run new
