#!/bin/bash
# tts.sh: hello.tts walks TextToSpeech through the system engine org.apklayer.tts (tests/apps/apklayer-tts-engine) and the REAL speech-dispatcher + espeak-ng
# (apt: speech-dispatcher espeak-ng). The daemon is the engine's own spawn on a private socket (property apklayer.tts.socket); parec records the default
# sink's monitor (a PipeWire null sink loses speech-dispatcher's END notification, so the real sink is tapped: run it while the VM plays nothing else),
# so the assertions are on real samples: speech is non-silent, stop and QUEUE_FLUSH silence it, onRangeStart marks arrive per word (SSIP index marks),
# synthesizeToFile writes a real WAV, languages/voices come from the daemon. tests/vm/tts-check.py reads the log and the recording.
# On the VM, in the group's instance (tests/run tts): APKLAYER_INSTANCE, APKLY_STATE and the test apps installed by the runner.
work=$(mktemp -d); out=$work/run.out
cap=
cleanup() {
    [ -z "$cap" ] || kill $cap 2>/dev/null
    bin/apklayer prop unset apklayer.tts.socket >/dev/null 2>&1
    # this run's own daemon (the private socket's directory is its runtime dir): by pid, never by name; other daemons of the VM's user stay
    pid=$(cat "$work/speech-dispatcher/pid/speech-dispatcher.pid" 2>/dev/null) && kill $pid 2>/dev/null
    rm -rf $work
}
trap cleanup EXIT
bin/apklayer stop >/dev/null 2>&1
# the runtime bundle's system-apps hold the engine (tools/release/runtime-bundle.sh, `apklayer setup`); a dev tree without that step installs the APK the runner built, as that step does
bin/apklayer install --system .tests/apks/apklayer-tts-engine.apk 2>&1 | tail -3
bin/apklayer prop set apklayer.tts.socket $work/speechd.sock >/dev/null  # a private daemon, spawned by the engine
t0=$(date +%s%3N)
parec -d @DEFAULT_MONITOR@ --format=s16le --rate=22050 --channels=1 > $work/cap.raw 2>/dev/null </dev/null &
cap=$!
APKLAYER_JOPTS="-Dapklayer.runms=100000 -Dapklayer.logcat=true" bin/apklayer run hello.tts > $out 2>&1 || true
bin/apklayer stop >/dev/null 2>&1
kill $cap; cap=
grep -a "\[tts\]" $out | cut -c1-150
python3 -I tests/vm/tts-check.py $out $work/cap.raw $t0
