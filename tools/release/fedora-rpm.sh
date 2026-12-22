#!/bin/sh
# fedora-rpm.sh <version> <prebuilts dir> <out dir>: the Fedora RPMs (apklayer, apklayer-devel; rpm/fedora/apklayer.spec) of this tree's HEAD for
# the Fedora release and CPU it runs on, the way .github/workflows/fedora.yml builds them (docs/RELEASES.md "The Fedora RPMs"). Run as root in a
# Fedora container (fedora:44, 45, rawhide): installs the BuildRequires with dnf, fetches Slint for the manager, joins the prebuilts' split files in
# place; the Meson build fetches bionic_translation and the pinned jars itself (network). The RPMs land in <out dir>.
set -eu
[ $# -eq 3 ] || { sed -n '2,5p' "$0" >&2; exit 2; }
version="${1#v}" P="$(cd "$2" && pwd)" out="$(mkdir -p "$3" && cd "$3" && pwd)"
cd "$(dirname "$0")/../.."
src="$(pwd)" top="$(mktemp -d)"
dnf -y -q install rpm-build dnf-plugins-core git tar
git config --global --add safe.directory "$src"
[ -z "$(find "$P" -name '*.part000' | head -1)" ] || sh "$P/join-parts.sh" "$P"
slint="${APKLAYER_SLINT:-$HOME/.cache/apklayer/slint}"
manager/fetch-slint.sh "$slint"
mkdir -p "$top/SOURCES"
git archive --prefix="apklayer-$version/" -o "$top/SOURCES/apklayer-$version.tar.gz" HEAD
set -- --define "_topdir $top" --define "apklayer_version $version" --define "apklayer_prebuilts $P" --define "apklayer_slint $slint" rpm/fedora/apklayer.spec
dnf -y -q builddep "$@"
rpmbuild -bb "$@"
cp "$top"/RPMS/*/apklayer-*"$version"-*.rpm "$out/"
rm -rf "$top"
ls -l "$out"/apklayer-*"$version"-*.rpm
