#!/bin/sh
# run.sh OUT [java options]: the checks in a JVM of this machine; no window, no apklayer instance
O=$1; shift
for t in Main:hello More:more Gl:gltest Vk:vktest; do
    java "$@" --enable-native-access=ALL-UNNAMED -Darm32.lib="$O/libapklayer_arm32.so" -Darm32.guest="$O/lib" -Darm32.helper="$O/helper" -cp "$O/classes" Arm32 "hello.arm32.${t%:*}" "$O/lib${t#*:}.so"
done
