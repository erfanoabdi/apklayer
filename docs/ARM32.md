# arm32 apps on x86_64 (2026-12-16)

Code in `bridge/arm32/`, built by hand (below) into the prebuilts' `x86_64/arm32-bridge`; Meson links it into the native dir and the runtime bundle carries it (runtime 0.5.18 on). armeabi-v7a-only apps then install with `nativeRoute bridge-arm` and run in the normal 64-bit JVM; only their own libraries are translated. Without that folder they are refused as before. arm64 apps stay on Berberis/DigitalisX64, which has no arm32 decoder or translator.

## How it works
- The guest's 4 GB of addresses are one reserved window of host memory (`memory.cpp`); a guest address is an offset into it.
- Vita3K's Dynarmic (0BSD, e6fc9c5d) turns the ARM/Thumb code into x86-64, one JIT per guest thread (`cpu.cpp`).
- Android's own arm32 linker, libc, libm and libdl (from `~/los24`) run in the window, started as the kernel would (`loader.cpp`), with Android's environment variables and the kernel's helper page at 0xffff0000; system calls are done on the host (`syscalls.cpp`), paths through `paths.c` as for arm64 apps.
- A host thread that calls guest code gets a guest thread of its own. Guest threads are host threads.
- JNI (`jni.cpp`): the guest's JNIEnv and JavaVM call the host's; 64-bit references and ids become 32-bit numbers. Java's direct buffers come from the window (`direct.cpp`: Unsafe's allocation natives over the guest's malloc; over 1 GB, or made before the first library loads: not visible to the guest).
- NDK libraries are stubs generated from AOSP's lists and `ndk.in` (`gen.py`); they call the host's 64-bit function, so GL is the normal driver or ANGLE. By hand: `gl.cpp` (mapped buffers are copied, strings, client arrays), `ndk.cpp` (assets, bitmaps), `looper.cpp` (event loops, frame callbacks, sensors, window buffers), `sles.cpp` (OpenSL ES objects and buffer queues; the interface calls from `gen_sles.py`), `aaudio.cpp`, `media.cpp` (codec buffers and image planes are copied, callbacks, data sources), `camera.cpp` (callback structs, id lists, metadata entries).
- NativeActivity (`input.cpp`): the guest gets a 32-bit ANativeActivity; the host's callbacks go to what the guest's table holds at that moment. The input queue and its key and motion events are the framework's own (`ndk.in`). Apps that take input in Java views only need JNI.
- Names (`dns.cpp`, `guest/netd.c`): the guest's libc asks Android's resolver socket; the host's getaddrinfo answers.
- Vulkan (`vulkan.cpp`, `gen_vk.py` from `vk.xml`): every structure is converted between the 32-bit and 64-bit layouts; mapped memory is placed inside the window (VK_EXT_map_memory_placed), so it is not copied.
- Two CPUs (JITs) are always made ahead: making one takes 12 ms, which cut the sound at its first callback. A host thread's first call into the guest takes about 3 ms then, 16 ms when several threads start within that time.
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

- Sound, a tone recorded from a PipeWire dummy output: AAudio 6.28 s at 447.7 Hz, OpenSL ES 5.8 s at 447.7 Hz (expected 448.4), no gaps over 1 ms, 2 runs each.
- Vulkan: `test/run.sh` draws off-screen; the hello-vulkan window is pixel for pixel the x86_64 one; LightCraft (F-Droid) and Yaga (Flutter, Impeller on Vulkan) draw.
- Video decoding (tests/apps/hello-ndk-codec, H.264 64x48): 12 of 12 frames right into memory and, with callbacks, into an AImageReader. With Android's default `allow-frame-drop` a burst of frames reached the reader once or twice of 12 (x86_64: 12): the first callback is slower, and frames not yet taken are replaced.
- Camera (tests/apps/hello-camera-ndk, the simulated camera): list, characteristics, open, a YUV frame.
- Input (group `arm32-input`, tests/apps/hello-arm32-input, MacBook Intel UHD 630 and AMD Navi 14, a virtual KWin): `apklayer ui` tap/swipe/key/text/back and the shell's test input (finger, mouse click, evdev keys, Shift+key, IME text, Esc, the mouse's back button) reach the arm32 library as MotionEvents (action, x, y, pointer count; a second finger gives ACTION_POINTER_DOWN with two pointers) and KeyEvents (code, unicode, meta), on the UI thread and queued to the GLSurfaceView render thread (SDL style). No bug found on this Java route; NativeActivity is the next line.
- NativeActivity and games: group `nativeactivity`'s app as arm32 gives the same events as x86_64 (main and thread looper, recreate with saved state; two fingers by script). Luanti 5.18.1 (SDL, a 3D game; the F-Droid APK with only its arm32 library kept): world named and made, walked with W, view turned by dragging, inventory by key, online list loaded. Minetest 5.6.1 and 5.2.0.26 (NativeActivity): menu, text dialog, Back.

