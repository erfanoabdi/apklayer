#!/usr/bin/env bash
# Builds a sample APK from tests/apps/<name>/ (AndroidManifest.xml, src/**/*.java, optional *.c -> libapp.so for x86_64)
# with the local Android SDK + NDK. Usage: build.sh <name> [out.apk]  (default build/<name>.apk)
# Optional in the app's directory: split.list (lines "<split>:<aapt2 config>": config splits, written beside the APK as <out>-split_<split>.apk),
# lines "<abi>:abi" (an ABI split config.<abi>: its manifest only), sign (a key name: the APKs are signed with build/keys/<name>.jks, made on first use;
# a second name: rotated from that key; default the app's own name: every APK is signed, as Android installs only signed ones), embed.list (test apps built into this one's assets).
set -euo pipefail
NAME="$1"; SELF="$(cd "$(dirname "$0")" && pwd)/build.sh"; cd "$(dirname "$0")/$NAME"
SDK="${ANDROID_HOME:-$HOME/Library/Android/sdk}"
AJ="$SDK/platforms/android-36.1/android.jar"
BT=$(ls -d "$SDK"/build-tools/* 2>/dev/null | tail -1)
[ -f "$AJ" ] && [ -n "$BT" ] || { echo "build.sh: no Android SDK with platforms;android-36.1 and build-tools at $SDK (set ANDROID_HOME)" >&2; exit 1; }
OUT="${2:-$PWD/../../../build/$NAME.apk}"; W=$(mktemp -d)
trap 'rm -rf "$W"' EXIT
mkdir -p "$W/cls" "$W/aidl" "$(dirname "$OUT")"
LIBS=""
if ls *.c >/dev/null 2>&1; then
  NDK=$(ls -d "$SDK"/ndk/* 2>/dev/null | tail -1)
  [ -n "$NDK" ] || { echo "build.sh: $NAME has C code and needs the Android NDK in $SDK/ndk" >&2; exit 1; }
  API=26; [ ! -f lib.api ] || read -r API < lib.api  # lib.api: the NDK API level of the library (default 26)
  ABIS=x86_64; [ ! -f lib.abi ] || read -r ABIS < lib.abi; ABIS=${APP_ABI:-$ABIS}  # APP_ABI overrides (hello-identity: x86_64 for Waydroid); lib.abi: the ABI(s) of the library, space separated (arm64-v8a: an app only a native bridge runs on x86_64; armeabi-v7a: only the 32-bit app process)
  for ABI in $ABIS; do
    case "$ABI" in arm64-v8a) TRIPLE=aarch64-linux-android;; armeabi-v7a) TRIPLE=armv7a-linux-androideabi;; *) TRIPLE=x86_64-linux-android;; esac
    mkdir -p "$W/lib/$ABI"
    "$(ls "$NDK"/toolchains/llvm/prebuilt/*/bin/${TRIPLE}${API}-clang)" -shared -fPIC -O2 -o "$W/lib/$ABI/libhello.so" *.c -Wl,--as-needed -lEGL -lGLESv2 -landroid -llog -lm -lcamera2ndk -lmediandk -laaudio -lOpenSLES
    LIBS="$LIBS lib/$ABI/libhello.so"
  done
fi
if [ -f aidl.list ]; then
  while IFS= read -r source; do
    [ -n "$source" ] || continue
    "$BT/aidl" -p"$SDK/platforms/android-36.1/framework.aidl" -I"$PWD/../aidl" -o"$W/aidl" "$PWD/../aidl/$source"
  done < aidl.list
