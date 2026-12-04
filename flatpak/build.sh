#!/bin/sh
# build.sh <prebuilts> <out dir> [version]: the apklayer Flatpak of this machine's CPU, as a single-file bundle
# <out>/apklayer-<version>-<arch>.flatpak (docs/INSTALL.md "Flatpak"). <prebuilts>: a checkout of the prebuilts branch (joined here when split).
# Needs flatpak and flatpak-builder; the runtime, SDK and openjdk25 extension come from Flathub (--user).
set -eu
here=$(cd "$(dirname "$0")" && pwd)
P=$(cd "$1" && pwd)
mkdir -p "$2"
OUT=$(cd "$2" && pwd)
V=${3:-dev}
[ -z "$(find "$P" -name '*.part000' | head -1)" ] || sh "$P/join-parts.sh" "$P"
ln -sfn "$P" "$here/prebuilts"  # the manifest's prebuilts source
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
# The Maven jars come from Maven Central, which now and then rate-limits a CI runner (HTTP 429, release 0.5.9): up to 4 tries, a growing pause.
try=1
until flatpak-builder --user --install-deps-from=flathub --force-clean --disable-rofiles-fuse --state-dir="$OUT/state" --repo="$OUT/repo" \
    "$OUT/build" "$here/io.github.erfanoabdi.Apklayer.yml"; do
    [ "$try" -lt 4 ] || { echo "build.sh: flatpak-builder failed 4 times" >&2; exit 1; }
    echo "build.sh: flatpak-builder failed (try $try of 4), retrying" >&2
    sleep $((try * 90)); try=$((try + 1))
done
# bytehook needs the linker's .symtab (the manifest restores libdl_bio after stripping)
readelf -S "$OUT"/build/files/lib/apklayer/bionic_translation/b/libdl_bio.so.*.*.* | grep -q "\.symtab" || { echo "build.sh: libdl_bio lost its .symtab" >&2; exit 1; }
# the JNI shim must bind lazily (bridge/native/meson.build): with BIND_NOW no Android process starts, setup installs no system app
shim=$(mktemp -d "$OUT/shim.XXXXXX")
unzip -q "$OUT"/build/files/lib/apklayer/native/native-runtime.jar "native/linux/$(flatpak --default-arch)/libandroid_runtime.so" -d "$shim"
! readelf -d "$shim"/native/linux/*/libandroid_runtime.so | grep -q BIND_NOW || { echo "build.sh: libandroid_runtime.so is linked -z now" >&2; exit 1; }
rm -rf "$shim"
flatpak build-bundle --runtime-repo=https://dl.flathub.org/repo/flathub.flatpakrepo "$OUT/repo" \
    "$OUT/apklayer-$V-$(flatpak --default-arch).flatpak" io.github.erfanoabdi.Apklayer
rm -rf "$OUT/build"
