#!/bin/bash
# gapps.sh: Google's apps as a user gets them. `setup --gapps` (the manager's "Google Play" tile runs the same command) installs Services Framework,
# Play services, Play Store and the two sync adapters as system apps; then Play Store starts and stays up for 30 s, Play services' processes do
# not crash, and its "Sign in" opens Google's sign-in page (a WebView with its Next button). No account is signed in. Needs the WebView (group needs).
# On the VM, in the group's instance (tests/run gapps): APKLAYER_INSTANCE, APKLY_STATE (its logs). Downloads the zip of data/downloads.json on its
# first run in a data home (minutes); the apps stay installed there (a group of another tree is not affected: trees have their own data home).
cd "$(dirname "$0")/../.." || exit 1
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
vending=com.android.vending; signin="com.google.android.gms#com.google.android.gms.ui"  # the sign-in screens are Play services' own window process
fail() { echo "[gapps] FAIL $*"; bin/apklayer stop >/dev/null 2>&1; exit 1; }
bin/apklayer stop >/dev/null 2>&1
pkgs="com.google.android.gsf com.google.android.gms $vending com.google.android.syncadapters.contacts com.google.android.syncadapters.calendar"
for p in $pkgs; do bin/apklayer list --tsv | awk -F'\t' -v p=$p '$1 == p && $7 == "1" {ok = 1} END {exit !ok}' && continue
    bin/apklayer setup --gapps > "$APKLY_STATE/gapps-setup.out" 2>&1 || fail "setup --gapps: $(tail -3 "$APKLY_STATE/gapps-setup.out")"; break; done
for p in $pkgs; do bin/apklayer list --tsv | awk -F'\t' -v p=$p '$1 == p && $7 == "1" {ok = 1} END {exit !ok}' || fail "$p is not installed as a system app"; done
echo "[gapps] PASS installed: $pkgs"
bin/apklayer stop >/dev/null 2>&1  # the install says: restart the instance
APKLAYER_JOPTS="-Dapklayer.logcat=true -Dapklayer.runms=150000" bin/apklayer run $vending > "$APKLY_STATE/gapps-run.out" 2>&1 &
for try in 1 2 3 4 5 6; do bin/apklayer ui wait $vending timeout=30000 text="Sign in" > /dev/null 2>&1 && break; done  # a busy main thread answers late: asked again
bin/apklayer ui find $vending text="Sign in" > /dev/null 2>&1 || fail "Play Store shows no Sign in: $(grep -a -E 'FATAL|Fatal signal|Dying now' "$APKLY_STATE/gapps-run.out" | head -3)"
sleep 30  # Play Store and Play services run: no crash in their logs
crash() { grep -a -h -E 'FATAL EXCEPTION|Fatal signal|SIGILL|SIGSEGV|Dying now' "$APKLY_STATE"/app-com.android.vending.log "$APKLY_STATE"/app-com.google.android.gms*.log \
    "$APKLY_STATE"/component-com.google.android.gms*.log "$APKLY_STATE/gapps-run.out" 2>/dev/null | head -3; }
[ -z "$(crash)" ] || fail "crash: $(crash)"
bin/apklayer status | grep -q "^apps.*com.android.vending" || fail "Play Store is not running"
echo "[gapps] PASS Play Store up 30 s, no crash"
bin/apklayer ui tap $vending text="Sign in" > /dev/null 2>&1 || fail "tap Sign in"
for try in 1 2 3 4 5 6; do bin/apklayer ui wait "$signin" timeout=30000 text=Next > /dev/null 2>&1 && break; done
bin/apklayer ui dump "$signin" -o "$APKLY_STATE/gapps-signin.xml" > /dev/null 2>&1
grep -q 'class="android.webkit.WebView"' "$APKLY_STATE/gapps-signin.xml" 2>/dev/null && grep -q 'text="Next"' "$APKLY_STATE/gapps-signin.xml" || fail "no sign-in page (WebView with Next): $(grep -a 'MinuteMaid.*Timed' "$APKLY_STATE"/app-com.google.android.gms.ui.log | head -2)"
[ -z "$(crash)" ] || fail "crash: $(crash)"
bin/apklayer stop >/dev/null 2>&1
echo "[gapps] PASS sign-in page reached"
