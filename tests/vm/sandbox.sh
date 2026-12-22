#!/bin/bash
# sandbox.sh: the per-app sandbox (APKLAYER_SANDBOX=1, cli/sandbox.cpp). hello.sandbox runs as its own uid with Android's groups and sees neither another
# app's data, the user's home nor the system's part of /data (keystore2's database); a file picked through apklayerd's picker (APKLAYER_PICKER) is readable,
# the one beside it is not; the hub's kernel caller uid is the app's uid; a launch's intent file from the user's home reaches it; GeoClue (a python-dbusmock one on a private system bus, so the
# host's desktop agent is not needed; python3-dbusmock) answers it through apklayerd; with `apklayer home-access` on it reads the home, a 0600 file in a 0700 folder and writes a file there (apklayerd's file broker), still not the
# other app's data; a GPU node the user may open but the app's uid may not (a seat-ACL card node) opens through the broker. Needs tools/host-setup/sandbox.sh once. On the VM, in the
# group's instance (tests/run sandbox).
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
export APKLAYER_SANDBOX=1
inst=${APKLAYER_INSTANCE:-default}; root=${XDG_DATA_HOME:-$HOME/.local/share}/apklayer/$([ "$inst" = default ] && echo 0 || echo "$inst")
out=$APKLY_STATE/sandbox.out home=$HOME/.apklayer-sandbox-test-$inst
other=$root/app-data/hello.other
mkdir -p "$other" "$home/private" && chmod 755 "$home" && chmod 700 "$home/private" && (umask 077; echo private > "$home/private/p.txt") && echo secret > "$other/secret.txt" && echo home > "$home/home.txt" && echo picked > "$home/picked.txt" && echo beside > "$home/notpicked.txt"
export APKLAYER_PICKER="echo $home/picked.txt"  # apklayerd's picker (it runs as the user); the app's own environment does not reach it
# apklayerd's GeoClue: the stand-in (geoclue2-mock.py). The real one's Start hangs where no desktop agent runs (a host at its greeter)
python3 -c 'import dbusmock' 2>/dev/null || { echo "FAIL: python3-dbusmock is not installed (sudo apt install python3-dbusmock)"; exit 1; }
read -r DBUS_SYSTEM_BUS_ADDRESS busd < <(dbus-daemon --session --fork --print-address=1 --print-pid=1 | paste -sd' ')
export DBUS_SYSTEM_BUS_ADDRESS
python3 -m dbusmock --system --template tests/vm/geoclue2-mock.py -p '{"latitude": 47.3769, "longitude": 8.5417, "accuracy": 6}' >/dev/null 2>&1 & mockpid=$!
trap 'bin/apklayer stop >/dev/null 2>&1; sh tests/vm/kill-instance.sh "$inst" "[a]pklayer daemon --on-demand"; kill $mockpid $busd 2>/dev/null' EXIT
gdbus wait --system --timeout 10 org.freedesktop.GeoClue2 || { echo "FAIL: no mock GeoClue"; exit 1; }
# an on-demand apklayerd keeps its first client's environment: one an earlier group in this instance started has no picker of the test's
bin/apklayer stop >/dev/null 2>&1; sh tests/vm/kill-instance.sh "$inst" "[a]pklayer daemon --on-demand"
bin/apklayer install .tests/apks/hello-sandbox.apk 2>&1 | grep -aq installed || { echo "install hello-sandbox failed"; exit 1; }
bin/apklayer stop >/dev/null 2>&1; bin/apklayer home-access hello.sandbox off >/dev/null
# a GPU node closed to "other" that the user opens (the seat's ACL, the video group): what NVIDIA's /dev/nvidia* can be (Debian: 0660 video)
gpu=; for n in /dev/dri/card* /dev/dri/renderD* /dev/nvidia*; do [ -c "$n" ] && [ -r "$n" ] && [ -w "$n" ] && [ $(( 0$(stat -c %a "$n") & 6 )) != 6 ] && { gpu=$n; break; }; done
jopts="-Dhello.other=$other -Dhello.home=$home/home.txt -Dhello.notpicked=$home/notpicked.txt -Dhello.gpu=$gpu -Dhello.private=$home/private/p.txt -Dhello.privdir=$home/private -Dhello.write=$home/written.txt"
# a launch's intent file lies where its writer put it (here in the home): the sandbox hands it into the app's view
printf 'action=hello.SANDBOX\nextra.hello.extra=fromfile\ncomponent=hello.sandbox.Main\n' > "$home/intent.properties"
APKLAYER_INTENT_FILE=$home/intent.properties APKLAYER_JOPTS="-Dapklayer.runms=60000 $jopts" bin/apklayer run hello.sandbox > "$out" 2>&1
grep -a "\[sandbox\]\|apklayer: " "$out"
uid=$(grep -a '^uid=' "${XDG_DATA_HOME:-$HOME/.local/share}/apklayer/apps/hello.sandbox/info.properties" | cut -d= -f2)
reg=$(grep -a "registered hello.sandbox " "$APKLY_STATE/hub.log" | tail -1); echo "hub: ${reg#*registered }"
# an android:isolatedProcess service: its own uid from 99000 (the hub's registration of it names the kernel's uid too)
isoreg=$(grep -a "registered hello.sandbox#hello.sandbox.IsolatedService " "$APKLY_STATE/hub.log" | tail -1); echo "hub isolated: ${isoreg#*registered }"
# GeoClue for a sandboxed process: through apklayerd, as the user (the buses know no app uid)
geo=$(bin/apklayer sandbox-exec hello.sandbox -- timeout 5 bin/apklayer portal helper geoclue.py 2>&1 | grep -a "^ready\|^location\|^unavailable\|refuses" | head -2); echo "geoclue: $geo"
consumed=1; [ -e "$home/intent.properties" ] && consumed=0
# the opt-in: the whole home, still not the other apps' data
bin/apklayer home-access hello.sandbox on
APKLAYER_JOPTS="-Dapklayer.runms=15000 $jopts" bin/apklayer run hello.sandbox > "$out.home" 2>&1
grep -a "\[sandbox\] \(home\|other\|private\|privdir\|write\|change\)" "$out.home"
written=$(stat -c %U "$home/written.txt" 2>/dev/null)
# the calls Java cannot make (tests/native/broker.c) as the app's uid, the path layer preloaded: times, xattrs, renameat2's flags, mkstemp, scandir in the 0700 folder
native=$(ls "$PWD"/inst/lib/apklayer/native/libapklayer-preload.so 2>/dev/null | head -1)
brk=$(APKLAYER_SANDBOX_PRELOAD=$native bin/apklayer sandbox-exec hello.sandbox -- "$PWD/b/tests/native/broker-test" "$home/private" 2>&1 | grep -a "^\[broker\]"); echo "$brk"
# a launch with an intent file takes the app's spare (prepared after the launch above): the file's text goes with it (cli/run.cpp)
printf 'action=hello.SANDBOX\nextra.hello.extra=fromspare\ncomponent=hello.sandbox.Main\n' > "$home/intent2.properties"
APKLAYER_INTENT_FILE=$home/intent2.properties APKLAYER_JOPTS="-Dapklayer.runms=10000 $jopts" bin/apklayer run hello.sandbox > "$out.spare" 2>&1
grep -a "\[sandbox\] intent" "$out.spare"
# the spare's own early output (its pid) heads a launch that took it (cli/spare.cpp copyEarlyOutput)
spared=$(grep -ac "^\[apklayer\] app spare pid=[0-9]*$" "$out.spare"); echo "spare launches: $spared"; consumed2=1; [ -e "$home/intent2.properties" ] && consumed2=0
bin/apklayer stop >/dev/null 2>&1
bin/apklayer uninstall hello.sandbox >/dev/null 2>&1; left=$(ls -d "$root/app-data/hello.sandbox" 2>/dev/null)
rm -rf "$home" "$other"
ok=1
# Android's groups (ProcessList): its own gid, cache and shared app gids, everybody (the kernel lists them in the order of their ids outside)
for want in "uid app=$uid os=$uid" "intent hello.SANDBOX extra=fromfile" "groups $uid $((uid + 10000)) $((uid + 40000)) 9997" "keystore denied" \
            "other denied" "home denied" "own read mine" "picked read picked" "notpicked denied"; do
    grep -aq "\[sandbox\] $want" "$out" || { echo "FAIL: no '[sandbox] $want'"; ok=0; }
