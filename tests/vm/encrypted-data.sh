#!/bin/bash
# encrypted-data.sh: `apklayer encrypt` (cli/encrypt.cpp, docs/ENCRYPTED-DATA.md) on the group's instance with hello-files writing a marker (-Dhello.marker) into
# its data and external files dirs. Needs gocryptfs and fuse3 on the host. In the group's instance (tests/run encrypted-data): APKLAYER_INSTANCE.
n=${APKLAYER_INSTANCE:-default}; [ $n != default ] || n=0
root=${XDG_DATA_HOME:-$HOME/.local/share}/apklayer/$n
pass="correct horse $$" M=ENCMARKER-$$-secret P=PLAINBEFORE-$$-secret
out=${APKLY_STATE:-/tmp}/encrypted-data.out
bin/apklayer stop >/dev/null 2>&1
fail() { echo "FAIL: $*"; bin/apklayer stop >/dev/null 2>&1; fusermount3 -u $root/.enc/plain 2>/dev/null; exit 1; }
say() { echo "PASS: $*"; }
app() { APKLAYER_JOPTS="-Dapklayer.runms=60000 -Dhello.marker=$1" bin/apklayer run hello.files > $out 2>&1; bin/apklayer stop >/dev/null 2>&1; }
enc() { printf '%s\n' "$pass" | bin/apklayer encrypt "$@"; }

app $P; grep -aq "\[files\] marker data=$P" $out || fail "the app did not write its data before encryption: $(tail -3 $out)"
enc enable >$out 2>&1 || fail "enable: $(cat $out)"
grep -q "$pass" $out && fail "the passphrase was printed"
[ "$(bin/apklayer encrypt status | head -1)" = "encryption: unlocked" ] || fail "status after enable"
[ -L $root/app-data ] && [ -d $root/app-data.plaintext ] || fail "enable did not link app-data and keep the plaintext"
find $root/app-data/ -name "$P.txt" | grep -q . || fail "existing data was not migrated"
say "enable migrated existing data and kept the old plaintext"
bin/apklayer encrypt remove-plaintext && [ ! -e $root/app-data.plaintext ] || fail "remove-plaintext"

app $M; grep -aq "\[files\] marker data=$M" $out && grep -aq "\[files\] marker external=$M" $out || fail "the app did not write its marker: $(tail -3 $out)"
grep -rqa "$M" $root/app-data/ || fail "marker not in the unlocked view"
say "app wrote its marker while unlocked"

bin/apklayer encrypt lock >/dev/null 2>&1 || fail "lock"
[ "$(bin/apklayer encrypt status | head -1)" = "encryption: locked" ] || fail "status after lock"
raw=$root/.enc/cipher
[ -n "$(find $raw -type f)" ] || fail "no ciphertext files"
grep -rqa "$M" $raw && fail "marker found in the raw backing directory"
grep -rqa "$P" $raw && fail "pre-enable marker found in the raw backing directory"
find $raw | grep -q "ENCMARKER\|hello.files" && fail "file names are readable in the backing directory"
[ -z "$(ls -A $root/.enc/plain)" ] || fail "plain view not empty while locked"
say "locked: marker text and file names are not in the backing directory"

out2=$(bin/apklayer run hello.files 2>&1); rc=$?
{ [ $rc != 0 ] && grep -q "locked" <<<"$out2"; } || fail "start was not refused while locked (rc=$rc): $out2"
say "start refused while locked"

echo "wrong passphrase" | bin/apklayer encrypt unlock >$out 2>&1 && fail "unlock with a wrong passphrase worked"
grep -q "wrong passphrase" $out || fail "no clear wrong-passphrase error: $(cat $out)"
[ "$(bin/apklayer encrypt status | head -1)" = "encryption: locked" ] || fail "status after wrong passphrase"
say "wrong passphrase refused"

enc unlock >/dev/null 2>&1 || fail "unlock"
find $root/app-data/ -name "$M.txt" | grep -q . || fail "marker file not visible after unlock"
app $M; grep -aq "\[files\] marker data=$M" $out && grep -aq "\[files\] marker external=$M" $out || fail "marker not read back: $(tail -3 $out)"
say "unlocked and the app read its marker back"

enc disable >$out 2>&1 || fail "disable: $(cat $out)"
[ ! -L $root/app-data ] && grep -rqa "$M" $root/app-data/ && [ "$(bin/apklayer encrypt status | head -1)" = "encryption: off" ] || fail "disable did not restore plain data"
say "disable restored plain data"
echo "encrypted-data PASS"
