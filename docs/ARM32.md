# arm32 apps on x86_64: a trial (2026-12-15)

Code in `bridge/arm32/`. Not in Meson or the prebuilts yet: without a hand-staged `arm32-bridge` nothing changes for any app. armeabi-v7a-only apps install with `nativeRoute bridge-arm` when `<native>/arm32-bridge` is staged, and run in the normal 64-bit JVM; only their own libraries are translated. arm64 apps stay on Berberis/DigitalisX64, which has no arm32 decoder or translator.

## How it works
- The guest's 4 GB of addresses are one reserved window of host memory (`memory.cpp`); a guest address is an offset into it.
- Vita3K's Dynarmic (0BSD, e6fc9c5d) turns the ARM/Thumb code into x86-64, one JIT per guest thread (`cpu.cpp`).
- Android's own arm32 linker, libc, libm and libdl (from `~/los24`) run in the window, started as the kernel would (`loader.cpp`), with Android's environment variables and the kernel's helper page at 0xffff0000; system calls are done on the host (`syscalls.cpp`), paths through `paths.c` as for arm64 apps.
- A host thread that calls guest code gets a guest thread of its own. Guest threads are host threads.
- JNI (`jni.cpp`): the guest's JNIEnv and JavaVM call the host's; 64-bit references and ids become 32-bit numbers. Java's direct buffers come from the window (`direct.cpp`: Unsafe's allocation natives over the guest's malloc; over 1 GB, or made before the first library loads: not visible to the guest).
- NDK libraries are stubs generated from AOSP's lists and `ndk.in` (`gen.py`); they call the host's 64-bit function, so GL is the normal driver or ANGLE. By hand: `gl.cpp` (mapped buffers are copied, strings, client arrays), `ndk.cpp` (assets, bitmaps), `looper.cpp` (event loops, frame callbacks, sensors, window buffers).
- `itf.cpp` is Android's NativeBridge interface over all this, loaded by `bridge/native/native_bridge.c`.
- A fault in guest code goes to the guest's handler (`signals.cpp`); other SIGSEGVs go on to the JVM.

## Results (Ryzen 5 5600, RTX 5060 Ti, NVIDIA 620.70.10, JDK 25; in a virtual KWin, nothing on the desktop)
- hello-arm32 with GL, and the wider JNI and GL tests (`test/run.sh`): pass.
- Real arm32-only apps from F-Droid, started and their picture looked at, nothing tapped: Elements 1.0.0 (Flutter), Fractal Forge 1.1.133 (Flutter), LBalance 1.0 (Python, Kivy, SDL2).
- `work(1e7)`: 53 ms, the same C code for x86-64 29 ms. Bridge start 166-190 ms. `callJava` 0.4-0.5 us.
- glbench, window without vsync, 1280x800, 3 s a scene, one run each:

| Scene | x86_64 fps | arm64 (Digitalis) fps | arm32 fps | CPU time of the draw calls, ms a frame |
|---|---|---|---|---|
| clear | 16971 | 15948 | 17243 | 0.01 / 0.01 / 0.01 |
| fill | 1803 | 1801 | 1770 | 0.01 / 0.01 / 0.02 |
| draws | 2499 | 2295 | 1756 | 0.23 / 0.27 / 0.40 |

## Found on the way
- bionic in `~/los24` is built for armv8-a; Dynarmic had 14 of its Thumb instructions in ARM mode only (load-acquire, store-release, CRC32). Added: `patches/`.
- bionic's 32-bit mutexes hold thread ids up to 65535 and abort beyond; this PC's are above 800000. The guest gets ids of its own (1000 + slot).

## Limits
- **No sound**: OpenSL ES answers "not supported", there is no AAudio. No Vulkan, media codec, camera or NativeActivity.
- libandroid functions of API 23 and older that are not written answer 0 (said once on stderr); newer ones are not found.
- At most 256 guest threads. Signals only from a thread to itself. No fork or priority-inheritance futexes; a missing system call is named once on stderr.
- Thread names are lost on attach. JNI numbers are never freed.
- Not tried: touch and keyboard, a real 3D game, long runs, Intel or AMD graphics, the repo's other test groups on this branch.

## Looking into a failure
`APKLAYER_ARM32_TRACE=ndk`: every NDK call, the JNI lookups, missing GL functions, and how much of each frame is lit at `eglSwapBuffers`. `=all`: JNI and system calls too. A guest crash prints its place as `libfoo.so+0x...` (file offset).

## Build and run
`bridge/arm32/build.sh GUEST DYNARMIC OUT`, then `bridge/arm32/test/run.sh OUT` (no window, no apklayer instance). For apps: copy `OUT/{libapklayer_arm32.so,helper,lib/}` to `<native>/arm32-bridge/`.
- DYNARMIC: `github.com/Vita3K/dynarmic` at e6fc9c5d with `patches/`, built in `../b` (CMake: `-DDYNARMIC_FRONTENDS=A32 -DDYNARMIC_TESTS=OFF -DDYNARMIC_USE_BUNDLED_EXTERNALS=ON -DCMAKE_POSITION_INDEPENDENT_CODE=ON`; needs Boost headers).
- GUEST: `lib/` linker, libc, libm, libdl, ld-android, libz (linked from the NDK's `libz.a`); `gl/` AOSP's `entries.in` lists and `libandroid.map.txt`; `bin/` the crt files and `builtins.a` (clang-r547379's `libclang_rt.builtins-arm-android.a`); `inc/` bionic's and libnativehelper's headers. All from `~/los24` on the server (`out/soong/.intermediates/bionic/.../android_arm_armv8-a*`; the linker and executable crt files: `~/los24-build-arm32-linker.sh`).