done
[ $consumed = 1 ] || { echo "FAIL: the intent file was not consumed"; ok=0; }
# the isolated service: Process.myUid() is the kernel's uid, 99000 and up, isolated; it sees neither this app's files nor another app's; it binds back to the
# app, whose service sees that uid and PackageManager names the app's package for it
isouid=$(sed -n 's/.*\[sandbox\] iso uid=\(99[0-9][0-9][0-9]\) isolated=true os=\1$/\1/p' "$out" | head -1)
[ -n "$isouid" ] || { echo "FAIL: no '[sandbox] iso uid=99xxx isolated=true os=99xxx'"; ok=0; }
grep -aq "\[sandbox\] iso data denied" "$out" && grep -aq "\[sandbox\] iso other denied" "$out" || { echo "FAIL: the isolated process read the app's or another app's file"; ok=0; }
grep -aq "\[sandbox\] iso back uid=$isouid packages=\[hello.sandbox\] name=hello.sandbox" "$out" || { echo "FAIL: the app's service did not see the isolated caller as uid $isouid of hello.sandbox"; ok=0; }
echo "$isoreg" | grep -q " uid=$isouid kernel-uid=$isouid " || { echo "FAIL: the hub's caller uid of the isolated process is not $isouid"; ok=0; }
# Chromium's switch file is written only where a WebView provider is installed
[ ! -e "$root/data/local/tmp/webview-command-line" ] || grep -aq "\[sandbox\] webview read webview" "$out" || { echo "FAIL: no '[sandbox] webview read webview'"; ok=0; }
[ "$geo" = $'ready\nlocation 47.3769 8.5417 6.0' ] || { echo "FAIL: no GeoClue in the sandbox ($geo)"; ok=0; }
grep -aq "\[sandbox\] home read home" "$out.home" && grep -aq "\[sandbox\] other denied" "$out.home" || { echo "FAIL: home-access on: not the home, or the other app's data too"; ok=0; }
echo "$reg" | grep -q " uid=$uid kernel-uid=$uid " || { echo "FAIL: the hub's caller uid is not $uid"; ok=0; }
grep -aq "\[sandbox\] private read private" "$out.home" && grep -aq "\[sandbox\] privdir listed 1" "$out.home" && grep -aq "\[sandbox\] write ok" "$out.home" &&
    [ "$written" = "$(id -un)" ] || { echo "FAIL: home-access on: the broker did not read the private file, list its folder or write as the user ($written)"; ok=0; }
