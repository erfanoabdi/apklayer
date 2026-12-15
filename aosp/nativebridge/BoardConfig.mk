# apklayer: the board half of product.mk (Digitalis's docs/integrating-digitalis.md, step 2): Soong builds the native_bridge (arm64 guest)
# variants of bionic and the NDK libraries. Included through build/make/core/board_config.mk's vendor/extra/BoardConfigExtra.mk hook.
ifeq ($(APKLAYER_NATIVE_BRIDGE),arm64)
ifeq ($(TARGET_ARCH),x86_64)
TARGET_NATIVE_BRIDGE_ARCH := arm64
TARGET_NATIVE_BRIDGE_ARCH_VARIANT := armv8-a
TARGET_NATIVE_BRIDGE_CPU_VARIANT := generic
TARGET_NATIVE_BRIDGE_ABI := arm64-v8a
endif
endif

# x86-64-v3 (AVX2, BMI2, FMA) builds of the x86_64 libraries, only when the build's environment has APKLAYER_X86_64_V3=1 (docs/X86_64.md "x86-64-v3").
# Soong has no x86-64-v3; haswell is its nearest (-march=core-avx2, Rust target-cpu=haswell). Its intermediates are variants of their own
# (android_x86_64_haswell_*): build those paths, never `m <module>`, which would install over the baseline's system/lib64.
ifeq ($(APKLAYER_X86_64_V3),1)
ifeq ($(TARGET_ARCH),x86_64)
TARGET_ARCH_VARIANT := haswell
endif
endif
