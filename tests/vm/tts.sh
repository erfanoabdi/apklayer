#!/bin/bash
# tts.sh: hello.tts walks TextToSpeech through the system engine org.apklayer.tts (tests/apps/apklayer-tts-engine) and the REAL speech-dispatcher + espeak-ng
# (apt: speech-dispatcher espeak-ng). The daemon's audio goes to a PulseAudio/PipeWire null sink (PULSE_SINK, inherited by the daemon the engine starts); parec
# records its monitor, so the assertions are on real samples: speech is non-silent, stop and QUEUE_FLUSH silence it, onRangeStart marks arrive per word
# (SSIP index marks), synthesizeToFile writes a real WAV, languages/voices come from the daemon. tests/vm/tts-check.py reads the log and the recording.
# On the VM, in the group's instance (tests/run tts): APKLAYER_INSTANCE, APKLY_STATE and the test apps installed by the runner.
work=$(mktemp -d); out=$work/run.out
sink=apklayer_tts_$$
mod=$(pactl load-module module-null-sink sink_name=$sink) || { echo "FAIL no PulseAudio/PipeWire to make a null sink"; exit 1; }
cap=
cleanup() {
    [ -z "$cap" ] || kill $cap 2>/dev/null
    pid=$(cat "$XDG_RUNTIME_DIR/speech-dispatcher/pid/speechd.pid" 2>/dev/null) && kill $pid 2>/dev/null  # the instance's own daemon (its XDG_RUNTIME_DIR)
    pactl unload-module $mod; rm -rf $work
}
trap cleanup EXIT
bin/apklayer stop >/dev/null 2>&1
# the runtime bundle's system-apps hold the engine (tools/release/runtime-bundle.sh, `apklayer setup`); a dev tree without that step gets the APK the runner built
bin/apklayer list 2>/dev/null | grep -q org.apklayer.tts || bin/apklayer install --system .tests/apks/apklayer-tts-engine.apk 2>&1 | tail -3
export PULSE_SINK=$sink
t0=$(date +%s%3N)
parec -d $sink.monitor --format=s16le --rate=22050 --channels=1 > $work/cap.raw 2>/dev/null </dev/null &
cap=$!
APKLAYER_JOPTS="-Dapklayer.runms=100000 -Dapklayer.logcat=true" bin/apklayer run hello.tts > $out 2>&1 || true
bin/apklayer stop >/dev/null 2>&1
kill $cap; cap=
grep -a "\[tts\]" $out | cut -c1-150
python3 -I tests/vm/tts-check.py $out $work/cap.raw $t0
