#!/bin/bash
# arch-pkg.sh <version> <prebuilts dir> <out dir>: the Arch Linux package of this machine's CPU (arch/PKGBUILD), the way .github/workflows/arch.yml
# builds it (docs/RELEASES.md "The Arch package"). Run in the source tree on Arch: as root (a container) it installs the dependencies with pacman
# and builds as a user `builder` (makepkg refuses root); as a user, makepkg -s asks sudo for them. Fetches Slint for the manager; the Meson build
# fetches bionic_translation and the pinned jars itself (network). Then checks that every shared library the package links to is owned by a
# package in depends. The package lands in <out dir>.
set -euo pipefail
[ $# -eq 3 ] || { sed -n '2,6p' "$0" >&2; exit 2; }
version="${1#v}" P="$(cd "$2" && pwd)" out="$(mkdir -p "$3" && cd "$3" && pwd)"
src="$(cd "$(dirname "$0")/../.." && pwd)"
if [ "$(id -u)" = 0 ]; then
    # shellcheck disable=SC1091
    (. "$src/arch/PKGBUILD" && pacman -Syu --needed --noconfirm --noprogressbar base-devel "${depends[@]}" "${makedepends[@]}" >/dev/null)
    id builder >/dev/null 2>&1 || useradd -m builder
    chown -R builder: "$src" "$P" "$out"
    exec runuser -u builder -- bash "$0" "$@"
fi
[ -z "$(find "$P" -name '*.part000' | head -1)" ] || sh "$P/join-parts.sh" "$P"
slint="${APKLAYER_SLINT:-$HOME/.cache/apklayer/slint}"
"$src/manager/fetch-slint.sh" "$slint"
work="$(mktemp -d)"
cp "$src/arch/PKGBUILD" "$src/arch/apklayer.install" "$work/"
cd "$work"
APKLAYER_SRC="$src" APKLAYER_PREBUILTS="$P" APKLAYER_SLINT="$slint" APKLAYER_VERSION="$version" PKGDEST="$out" \
    makepkg --syncdeps --needed --noconfirm --noprogressbar
pkg="$(ls "$out"/apklayer-"$version"-1-*.pkg.tar.zst)"

# depends against the libraries the package's own ELF files need: each soname that neither the package nor Android's libraries (the runtime
# bundle) provide must belong to a listed package
x="$work/x" && mkdir "$x" && tar -C "$x" -xf "$pkg"
cpu="$(case "$(uname -m)" in aarch64) echo arm64 ;; *) echo x86_64 ;; esac)"
# shellcheck disable=SC1091
listed="$(. "$src/arch/PKGBUILD" && printf '%s\n' "${depends[@]}")"
missing=""
for so in $(find "$x" -type f -exec sh -c 'head -c4 "$1" | od -An -tx1 | tr -d " " | grep -qx 7f454c46' _ {} \; -print0 | xargs -0 -r readelf -d 2>/dev/null |
            sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | sort -u); do
    [ -n "$(find "$x" "$P/$cpu/android-libs" -name "$so" -print -quit)" ] && continue
    f="$(ls /usr/lib/"$so" 2>/dev/null | head -1)" || true
    [ -n "$f" ] || continue  # a bionic soname (libc.so, liblog.so) that only Android's side provides
    owner="$(pacman -Qqo "$f")"
    grep -qx "$owner" <<<"$listed" || missing="$missing $owner($so)"
done
[ -z "$missing" ] || { echo "arch-pkg: depends lacks:$missing" >&2; exit 1; }
rm -rf "$work"
ls -l "$pkg"
