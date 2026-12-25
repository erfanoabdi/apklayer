#!/bin/sh
# angle-packages.sh <apklayer CLI> <libapklayer-preload.so>: several packages on one Android runtime, each with its own ANGLE (cli/env.cpp angleLibraryPath,
# paths.c angle_path). Fake packages and runtimes in a scratch directory: `apklayer env` of each package must name that package's ANGLE, Android's
# /system/lib{,64}/lib*_angle.so must be that file under the path layer, and the runtime must stay as it was.
set -u
cli=$1 preload=$2
t=$(mktemp -d) || exit 1
trap 'chmod -R u+w "$t"; rm -rf "$t"' EXIT
failed=0
check() { if [ "$2" = "$3" ]; then echo "ok   $1"; else echo "FAIL $1: '$2', expected '$3'"; failed=1; fi; }

libs="libEGL_angle.so libGLESv1_CM_angle.so libGLESv2_angle.so"
package() {  # <name> [ANGLE's version]: an installed package
    mkdir -p "$t/$1/lib/apklayer/cli" "$t/$1/lib/apklayer/bridge/shell" "$t/$1/share/apklayer/bridge" "$t/$1/share/apklayer/tools"
    cp "$cli" "$t/$1/lib/apklayer/cli/apklayer"
    printf '#!/bin/sh\n' > "$t/$1/lib/apklayer/bridge/shell/apklayer-shell" && chmod +x "$t/$1/lib/apklayer/bridge/shell/apklayer-shell"
    echo 'runtime=1' > "$t/$1/share/apklayer/versions"
    [ -z "${2:-}" ] || angle "$1" "$2"
}
angle() { for abi in lib64 lib; do mkdir -p "$t/$1/lib/apklayer/angle/vendor/$abi/egl"; for l in $libs; do echo "$2 $abi $l" > "$t/$1/lib/apklayer/angle/vendor/$abi/egl/$l"; done; done; }
runtime() {  # <name> [package its links name]
    mkdir -p "$t/$1/android-libs" "$t/$1/android-root/system/lib64" "$t/$1/android-root/system/lib"
    echo '{}' > "$t/$1/runtime.json"; : > "$t/$1/android-libs/libapklayer_egl.so"
    [ -z "${2:-}" ] || for abi in lib64 lib; do for l in $libs; do ln -s "$t/$2/lib/apklayer/angle/vendor/$abi/egl/$l" "$t/$1/android-root/system/$abi/$l"; done; done
}
state() { (cd "$t/$1" && find . -printf '%p %y %l %i\n' | sort); }

mkdir "$t/bin" "$t/home" "$t/run" && chmod 700 "$t/run"
for tool in vulkaninfo eglinfo; do printf '#!/bin/sh\nexit 1\n' > "$t/bin/$tool"; chmod +x "$t/bin/$tool"; done  # no GPU is asked
start() {  # <package> <runtime>: what a launch's processes get, into <package>.env
    env -i PATH="$t/bin:/usr/bin:/bin" HOME="$t/home" XDG_RUNTIME_DIR="$t/run" WAYLAND_DISPLAY=none APKLAYER_NATIVE="$t/$2" APKLAYER_GLES_ANGLE=on \
        APKLAYER_VULKAN_PRESENT=0 "$t/$1/lib/apklayer/cli/apklayer" --instance "test-$1" env > "$t/$1.env" 2> "$t/$1.err"
}
value() { sed -n "s/^$2=//p" "$t/$1.env"; }
linker() {  # <package> <library>: the file the linker's search path finds
    value "$1" BIONIC_LD_LIBRARY_PATH | tr : '\n' | while read -r d; do [ ! -e "$d/$2" ] || { cat "$d/$2"; break; }; done
}
loader() {  # <package> <Android path>: the file the EGL loader finds
    env -i APKLAYER_NATIVE="$(value "$1" APKLAYER_NATIVE)" APKLAYER_ANGLE_LIBS="$(value "$1" APKLAYER_ANGLE_LIBS)" LD_PRELOAD="$preload" /bin/cat "$2" 2>/dev/null
}
serves() {  # <what> <package> <ANGLE's version>
    for l in $libs; do
        check "$1: linker, $l" "$(linker "$2" $l)" "$3 lib64 $l"
        for abi in lib64 lib; do check "$1: /system/$abi/$l" "$(loader "$2" /system/$abi/$l)" "$3 $abi $l"; done
    done
}

package a angle-a; package b angle-b; runtime shared a
before=$(state shared)
start b shared; serves "a second package" b angle-b
check "a second package leaves the runtime alone" "$(state shared)" "$before"
start a shared; serves "the first package" a angle-a

ln -s shared "$t/linked"; start b linked; serves "through a symlinked runtime" b angle-b
check "a symlinked runtime stays as it was" "$(state shared)" "$before"

start a shared & first=$!; start b shared & second=$!; wait $first; wait $second
serves "both at once" a angle-a; serves "both at once" b angle-b

start a shared; start b shared; rm -rf "$t/b"; serves "the second package deleted under a running first" a angle-a
angle a angle-a2; serves "upgraded at the same path, running" a angle-a2
start a shared; serves "upgraded at the same path, started again" a angle-a2

runtime dangling gone; start a dangling; serves "links to a deleted package" a angle-a2
runtime readonly; chmod -R a-w "$t/readonly"; start a readonly; serves "a read-only runtime without links" a angle-a2

package plain; start plain shared; serves "a package without ANGLE takes the runtime's" plain angle-a2
start plain dangling; check "a package without ANGLE, dangling links: refused" "$?/$(grep -c 'ANGLE GLES libraries are not installed' "$t/plain.err")" 1/1
exit $failed
