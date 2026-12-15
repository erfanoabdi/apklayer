#!/bin/sh
# The current Pixel Beta fingerprint for Play services' DroidGuard process (runtime/host/java/apklayer/host/HostGmsIdentity.java), as
# PlayIntegrityFork's autopif2.sh finds it: the newest Android version's Pixel Beta OTA page on developer.android.com, and the post-build and
# security patch from the metadata at the start of one device's OTA zip (8 KB of it). Beta fingerprints stop being accepted some weeks after release.
# Prints `apklayer prop set` lines (for an instance: add --instance ID) and the apklayer.prop lines.
#   tools/gms-fingerprint.sh [product]     product: tokay (Pixel 9, default), any *_beta product on the page without "_beta"
set -eu
want=${1:-tokay}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
base=https://developer.android.com
curl -fsSL "$base/about/versions" -o "$tmp/versions"
latest=$(grep -o '/about/versions/[0-9][0-9]*"' "$tmp/versions" | tr -d '"' | sort -t/ -k4 -n -u | tail -1)
# the newest version page may not be linked from the index yet
next=$(( ${latest##*/} + 1 ))
curl -fsSL "$base/about/versions/$next" -o "$tmp/next" 2>/dev/null && latest=/about/versions/$next
curl -fsSL "$base$latest" -o "$tmp/version"
ota=$(grep -o 'href="[^"]*download-ota"' "$tmp/version" | cut -d'"' -f2 | head -1)
[ -n "$ota" ] || { echo "gms-fingerprint: no OTA page under $latest" >&2; exit 1; }
curl -fsSL "$base$ota" -o "$tmp/ota"
models=$(grep -A1 'tr id=' "$tmp/ota" | grep '<td>' | sed 's;.*<td>\(.*\)</td>.*;\1;')
products=$(grep -o 'ota/[^"/]*_beta' "$tmp/ota" | cut -d/ -f2)
n=$(echo "$products" | grep -nx "${want}_beta" | cut -d: -f1 | head -1)
[ -n "$n" ] || { echo "gms-fingerprint: no ${want}_beta on $base$ota; there are: $(echo "$products" | sed 's/_beta//' | tr '\n' ' ')" >&2; exit 1; }
model=$(echo "$models" | sed -n "${n}p")
url=$(grep -o "https://[^\"]*ota/${want}_beta[^\"]*" "$tmp/ota" | head -1)
curl -fsSL -r 0-8191 "$url" -o "$tmp/head"
fingerprint=$(grep -ao 'post-build=[^[:cntrl:]]*' "$tmp/head" | head -1 | cut -d= -f2)
patch=$(grep -ao 'security-patch-level=[^[:cntrl:]]*' "$tmp/head" | head -1 | cut -d= -f2)
[ -n "$fingerprint" ] && [ -n "$patch" ] || { echo "gms-fingerprint: no metadata at the start of $url" >&2; exit 1; }
released=$(grep -m1 -A1 'Release date' "$tmp/ota" | tail -1 | sed 's;.*<td>\(.*\)</td>.*;\1;')
echo "# $model, $base$ota (released $released)"
echo "apklayer prop set apklayer.gms.fingerprint '$fingerprint'"
echo "apklayer prop set apklayer.gms.manufacturer Google"
echo "apklayer prop set apklayer.gms.model '$model'"
echo "apklayer prop set apklayer.gms.security_patch $patch"
echo "# bridge/native/apklayer.prop:"
printf 'apklayer.gms.fingerprint=%s\napklayer.gms.manufacturer=Google\napklayer.gms.model=%s\napklayer.gms.security_patch=%s\n' "$fingerprint" "$model" "$patch"
