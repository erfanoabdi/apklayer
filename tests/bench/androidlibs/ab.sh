#!/bin/sh
# ab.sh BUILD_DIR FONT.ttf BASE_LIBS OTHER_LIBS [ROUNDS]: tests/bench/androidlibs with two directories of Android libraries, interleaved, pinned to one
# CPU ($CPU, 2); best of the rounds per workload. Results must be the same: the checksums are compared. BUILD_DIR: a Meson build (bionic_translation).
set -e
b=$(cd "$1" && pwd) font=$2 base=$3 other=$4 n=${5:-5}
t=$(mktemp -d "${TMPDIR:-/tmp}/apklayer-androidlibs.XXXXXX")
trap 'rm -rf "$t"' EXIT
gcc -O2 -w -shared -fPIC -nostdlib -U_FORTIFY_SOURCE -o "$t/libandroidlibs-bench.so" "$(dirname "$0")/androidlibs.c"
bt=$b/subprojects/bionic_translation
mkdir -p "$t/xdg/bionic_translation/cfg.d" && cp "$b/bridge/native/bionic_translation.cfg" "$t/xdg/bionic_translation/cfg.d/"
run() {
    LD_LIBRARY_PATH=$bt:$b/bridge/native:$b/bridge/ndk XDG_DATA_DIRS=$t/xdg taskset -c "${CPU:-2}" \
        "$b/bridge/native/btload" "$t:$1" libandroidlibs-bench.so --main "$font" 2> "$t/$2.err" | grep -v '^LOADED' >> "$t/$2"
    grep -E '^(sqlite|zlib|freetype|expat|inflated) ' "$t/$2.err" >> "$t/$2.sum" || { tail -5 "$t/$2.err" >&2; exit 1; }
}
i=0
while [ $i -lt "$n" ]; do run "$base" base; run "$other" other; i=$((i + 1)); done
cmp "$t/base.sum" "$t/other.sum" && echo "results equal"
awk 'FNR == 1 { file++ } { v = $NF; $NF = ""; k = $0; if (!((file, k) in m) || v < m[file, k]) m[file, k] = v; if (file == 1 && !(k in seen)) { seen[k] = 1; order[++c] = k } }
    END { for (i = 1; i <= c; i++) { k = order[i]; printf "%-18s base %9.3f ms  other %9.3f ms  %+6.1f %%\n", k, m[1, k], m[2, k], (m[2, k] / m[1, k] - 1) * 100 } }' "$t/base" "$t/other"
