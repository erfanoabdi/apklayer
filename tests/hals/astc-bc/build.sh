#!/bin/sh
# Builds vulkan-astc-bc-test (glibc, x86_64 or arm64) into OUT (default ./b-astc-bc):
#   tests/hals/astc-bc/build.sh ASTCENC_SOURCE VULKAN_INCLUDE [OUT]
# ASTCENC_SOURCE: an astc-encoder tree's Source/ directory (astcenc and ThirdParty/stb_image.h; e.g. ANGLE's third_party/astc-encoder/src/Source or
# the prebuilts' common/gfxstream/third_party/astc-encoder/Source); VULKAN_INCLUDE: a directory holding vulkan/vulkan.h (e.g. the prebuilts'
# common/gfxstream/third_party/vulkan/include). The HAL's texture-emulation sources are compiled in (a built vulkan.apklayer.so does not
# link outside an apklayer process: its liblog/libc++ need the runtime's bionic pieces). libstdc++ and libgcc are linked statically so that the binary runs on another distribution's glibc as well.
set -e
here=$(cd "$(dirname "$0")" && pwd)
top=$(cd "$here/../../.." && pwd)
astc=${1:?astc-encoder Source directory}
vkinc=${2:?Vulkan include directory}
out=${3:-b-astc-bc}
mkdir -p "$out/astcenc"
for f in "$astc"/astcenc_*.cpp; do
    o="$out/astcenc/$(basename "$f" .cpp).o"
    [ "$o" -nt "$f" ] || c++ -std=c++17 -O2 -c "$f" -o "$o"
done
hal=$top/aosp/hals/graphics/vulkan
c++ -std=c++20 -O2 -g -Wall -Wno-missing-field-initializers -Wno-unused-parameter -Wno-implicit-fallthrough \
    -I"$vkinc" -I"$hal/gfxstream" -I"$astc" \
    "$here/main.cpp" "$hal/TextureEmulation.cpp" "$hal/TextureCommands.cpp" "$hal/TextureDump.cpp" \
    "$hal/gfxstream/vulkan/emulated_textures/compressed_image_info.cpp" "$hal/gfxstream/vulkan/emulated_textures/gpu_decompression_pipeline.cpp" \
    "$out"/astcenc/*.o -ldl -lpthread -static-libstdc++ -static-libgcc -o "$out/vulkan-astc-bc-test"
echo "$out/vulkan-astc-bc-test"