## Found on the way
- Any key crashed a NativeActivity on every route: the framework's KeyEvent JNI was not registered (`runtime_shim.c`).
- OpenAL Soft's atomics use CMP's high-register form with low registers, "unpredictable" by the manual but plain on every CPU: Dynarmic refused it (`patches/`).
- Minetest 5.2.0.26's text is black: it uploads its font while its window is gone (the asset copy's activity covers it and ends within a second here). The game's own race, not looked into further.
- Not arm32's: an extractor on an app's own AMediaDataSource finds no tracks, on x86_64 too (the same file through a descriptor works; Java's MediaDataSource is tested and works). The test app prints it.
- bionic in `~/los24` is built for armv8-a; Dynarmic had 14 of its Thumb instructions in ARM mode only (load-acquire, store-release, CRC32). Added: `patches/`.
- bionic's 32-bit mutexes hold thread ids up to 65535 and abort beyond; this PC's are above 800000. The guest gets ids of its own (1000 + slot).

## Limits
- MediaDrm/MediaCrypto callbacks and key requests, `AMediaCodec_queueSecureInputBuffer`, and the camera's V2, logical-camera and extended-availability calls answer an error.
- Codec buffers and image planes are copied once per frame: not measured with large video. No real camera tried, no real app that uses the codec or camera NDK.
- libandroid functions of API 23 and older that are not written answer 0 (said once on stderr); newer ones are not found.
- At most 256 guest threads. Signals only from a thread to itself. No fork or priority-inheritance futexes; a missing system call is named once on stderr.
- Thread names are lost on attach. JNI numbers are never freed.
- Not tried: gamepads, frame rates of a 3D game, long runs, the repo's other test groups on this branch.

## Looking into a failure
`APKLAYER_ARM32_TRACE=ndk`: every NDK call, the JNI lookups, missing GL functions, and how much of each frame is lit at `eglSwapBuffers`. `=all`: JNI and system calls too. A guest crash prints its place as `libfoo.so+0x...` (file offset).

## Build and run
`bridge/arm32/build.sh GUEST DYNARMIC OUT`, then `bridge/arm32/test/run.sh OUT` (no window, no apklayer instance). For apps: `OUT/arm32-bridge` is the folder to ship: copy it over the prebuilts' `x86_64/arm32-bridge`, commit there, and raise `runtime=` in `tools/release/versions` when that runtime is already released. It needs glibc 2.38 (libstdc++ is inside; Ubuntu 24.04 has 2.39). A rebuild from the same inputs gives the same bytes but for the build id, which follows the output path.
- DYNARMIC: `github.com/Vita3K/dynarmic` at e6fc9c5d with `patches/`, built in `../b` (CMake: `-DDYNARMIC_FRONTENDS=A32 -DDYNARMIC_TESTS=OFF -DDYNARMIC_USE_BUNDLED_EXTERNALS=ON -DCMAKE_POSITION_INDEPENDENT_CODE=ON`; needs Boost headers).
- GUEST: `lib/` linker, libc, libm, libdl, ld-android, libz (linked from the NDK's `libz.a`); `gl/` AOSP's `entries.in` lists and `libandroid.map.txt`; `bin/` the crt files and `builtins.a` (clang-r547379's `libclang_rt.builtins-arm-android.a`); `inc/` bionic's and libnativehelper's headers; `ndk/` headers and `.map.txt` lists of `wilhelm`, `av/media/libaaudio`, `av/media/ndk` (with its .cpp: the AMEDIAFORMAT_KEY strings), `av/camera/ndk`, `native/vulkan/libvulkan` and `external/vulkan-headers` (registry, include). All from `~/los24` on the server (`out/soong/.intermediates/bionic/.../android_arm_armv8-a*`; the linker and executable crt files: `~/los24-build-arm32-linker.sh`).
