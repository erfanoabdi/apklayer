#!/bin/sh
# run.sh GUEST OUT [java options]: both checks in a JVM of this machine; no window, no apklayer instance
G=$1; O=$2; shift 2
for t in Main:hello More:more; do
    java "$@" --enable-native-access=ALL-UNNAMED -Darm32.lib="$O/libapklayer_arm32.so" -Darm32.guest="$G/lib" -Darm32.helper="$O/helper" -cp "$O/classes" Arm32 "hello.arm32.${t%:*}" "$O/lib${t#*:}.so"
done