grep -aq "\[sandbox\] change mkdir=true write=true rename=true delete=true rmdir=true access=true" "$out.home" ||
    { echo "FAIL: home-access on: the broker did not mkdir, write, rename, delete or answer access in a 0700 folder"; ok=0; }
grep -aq "\[sandbox\] change2 chmod=ok symlink=true link=true" "$out.home" ||
    { echo "FAIL: home-access on: the broker did not chmod, symlink or link in a 0700 folder"; ok=0; }
for want in utimes utimensat futimens xattr-path xattr-list xattr-fd-remove renameat2-noreplace renameat2-exchange renameat2-new-name mkstemp mkdtemp scandir opendir-readdir; do
    echo "$brk" | grep -aq "^\[broker\] $want ok" || { echo "FAIL: home-access on: the broker call $want"; ok=0; }
done
grep -aq "\[sandbox\] intent hello.SANDBOX extra=fromspare" "$out.spare" && [ "$spared" -ge 1 ] && [ $consumed2 = 1 ] ||
    { echo "FAIL: the intent-file launch did not take the app spare with its intent ($spared)"; ok=0; }
grep -aq "\[sandbox\] private denied" "$out" || { echo "FAIL: home-access off: the private file was readable"; ok=0; }
[ -z "$gpu" ] || grep -aq "\[sandbox\] gpu opened" "$out" || { echo "FAIL: the GPU node $gpu did not open through the broker"; ok=0; }
[ -z "$left" ] || { echo "FAIL: uninstall left $left"; ok=0; }
[ $ok = 1 ] && echo "sandbox: PASS"
