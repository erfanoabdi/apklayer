#!/bin/sh
# build.sh GUEST DYNARMIC OUT: makes OUT/arm32-bridge, the prebuilts' x86_64/arm32-bridge (Meson and the runtime bundle install it from there). GUEST: lib/ (arm32 linker, libc, libm, libdl, ld-android), bin/ (crt, builtins.a), inc/ (bionic headers);
# DYNARMIC: the source with its build in ../b. docs/ARM32.md says where each comes from.
# $DYNARMIC_BUILD and $CXXFLAGS: another Dynarmic build and more flags (the x86-64-v3 one: docs/X86_64.md).
set -e
H=$(cd "$(dirname "$0")" && pwd); G=$1; D=$2; O=$3
mkdir -p "$O/obj"
L=$G/inc/bionic/libc
gcc_arm="clang --target=armv7a-linux-androideabi35 -march=armv7-a -mfloat-abi=softfp -mfpu=neon -mthumb -O2 -fPIC -nostdinc -isystem $(clang -print-resource-dir)/include -isystem $L/include -isystem $L/kernel/uapi -isystem $L/kernel/uapi/asm-arm -isystem $L/kernel/android/scsi -isystem $L/kernel/android/uapi -I$G/inc/libnativehelper/include_jni"
link="ld.lld -m armelf_linux_eabi --hash-style=gnu -z now -L$G/lib"
$gcc_arm -c "$H/guest/helper.c" -o "$O/obj/helper.o"
$link -pie -dynamic-linker /system/bin/linker -o "$O/helper" "$G/bin/crtbegin_dynamic.o" "$O/obj/helper.o" -lc -ldl "$G/bin/builtins.a" "$G/bin/crtend_android.o"
$gcc_arm -Wno-everything -c "$H/../../tests/apps/hello-arm32/hello.c" -o "$O/obj/hello.o"
$link -shared -soname libhello.so -o "$O/libhello.so" "$G/bin/crtbegin_so.o" "$O/obj/hello.o" -lc -lm -ldl "$G/bin/builtins.a" "$G/bin/crtend_so.o"
$gcc_arm -Wall -Wextra -I$G/inc/frameworks/native/opengl/include -I$G/inc/system/logging/liblog/include -c "$H/test/gl.c" -o "$O/obj/gltest.o"
$gcc_arm -Wall -Wextra -c "$H/test/more.c" -o "$O/obj/more.o"
$link -shared -soname libmore.so -o "$O/libmore.so" "$G/bin/crtbegin_so.o" "$O/obj/more.o" -lc -lm -ldl "$G/bin/builtins.a" "$G/bin/crtend_so.o"
python3 "$H/gen.py" "$G/gl" "$O/gen"
python3 "$H/gen_vk.py" "$G/ndk/external/vulkan-headers/registry/vk.xml" "$G/ndk/native/vulkan/libvulkan/libvulkan.map.txt" "$O/gen"
python3 "$H/gen_sles.py" "$G/ndk/wilhelm/include/SLES" "$H/guest/sles.c" "$O/gen/sles_gen.inc"
mkdir -p "$O/lib"
for f in linker libc.so libm.so libdl.so ld-android.so libz.so; do [ -f "$G/lib/$f" ] || continue; install -m 755 "$G/lib/$f" "$O/lib/$f"; done
for f in "$O"/gen/*.S; do
    n=$(basename "$f" .S); extra=; [ $n = liblog ] && { $gcc_arm -c "$H/guest/log.c" -o "$O/obj/log.o"; extra="$O/obj/log.o -lc"; }
    [ $n = libOpenSLES ] && { $gcc_arm -Wno-everything -c "$H/guest/sles.c" -o "$O/obj/g_sles.o"; extra="$O/obj/g_sles.o -lc"; }
    [ $n = libmediandk ] && { $gcc_arm -c "$O/gen/mediakeys.c" -o "$O/obj/mediakeys.o"; extra="$O/obj/mediakeys.o"; }
    clang --target=armv7a-linux-androideabi35 -c "$f" -o "$O/obj/$n.o"
    $link -shared -soname $n.so -o "$O/lib/$n.so" "$O/obj/$n.o" $extra
done
$gcc_arm -Wall -Wextra -I$G/ndk/external/vulkan-headers/include -c "$H/test/vk.c" -o "$O/obj/vktest.o"
$link -shared -soname libvktest.so -o "$O/libvktest.so" "$G/bin/crtbegin_so.o" "$O/obj/vktest.o" "$O/lib/libvulkan.so" -lc -lm "$G/bin/builtins.a" "$G/bin/crtend_so.o"
$link -shared -soname libgltest.so -o "$O/libgltest.so" "$G/bin/crtbegin_so.o" "$O/obj/gltest.o" "$O/lib/libEGL.so" "$O/lib/libGLESv3.so" "$O/lib/liblog.so" -lc -lm "$G/bin/builtins.a" "$G/bin/crtend_so.o"
for n in stdcpp:libstdc++ netd:libnetd_client; do
    $gcc_arm -Wno-everything -c "$H/guest/${n%:*}.c" -o "$O/obj/g_${n%:*}.o"
    $link -shared -soname ${n#*:}.so -o "$O/lib/${n#*:}.so" "$O/obj/g_${n%:*}.o" -lc
done
J=$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")/include
cxx="g++ -std=c++20 -O2 -g -fPIC -ffile-prefix-map=$H=bridge/arm32 -ffile-prefix-map=$D=dynarmic -Wall -Wextra $CXXFLAGS -I$D/src -I$D/externals/mcl/include -I$J -I$J/linux -I$O/gen"
for f in memory cpu signals syscalls loader tool dns jni gl ndk looper direct sles aaudio vulkan media camera input itf; do
    [ -f "$H/$f.cpp" ] && $cxx -c "$H/$f.cpp" -o "$O/obj/$f.o" &
done
wait
B=${DYNARMIC_BUILD:-$D/../b}
libs="$B/src/dynarmic/libdynarmic.a $B/externals/fmt/libfmt.a $B/externals/mcl/src/libmcl.a $B/externals/zydis/libZydis.a $B/externals/zydis/zycore/libZycore.a"
core="$O/obj/dns.o $O/obj/input.o $O/obj/media.o $O/obj/camera.o $O/obj/vulkan.o $O/obj/sles.o $O/obj/aaudio.o $O/obj/direct.o $O/obj/looper.o $O/obj/itf.o $O/obj/jni.o $O/obj/gl.o $O/obj/ndk.o $O/obj/memory.o $O/obj/cpu.o $O/obj/signals.o $O/obj/syscalls.o $O/obj/loader.o"
g++ -o "$O/arm32-run" "$O/obj/tool.o" $core $libs -lpthread -ldl
# libstdc++ inside: the one file serves every distribution (it needs glibc 2.38; Ubuntu 24.04 has 2.39)
g++ -shared -static-libstdc++ -static-libgcc -Wl,-z,defs -Wl,--exclude-libs,ALL -o "$O/libapklayer_arm32.so" $core $libs -lpthread -ldl
javac -d "$O/classes" "$H/test/Arm32.java" "$H"/test/hello/arm32/*.java
rm -rf "$O/arm32-bridge"; mkdir -p "$O/arm32-bridge/lib"
install -m 755 "$O"/lib/* "$O/arm32-bridge/lib/"
install -m 755 "$O/libapklayer_arm32.so" "$O/helper" "$O/arm32-bridge/"
strip --strip-unneeded "$O/arm32-bridge/libapklayer_arm32.so"
{ echo "libapklayer_arm32.so contains Dynarmic (github.com/Vita3K/dynarmic e6fc9c5d with bridge/arm32/patches) and, with it:"
  for l in LICENSE.txt externals/fmt/LICENSE.rst externals/mcl/LICENSE externals/robin-map/LICENSE externals/xbyak/COPYRIGHT externals/zydis/LICENSE externals/zycore/LICENSE; do printf '\n==== %s\n' "$l"; cat "$D/$l"; done
} > "$O/arm32-bridge/LICENSES"
