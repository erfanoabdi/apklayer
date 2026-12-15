# arm32 code on x86_64: a trial (2026-12-15)

Branch `arm32-trial`, code in `bridge/arm32/`. Not in Meson, not used by any app. Question: can an armeabi-v7a JNI library run in the 64-bit JVM on an x86_64 PC? **Yes** for code that uses libc, libm and JNI; there are no graphics, audio or other Android libraries yet.

## How it works
- The guest's 4 GB of addresses are one reserved window of host memory (`memory.cpp`); a guest address is an offset into it.
- Vita3K's Dynarmic (0BSD, e6fc9c5d) turns the ARM/Thumb code into x86-64, one JIT per guest thread (`cpu.cpp`).
- Android's own arm32 linker, libc, libm and libdl (from `~/los24`) run in the window, started as the kernel would (`loader.cpp`); their system calls are done on the host (`syscalls.cpp`). A small guest program (`guest/helper.c`) hands out `dlopen`, `dlsym`, `malloc`.
- A host thread that calls guest code gets a guest thread (stack, TLS) of its own. Guest threads are host threads.
- JNI (`jni.cpp`): the guest's JNIEnv and JavaVM call the host's; every native method gets a small x86-64 entry. 64-bit references and ids become 32-bit numbers.
- A fault in guest code goes to the guest's handler (`signals.cpp`); other SIGSEGVs go on to the JVM.

## Results (Ryzen 5 5600, JDK 25)
- hello-arm32's checks except GL, same `hello.c`: all pass (cpu, work, callJava 42, threadCall 100, overloads, errno 222, own fault handler), and 8 Java threads at once.
- `test/more.c`: 17 mixed arguments, strings, arrays, the `...`/`V`/`A` call forms, fields, exceptions, 8 guest threads with locks, atomics and malloc, the JVM's null checks, 20000 strings and a GC: all pass.
- Both 20 times in a row: 20 of 20.
- Speed: `work(1e7)` 53 ms, the same C code compiled for x86-64 29 ms (1.8 times). Start of linker, libc and library 190 ms. `callJava` with its 3 JNI calls 0.4-0.5 us.

## Found on the way
- bionic in `~/los24` is built for armv8-a; Dynarmic had 14 of its Thumb instructions in ARM mode only (load-acquire, store-release, CRC32). Added: `patches/`.
- bionic's 32-bit mutexes hold thread ids up to 65535 and abort beyond; this PC's are above 800000. The guest gets ids of its own (1000 + slot).

## Limits
- At most 256 guest threads. Signals only from a thread to itself. No fork, epoll, sendmsg/recvmsg or priority-inheritance futexes; a missing system call is named once on stderr.
- `GetDirectBufferAddress` gives NULL for a buffer Java allocated (it lies outside the window). Thread names are lost on attach. JNI numbers are never freed.
- Only the two test libraries ran. No real app, no NDK libc++ app, no Intel or AMD difference checked, no arm64 host.

## What a real app needs, in order
1. The loader: `bridge/native/nativeloader_host.c` / `native_bridge.c` choosing this for armeabi-v7a-only apps, `Build.SUPPORTED_ABIS`, and installing such APKs.
2. The NDK libraries. Berberis has proxies for EGL, GLES, OpenSLES, aaudio, android, mediandk, vulkan and others, for arm64 guests. arm32 needs each one again, as 32-bit structures differ. GLES first: most calls pass numbers; the work is in pointers (`glMapBufferRange`, `glGetString`, client arrays) because the GPU driver's memory lies outside the window.
3. liblog, libz, libc++, libjnigraphics, libandroid.
4. Memory: `glMapBufferRange` and Java's direct buffers need their pages inside the window (a copy or a second mapping).

## Build and run
`bridge/arm32/build.sh GUEST DYNARMIC OUT`, then `bridge/arm32/test/run.sh GUEST OUT`. No window, no apklayer instance.
- DYNARMIC: `github.com/Vita3K/dynarmic` at e6fc9c5d with `patches/`, built in `../b` (CMake: `-DDYNARMIC_FRONTENDS=A32 -DDYNARMIC_TESTS=OFF -DDYNARMIC_USE_BUNDLED_EXTERNALS=ON -DCMAKE_POSITION_INDEPENDENT_CODE=ON`; needs Boost headers).
- GUEST: `lib/` linker, libc, libm, libdl, ld-android; `bin/` the crt files and `builtins.a` (clang-r547379's `libclang_rt.builtins-arm-android.a`); `inc/` bionic's and libnativehelper's headers. All from `~/los24` on the server (`out/soong/.intermediates/bionic/.../android_arm_armv8-a*`; the linker and executable crt files: `~/los24-build-arm32-linker.sh`).