fi
OPT=$(ls "$SDK"/platforms/android-36.1/optional/*.jar | paste -sd: -)  # the optional shared libraries (<uses-library>): compile only, as the SDK's stubs
CO=""; if [ -d compile-only ]; then mkdir -p "$W/co"; javac -nowarn -d "$W/co" -cp "$AJ" $(find compile-only -name '*.java'); CO=":$W/co"; fi  # compile-only/: framework classes the SDK hides, on the classpath only
JARS=""; [ ! -d jars ] || JARS=":$(ls "$PWD"/jars/*.jar | paste -sd: -)"  # jars/: libraries the app carries (classes.jar of an aar), on the classpath and into classes.dex
javac -nowarn -d "$W/cls" -cp "$AJ:$OPT$CO$JARS" $(find -H src "$W/aidl" -name '*.java')
if [ -f unpublic.list ]; then  # classes (binary names) whose class-file header loses ACC_PUBLIC but keeps its InnerClasses flags: what R8 leaves of a nested public interface (dex2jvm issue #7)
  python3 - "$W/cls" unpublic.list <<'PY'
import struct, sys
for name in open(sys.argv[2]).read().split():
    f = sys.argv[1] + '/' + name + '.class'; b = bytearray(open(f, 'rb').read()); n = struct.unpack('>H', b[8:10])[0]; i = 10; k = 1
    while k < n:
        t = b[i]; i += 1 + {1: 2 + struct.unpack('>H', b[i+1:i+3])[0], 3: 4, 4: 4, 5: 8, 6: 8, 7: 2, 8: 2, 9: 4, 10: 4, 11: 4, 12: 4, 15: 3, 16: 2, 17: 4, 18: 4, 19: 2, 20: 2}[t]; k += 2 if t in (5, 6) else 1
    b[i+1] &= 0xfe; open(f, 'wb').write(b)
PY
fi
"$BT"/d8 --min-api 26 --lib "$AJ" --output "$W" $(find "$W/cls" -name '*.class') ${JARS:+${JARS//:/ }}
key() { local ks="$PWD/../../../build/keys/$1.jks"; mkdir -p "$(dirname "$ks")"
  [ -f "$ks" ] || keytool -genkeypair -keystore "$ks" -alias key -storepass apklayer -keypass apklayer -dname "CN=$1" -keyalg RSA -validity 10000 -noprompt >/dev/null 2>&1
  echo "$ks"; }
MANIFEST=AndroidManifest.xml
if grep -q '@cert-digest:' AndroidManifest.xml; then  # a library user names its provider's signer: @cert-digest:<key>@ -> that key's certificate SHA-256
  cp AndroidManifest.xml "$W/manifest.xml"
  for k in $(grep -o '@cert-digest:[^@]*@' AndroidManifest.xml | sed 's/@cert-digest:\(.*\)@/\1/' | sort -u); do
    d=$(keytool -exportcert -keystore "$(key "$k")" -alias key -storepass apklayer 2>/dev/null | shasum -a 256 | cut -d' ' -f1)
    sed -i.bak "s/@cert-digest:$k@/$d/g" "$W/manifest.xml"
  done
  MANIFEST="$W/manifest.xml"
fi
RES=()
if [ -d res ]; then "$BT"/aapt2 compile --dir res -o "$W/res.zip"; RES=("$W/res.zip"); fi  # an app with resources (its own 0x7f package)
ASSETS=()
[ ! -d assets ] || ASSETS=(-A "$PWD/assets")
if [ -f embed.list ]; then  # other test APKs (and their splits) as assets/<app>.apk
  mkdir -p "$W/embedded"; ASSETS+=(-A "$W/embedded")
  while IFS= read -r app; do [ -z "$app" ] || "$SELF" "$app" "$W/embedded/$app.apk" >/dev/null; done < embed.list
fi
SPLITS=()
ABIS=()
if [ -f split.list ]; then while IFS=: read -r split config; do
  if [ "$config" = abi ]; then ABIS+=("$split"); elif [ -n "$split" ]; then SPLITS+=(--split "$W/split_$split.apk:$config"); fi
done < split.list; fi
SHARED=(); [ ! -f shared-lib ] || SHARED=(--shared-lib)  # a library with resources: its package id is assigned when an app loads it (sharedLibraryFiles)
"$BT"/aapt2 link ${SHARED[@]+"${SHARED[@]}"} ${ASSETS[@]+"${ASSETS[@]}"} -o "$W/base.apk" -I "$AJ" ${RES[@]+"${RES[@]}"} ${SPLITS[@]+"${SPLITS[@]}"} --manifest "$MANIFEST"
(cd "$W" && zip -q base.apk classes.dex $LIBS)
for abi in ${ABIS[@]+"${ABIS[@]}"}; do  # what bundletool makes of lib/<abi>/: a split of the same package and versionCode named config.<abi>
  printf '<manifest xmlns:android="http://schemas.android.com/apk/res/android" package="%s" android:versionCode="%s" split="config.%s"><application android:hasCode="false"/></manifest>' \
    "$(sed -n 's/.*package="\([^"]*\)".*/\1/p' AndroidManifest.xml | head -1)" "$(sed -n 's/.*android:versionCode="\([^"]*\)".*/\1/p' AndroidManifest.xml | head -1)" "$abi" > "$W/abi.xml"
  "$BT"/aapt2 link -o "$W/split_$abi.apk" -I "$AJ" --manifest "$W/abi.xml"
done
KEY=$NAME; PAST=
[ -f sign ] && read -r KEY PAST < sign  # its own key by default: apps that share a signer name the same one
SIGNERS=(--ks "$(key "$KEY")" --ks-pass pass:apklayer)
if [ -n "${PAST:-}" ]; then  # "<key> <past key>": a v3 key rotation from the past key to the key (the signing lineage)
  OLD=(--ks "$(key "$PAST")" --ks-pass pass:apklayer)
  "$BT"/apksigner rotate --out "$W/lineage" --old-signer "${OLD[@]}" --new-signer "${SIGNERS[@]}"
  SIGNERS=("${OLD[@]}" --next-signer "${SIGNERS[@]}" --lineage "$W/lineage")
fi
sign() { "$BT"/zipalign -f 4 "$1" "$1.aligned" && "$BT"/apksigner sign --v4-signing-enabled false "${SIGNERS[@]}" --out "$2" "$1.aligned" 2>/dev/null; }
sign "$W/base.apk" "$OUT"
for f in "$W"/split_*.apk; do [ ! -f "$f" ] || sign "$f" "${OUT%.apk}-$(basename "$f")"; done
echo "$OUT"
