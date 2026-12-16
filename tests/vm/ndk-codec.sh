#!/bin/bash
# The codec NDK from a native app (tests/apps/hello-ndk-codec): an extractor on the app's own data source (AMediaExtractor_setDataSourceCustom), H.264 into byte buffers and an AImageReader.
: "${APKLY_STATE:=${XDG_STATE_HOME:-$HOME/.local/state}/apklayer/${APKLAYER_INSTANCE:-default}}"
out=$APKLY_STATE/ndk-codec.out
bin/apklayer stop >/dev/null 2>&1
trap 'bin/apklayer stop >/dev/null 2>&1' EXIT
APKLAYER_JOPTS="-Dapklayer.runms=40000" bin/apklayer run hello.ndkcodec > $out 2>&1 || true
grep -a "\[ndkcodec\]" $out
grep -aq "\[ndkcodec\] bytes PASS.*custom source tracks [1-9]" $out && grep -aq "\[ndkcodec\] images PASS" $out || { tail -20 $out; exit 1; }
