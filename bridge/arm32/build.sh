#!/bin/sh
# Trial build (not in Meson): build.sh GUEST DYNARMIC OUT. GUEST: lib/ (arm32 linker, libc, libm, libdl, ld-android), bin/ (crt, builtins.a), inc/ (bionic headers);
# DYNARMIC: the source with its build in ../b. docs/ARM32.md says where each comes from.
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
$gcc_arm -Wall -Wextra -c "$H/test/more.c" -o "$O/obj/more.o"
$link -shared -soname libmore.so -o "$O/libmore.so" "$G/bin/crtbegin_so.o" "$O/obj/more.o" -lc -lm -ldl "$G/bin/builtins.a" "$G/bin/crtend_so.o"
J=$(dirname "$(dirname "$(readlink -f "$(command -v javac)")")")/include
cxx="g++ -std=c++20 -O2 -g -fPIC -Wall -Wextra -I$D/src -I$D/externals/mcl/include -I$J -I$J/linux"
for f in memory cpu signals syscalls loader tool jni; do
    [ -f "$H/$f.cpp" ] && $cxx -c "$H/$f.cpp" -o "$O/obj/$f.o" &
done
wait
B=$D/../b
libs="$B/src/dynarmic/libdynarmic.a $B/externals/fmt/libfmt.a $B/externals/mcl/src/libmcl.a $B/externals/zydis/libZydis.a $B/externals/zydis/zycore/libZycore.a"
core="$O/obj/memory.o $O/obj/cpu.o $O/obj/signals.o $O/obj/syscalls.o $O/obj/loader.o"
g++ -o "$O/arm32-run" "$O/obj/tool.o" $core $libs -lpthread
[ ! -f "$O/obj/jni.o" ] || g++ -shared -Wl,-z,defs -Wl,--exclude-libs,ALL -o "$O/libapklayer_arm32.so" "$O/obj/jni.o" $core $libs -lpthread
javac -d "$O/classes" "$H/test/Arm32.java" "$H"/test/hello/arm32/*.java
