#!/bin/sh
# audio-probe.sh <build dir>: the PipeWire backend's probe (no sound is played): 20 on a daemon with an audio output, 5 on one without any. Run on a PipeWire desktop.
set -e
lib=$(realpath "$1/bridge/hals/audio/libapklayer-audio-pipewire.so") dir=$(mktemp -d)
probe() { python3 -c 'import ctypes, sys; print(ctypes.CDLL(sys.argv[1]).apklayer_audio_probe())' "$lib"; }
desktop=$(probe)
PIPEWIRE_RUNTIME_DIR=$dir XDG_RUNTIME_DIR=$dir pipewire >/dev/null 2>&1 &
pid=$!
trap 'kill $pid; wait $pid 2>/dev/null; rm -rf "$dir"' EXIT
for i in 1 2 3 4 5 6 7 8 9 10; do [ -S $dir/pipewire-0 ] && break; sleep 0.2; done
bare=$(PIPEWIRE_RUNTIME_DIR=$dir probe)
echo "desktop=$desktop bare=$bare"
[ "$desktop" = 20 ] && [ "$bare" = 5 ] && echo PASS || { echo FAIL; exit 1; }
