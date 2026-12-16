#!/bin/bash
# NewPipe plays a media.ccc.de video (no YouTube 302) and its fullscreen button is tapped: screenshots and window dumps before and after land in
# $OUT (default ~/newpipe-fullscreen-out). Usage (in the caller's instance, like newpipe-media.sh): tests/vm/newpipe-fullscreen.sh [media.ccc.de URL]
cd "$(dirname "$0")/../.." || exit 1
pkg=org.schabi.newpipe; url=${1:-https://media.ccc.de/v/2026-11-20-makerfaire-in-lubeck-3f-21}; out=${OUT:-$HOME/newpipe-fullscreen-out}; mkdir -p "$out"
work=$(mktemp -d "${XDG_STATE_HOME:-$HOME/.local/state}/newpipe-fs.XXXXXX"); trap 'rm -rf "$work"' EXIT
inst=${APKLAYER_INSTANCE:-default}; [ "$inst" = default ] && inst=0
prefs="${XDG_DATA_HOME:-$HOME/.local/share}/apklayer/$inst/app-data/$pkg/app/shared_prefs/${pkg}_preferences.xml"
mkdir -p "$(dirname "$prefs")"
key='<string name="preferred_open_action_key">video_player</string>'  # a fresh data home: NewPipe's first start writes always_ask_player over a lone key, so the file is edited, not replaced (as newpipe-media.sh)
if [ ! -f "$prefs" ]; then printf '<?xml version="1.0" encoding="utf-8" standalone="yes" ?>\n<map>\n    %s\n</map>\n' "$key" > "$prefs"
elif grep -q 'name="preferred_open_action_key"' "$prefs"; then sed -i "s|<string name=\"preferred_open_action_key\">[^<]*</string>|$key|" "$prefs"
else sed -i "s|</map>|    $key\n</map>|" "$prefs"; fi
printf 'action=android.intent.action.VIEW\ndata=%s\ncomponent=org.schabi.newpipe.RouterActivity\n' "$url" > "$work/intent.properties"
APKLAYER_INTENT_FILE="$work/intent.properties" APKLAYER_JOPTS="-Dapklayer.logcat=true -Dapklayer.runms=${RUNMS:-120000}" bin/apklayer run $pkg > "$out/run.out" 2>&1 &
app=$!
bin/apklayer ui wait $pkg timeout=60000 > /dev/null 2>&1
sleep "${PLAYSECS:-25}"
bin/apklayer ui tap $pkg text=OK > /dev/null 2>&1  # NewPipe's "Keep Android Open" dialog
sleep 1
bin/apklayer ui tap $pkg id=surfaceView > /dev/null 2>&1  # shows the player's controls
sleep 2
bin/apklayer screenshot $pkg "$out/1-before.png" > /dev/null 2>&1
bin/apklayer ui dump $pkg -o "$out/1-before.xml" > /dev/null 2>&1
bin/apklayer ui tap $pkg id=screenRotationButton > "$out/tap.out" 2>&1
sleep "${AFTERSECS:-20}"  # the activity is recreated (rotation): a loaded VM takes seconds
bin/apklayer screenshot $pkg "$out/2-after.png" > /dev/null 2>&1
bin/apklayer ui dump $pkg -o "$out/2-after.xml" > /dev/null 2>&1
bin/apklayer ui tap $pkg id=surfaceView > /dev/null 2>&1  # controls again; the tablet layout's button toggles fullscreen in place
sleep 2
bin/apklayer ui tap $pkg id=screenRotationButton >> "$out/tap.out" 2>&1
sleep 8
bin/apklayer screenshot $pkg "$out/3-fullscreen.png" > /dev/null 2>&1
bin/apklayer ui dump $pkg -o "$out/3-fullscreen.xml" > /dev/null 2>&1
bin/apklayer stop > /dev/null 2>&1; wait $app
echo "out: $out"
