#!/bin/sh
# path-bench.sh BENCH PRELOAD [N]: the path layer's cost per call (tests/native/path-bench.c), raw and under the preload as an app process (own data set).
# BENCH and PRELOAD: the built path-bench and libapklayer-preload.so (b/tests/native/path-bench, b/bridge/native/libapklayer-preload.so).
set -e
bench=$1 preload=$2 n=${3:-200000}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/apklayer-path-bench.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
root=$tmp/apklayer/bench/app-data/bench.pkg
mkdir -p "$root/app/files" "$root/device" "$tmp/data" "$tmp/storage/emulated/0"
echo "== raw"
"$bench" "$root/app" - "$n"
echo "== preload, app process"
env LD_PRELOAD="$preload" APKLAYER_OWN_DATA="bench.pkg:10123:$root" APKLAYER_DATA="$tmp/data" APKLAYER_STORAGE="$tmp/storage" \
    APKLAYER_ANDROID_ROOT="$(dirname "$0")/../../bridge/native/android-root" "$bench" "$root/app" /data/user/0/bench.pkg "$n"
