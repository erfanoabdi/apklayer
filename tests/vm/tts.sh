#!/bin/bash
# tts.sh: hello.tts speaks two queued utterances through the system engine org.apklayer.tts (tests/apps/apklayer-tts-engine); the engine runs a fake
# speech-dispatcher client (the property apklayer.tts.speech) that records its arguments, so the callbacks and the requested text/rate/pitch are asserted without audio.
# On the VM, in the group's instance (tests/run tts): APKLAYER_INSTANCE, APKLY_STATE and the test apps installed by the runner.
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
work=$(mktemp -d); out=$work/run.out
cat > $work/spd-say <<E
#!/bin/bash
[ "\$1" = -L ] && { printf '          NAME   LANGUAGE   VARIANT\nEnglish (America)   en-us   none\nGerman   de   none\n'; exit 0; }
[ "\$1" = -S ] && exit 0
echo "\$@" >> $work/spoken
E
chmod +x $work/spd-say
trap 'rm -rf $work' EXIT
bin/apklayer stop >/dev/null 2>&1
bin/apklayer prop set apklayer.tts.speech $work/spd-say >/dev/null  # read by the engine, at the instance's start
bin/apklayer install --system .tests/apks/apklayer-tts-engine.apk 2>&1 | tail -3
APKLAYER_JOPTS="-Dapklayer.runms=40000 -Dapklayer.logcat=true" bin/apklayer run hello.tts > $out 2>&1 || true
bin/apklayer stop >/dev/null 2>&1
bin/apklayer prop unset apklayer.tts.speech >/dev/null 2>&1
grep -a "\[tts\]" $out; cat $work/spoken 2>/dev/null
status=0
want() { grep -aq -- "$1" $out || { echo "FAIL missing: $1"; status=1; }; }
want "init status=0"; want "engine=org.apklayer.tts"; want "voices=2"; want "\[tts\] onStart u1"; want "\[tts\] onDone u2"; want "\[tts\] DONE"
[ "$(grep -a "\[tts\] on" $out | tr -d '\n' | sed 's/\[tts\] //g')" = "onStart u1onDone u1onStart u2onDone u2" ] || { echo "FAIL callback order"; status=1; }
[ "$(cat $work/spoken 2>/dev/null)" = "$(printf -- '-w -l en -y English (America) -r 50 -p 20 -i 0 -- First sentence.\n-w -l en -y English (America) -r 50 -p 20 -i 0 -- Second sentence.')" ] || { echo "FAIL spoken arguments"; status=1; }
[ $status = 0 ] && echo "PASS tts: init, voices, two queued utterances in order, rate/pitch/text reached the sink"
exit $status
