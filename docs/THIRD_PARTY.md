# Third-party code and artifacts

## In this tree

| Path | Origin | License |
|---|---|---|
| `runtime/dex2jvm/` (`io.github.kksimp.dex2jvm`) | kksimp/dex2jvm (https://github.com/kksimp/dex2jvm, commit in `.dex2jvm-commit`), copied with one marked patch (interface checkcasts, docs/PATCHES.md) plus apklayer's own `HostDefaults.java`; its LICENSE and NOTICE are beside it | Apache-2.0 |
| `runtime/angle/vendor/` | x86_64 and x86 Android EGL/GLES libraries built from Google ANGLE revision `f0d596b6f9e3dfe7a068786790516c035b1dfde4`; applied patches and checksums are listed in `runtime/angle/README.md` | BSD-3-Clause |
| `runtime/angle/host/` | x86_64 Linux EGL/GLES libraries built from the same Google ANGLE revision for Vulkan DMA-BUF transfers; `angle_use_custom_libvulkan=false` uses the host system Vulkan loader; provenance and checksums in `runtime/angle/README.md` | BSD-3-Clause |
| `runtime/angle/aarch64/` (not in git; staged from the build, checksums in `runtime/angle/README.md`; the arm64 Android set also in the prebuilts branch, `arm64/angle/vendor/lib64/egl/`, runtime 0.5.6) | aarch64 Linux host and arm64 Android EGL/GLES libraries built from the same Google ANGLE revision with the same patches | BSD-3-Clause |
| `bridge/shell/zerofg/` | ZeroFG (https://github.com/hy300leosquizz-ctrl/ZeroFG, commit fc906c7 in `.zerofg-commit`, Copyright 2026 hy300leosquizz and the ZeroFG contributors): the engine only (`include/`, `src/`, `shaders/` with its prebuilt SPIR-V headers), with the local changes below; its LICENSE, LICENSE-GPL-2.0 and ATTRIBUTION.md beside it. Local changes: `CreateInfo::flow_max_width` and `flow_iterations` (`include/zerofg/zerofg.h`, `src/df/df_context.cc`), the patch search's neighbour starts (`shaders/df/df_patch_q.comp` and its rebuilt `shaders/prebuilt/rc3/df_patch_q8.h`), the densification's weight exponent and `CreateInfo::final_candidates` (`src/df/df_context.cc`, `include/zerofg/zerofg.h`), and since 2026-12-22 the lighter passes (`CreateInfo::flow_coarse_stride`, `halo_fill`, `final_light`, `Interpolator::Release`; `df_patch_q`, `df_cam`, `df_clist`, `df_clean_t`, `df_halo`, `df_final`, `df_common.glsl` with their rebuilt headers; `src/df/df_context.cc`, `src/algorithm.h`, `src/zerofg.cc`; apklayer's own `shaders/df/zcas.comp`), each marked; docs/PATCHES.md, and upstream's `tools/compile_vulkan13_shader.py` with apklayer's `tools/regen.sh` beside it (the glue is apklayer's `bridge/shell/sharpen_zfg.cc`) | Apache-2.0 (chosen of Apache-2.0 OR GPL-2.0-or-later) |
| `tests/uibench/uibench.apk` | AOSP UiBench test app | Apache-2.0 |
| `archive/**` (removed; git tag `archive-last`) | AOSP (Apache-2.0) and Mac.apk (AGPL-3.0) code from earlier milestones; not built | as marked in each origin |

apklayer itself is AGPL-3.0-or-later (PLAN archive D5), compatible with all of the above.

- gfxstream's compressed-texture emulation (`host/vulkan/emulated_textures`: compressed_image_info, gpu_decompression_pipeline and the compiled SPIR-V decoders in `shaders/compiled`, `hardware/google/gfxstream` in the LineageOS tree, as in the prebuilts' `common/gfxstream`), Apache-2.0, with apklayer patches (docs/PATCHES.md), in `aosp/hals/graphics/vulkan/gfxstream/vulkan/emulated_textures/`; since 2026-12-10 also the GLSL sources of the ASTC->BC3 transcoder (`shaders/astc_to_bc3.comp`, `AstcDecompressor.glsl` = upstream astc_decompressor.glsl, `AstcLookupTables.glsl`, `Common.comp`, from the prebuilts' `common/gfxstream/host/vulkan/emulated_textures/shaders`; astc_to_bc3.comp patched, the others unmodified) and `shaders/build_bc3.sh` (apklayer's: glslangValidator into `compiled/AstcToBc3_2D.inl`); beside it apklayer's own shims for the headers it includes (`goldfish_vk_dispatch.h`, `gfxstream/common/logging.h`, `gfxstream/ArraySize.h`, `vulkan/vk_format_utils.h`, `vulkan/vk_enum_string_helper.h`, and `astc_texture.h` in place of the CPU decoder, not vendored). Built into `vulkan.apklayer` (ASTC/ETC2 on host devices without them).
- gfxstream's GLES_CM translator and GLcommon (`hardware/google/gfxstream` in the LineageOS tree), Apache-2.0, unmodified, its sources in the prebuilts' `common/gfxstream` (`tools/stage gfxstream`, or `-Dgfxstream=<source>`), built by Meson into `libapklayer-gles1.so`.
- `bridge/shell/protocols/wayland-android.xml`: libhybris's `android_wlegl` protocol (Collabora, MIT-style), for showing device gralloc buffers on Lomiri/Lipstick.
- `bridge/shell/maliit.c`: the D-Bus interface description of maliit-framework's `com.meego.inputmethod.inputcontext1` (LGPL-2.1, an interface
  description, no code), taken from the strings of the Volla X23's libmaliit-plugins.so (maliit-framework 2.3.0, as Sailfish OS's), for the
  on-screen keyboard of Lipstick and Lomiri.
- `bridge/shell/protocols/surface-extension.xml`: QtWayland 5.6's `qt_surface_extension` protocol (The Qt Company, BSD), for Lipstick's raise and lower of a window (Home on Sailfish OS); written out in the request order of Sailfish's libQt5Compositor 5.6.3.

- apklayer-manager: Slint C++ 1.18.1 (prebuilt, GPLv3 or Slint's royalty-free/commercial licence) and Material Components for Slint 1.1.0 (MIT), downloaded at build time by `manager/fetch-slint.sh`, not vendored; Material Symbols SVGs (Apache-2.0) vendored in `manager/ui/icons/` with their LICENSE. Note for the commercial licence: Slint's GPLv3 option binds the manager binary; a commercial build needs Slint's royalty-free or commercial terms.

## Consumed at runtime (not vendored; pinned in deps/deps.lock, cached in ~/.cache/apklayer/deps)

| Artifact | Origin | License |
|---|---|---|
| `android-all-current-robolectric-r0.jar` (Android 17, SDK 37), built in the LineageOS tree with its `Robolectric_all.jar` | the tree's unmodified AOSP framework, the one the runtime uses | Apache-2.0 |
| `android-all-instrumented-16-robolectric-13921718-i7.jar` (SDK 36) | Robolectric's Maven build of unmodified AOSP (pinned dependency) | Apache-2.0 |
| Robolectric 4.17 (`robolectric`, `shadows-framework`, `sandbox`, `resources`, `nativeruntime`, `simulator`, …) | robolectric.org | MIT |
| `nativeruntime-dist-compat-1.0.19` (HWUI/Skia/SQLite natives) | Robolectric prebuilt from AOSP sources | Apache-2.0 (AOSP) |
| `android-stub.jar` (SDK platform android-36.1 `android.jar`) | Android SDK platform | Apache-2.0 |
| JDK 21 linux-x86 (`~/jdk21-x86`) | LOCAL copy of los24 `prebuilts/jdk/jdk21/linux-x86` | GPLv2 + Classpath Exception |

- `runtime/host/java/apklayer/loader/ApklayerUnsafe.java`: our own, generated by `tools/gen/unsafe-redirect.py` from the converter's routed-method table; target of dex2jvm's Unsafe redirect (forwards to the real Unsafe; a JVM fault becomes a `ReflectiveOperationException`).

- `bionic_translation` (https://gitlab.com/android_translation_layer/bionic_translation): a build-time dependency, fetched by Meson at the revision in `subprojects/bionic_translation.wrap`. Provides the bionic linker/libc shims (derived from android2gnulinux).

- `bridge/ndk/*.c`: apklayer's own small glibc shims for NDK libraries (liblog, libandroid, libEGL). Checked against ATL's `src/libandroid` (needs libutils / is stubs) and AOSP liblog (needs logd): not reusable, so kept small.
| `aosp/hals/graphics/mapper/Mapper.cpp` | structure and the metadata-provider pattern follow `external/minigbm/cros_gralloc/mapper_stablec/Mapper.cpp` (Apache-2.0, The Android Open Source Project / ChromiumOS); the buffer model and all implementations are our own |

The tree-host build reuses unchanged `FrameListener.class` and `ScreenUpdateHandler.class` from the pinned MIT simulator-4.17.jar; the tree simulator predates that split. It stages only these classes alongside the host, with the older tree simulator providing sandbox construction.

## Repackaged for Sailfish OS (rpm/*.spec; built by tools/release/sailfish-rpm.sh, shipped as release assets, sources pinned in rpm/sources)

| Package | Origin | License |
|---|---|---|
| temurin-25-jdk | Eclipse Adoptium's Temurin 25 aarch64 binary, unchanged | GPL-2.0 with Classpath Exception |
| libmd, libbsd | libbsd.freedesktop.org releases, built from source | BSD-style / ISC (per file) |
| libunwind | github.com/libunwind/libunwind release, built from source | MIT |

## Repackaged in the 32-bit app process's runtime (tools/arm32/build.sh; not shipped yet)

| Package | Origin | License |
|---|---|---|
| openjdk-21-jre-headless (armel) | Debian 13's armel binary package (Zero VM), unchanged (jvm/) | GPL-2.0 with Classpath Exception |
| glibc and the libraries the armel parts link (armel) | Debian 13's armel binary packages (libc6, libgcc-s1, libstdc++6, libffi, mesa, wayland, gstreamer, pipewire...), unchanged (sysroot/lib) | per package (LGPL-2.1+, MIT, ...) |

## License audit for a dual license (2026-10-28, not legal advice)

Question: can apklayer be AGPL-3.0-or-later for everyone plus a commercial license (PLAN archive D5), distributable as deb/rpm/AUR/Flatpak/AppImage?
A commercial license can only cover code the licensor owns or that is permissively licensed. Findings, from file headers, local clones and the GitHub API; "unverified" marks what was not read in full.

| Component | License | Verdict for dual licensing |
|---|---|---|
| apklayer's own code (`bridge/`, `runtime/host`, `runtime/patches`, `aosp/`, `tools/`, `tests/`) | AGPL-3.0-or-later (NOTICE: "apklayer contributors"). git: 309 commits by Erfan Abdi, 24 by an `apklayer <agent@apklayer.local>` identity; no CLA | OK if the copyright holder is one person/entity. To decide: authorship of the agent commits (a lawyer's question); a CLA before accepting outside contributions |
| `runtime/dex2jvm/` | upstream kksimp/dex2jvm, **Apache-2.0** (its LICENSE and NOTICE kept), copied unchanged; `HostDefaults.java` is ours | Permissive, OK |
| `runtime/dex2jvm/io/github/kksimp/dex2jvm/HostDefaults.java`, `apklayer/loader/ApklayerUnsafe.java` | written for apklayer (no Mac.apk code) | OK with the rest of our own code |
| bionic_translation (built beside this repo, patched by `patches/bionic_translation/*.patch`, pin in its `REVISION`) | SPDX in sources: `MIT AND Apache-2.0` (one identifier found by grep; the repo has no LICENSE file; unverified for every file) | Permissive, OK. Keep the changes as patches, not vendored copies |
| android_translation_layer (ATL) | GPL-3.0 | Reference only; grep finds no copied code (one comment mentions a TLS constant "as on ATL"). Keep it that way: copying any ATL code would force GPL on that file |
| Robolectric 4.17, shadows in `runtime/patches/org/robolectric/*` | MIT | OK. These files are modified copies of MIT code: keep the MIT notice for them (headers not checked, unverified) |
| AOSP / LineageOS tree libraries and HAL code (Apache-2.0; bionic BSD; libc++ Apache with LLVM exception), `aosp/hals/**` derived from AOSP | Apache-2.0 / BSD | OK; ship the NOTICE files of the shipped libraries (not yet collected) |
| `bridge/compat/include/linux/android/binder.h` | bionic's generated copy (libc/kernel/uapi) of the Linux uapi header: GPL-2.0 WITH Linux-syscall-note | OK: a uapi header, used only where the system headers lack it (Sailfish OS 5.0's 3.18 kernel headers) |
| libvpx parts (`VpxHeaders.h`, `LICENSE.libvpx`) | BSD-3-Clause | OK |
| Mesa, PipeWire | MIT | OK |
| GStreamer (media bridge) | LGPL-2.1+ | OK if dynamically linked/used as a separate process; do not statically link |
| JDK 21 | GPLv2 + Classpath Exception | OK for running apps on it; bundling (Flatpak/AppImage) needs its legal notices |
| Chromium WebView APK | BSD-style plus many third-party notices | OK; include the APK's own notices if redistributed (unverified) |
| Chromium 162 snapshot WebView (`SystemWebView.apk` of `Android_Arm64/1778699` and `AndroidDesktop_x64/1778696` in `storage.googleapis.com/chromium-browser-snapshots`; `apklayer setup --webview 162`, pinned by sha256 in `data/downloads.json`) | Chromium: BSD-3-Clause plus third-party notices | Downloaded on the user's request from Google's bucket, never bundled or mirrored by apklayer; Google can purge snapshots, then the download fails (docs/WEBGPU.md) |
| deps.lock (guava, ASM, icu4j, snakeyaml, jspecify, Conscrypt, BouncyCastle, androidx.test, Android SDK `android.jar`) | Apache-2.0 / BSD-3 / MIT / ICU / Android SDK terms (`android.jar` stubs are under the SDK license, not Apache: check before bundling) | OK except the SDK jar question |
| Android apps users run (UiBench is AOSP, corpus F-Droid APKs, Modern Combat 3, WhatsApp) | their own | Not part of apklayer. Do not redistribute corpus or game APKs/data with the repo; `tests/corpus/shots` logs are only logs |

Done 2026-10-28: the Mac.apk-owned files are gone (dex2jvm is upstream Apache-2.0 plus our own `HostDefaults`; `MacApkUnsafe` replaced). Remaining before a commercial license: (1) a CLA/ownership decision, including the agent-written commits; (2) the Android SDK `android.jar` terms if it is ever bundled; (3) contact and terms in `COMMERCIAL.md`.
Not blocking but open: collect NOTICE/legal files for everything shipped (AOSP libraries, JDK, WebView) before the first package.

- Digitalis (digitalisx64.github.io, Apache-2.0, derived from AOSP Berberis): its `binary_translation` fork, android17 `abefbe2b`, checked out in the LineageOS tree (not vendored).
- `aosp/hals/{sensors,gnss,vibrator}` build AOSP's example HALs (`hardware/interfaces/<domain>/aidl/default`, Apache-2.0) through the patches above; `aosp/hals/sensors/services/Service.cpp` is AOSP's `main_sensorservice.cpp` as a library.
- `aosp/hals/security/`: `keymint_service.cpp` is AOSP's software KeyMint `service.cpp`, `keystore2_main.rs` keystore2's main, `gatekeeperd_main.cpp` system/core/gatekeeperd's `main.cpp` (it includes the tree's `gatekeeperd.cpp`), `gatekeeper_service.cpp` includes the tree's software Gatekeeper sources (hardware/interfaces/gatekeeper/aidl/software); all Apache-2.0.
- `aosp/hals/camera/goldfish/`: device/generic/goldfish/hals/camera and hals/lib/debug/include/debug.h (Apache-2.0), unmodified apart from the patch in PATCHES.md (CameraDeviceSession.cpp 645 and CameraDevice.cpp 606 lines, as upstream).
- binary_translation 0044, 0045 (patches/aosp/frameworks/libs/binary_translation/): the idea and code shape of two Teto commits (github.com/denialwm/teto, branch droidloom, 3ba3e754 and 558c400f, Doctor Logix / the Droidloom Authors, Apache-2.0, a fork of DigitalisX64's translator); reimplemented in a few lines each, nothing copied as a file. Not taken: Teto's JNI table isolation (our base has its own), FPCR rounding, ptrace regsets, linker64 redirects.
- binary_translation 0063 (patches/aosp/frameworks/libs/binary_translation/): DigitalisX64 platform_frameworks_libs_binary_translation android17 commit e680eae6 (kuloPo, 2026-11-01, Apache-2.0 like the rest of the fork), whole, behind an apklayer knob.
- binary_translation 0022 (patches/aosp/frameworks/libs/binary_translation/): code from github.com/kuloPo/platform_frameworks_libs_binary_translation (the Kemu emulator's fork of DigitalisX64's translator; commits ae5358b1, fb941b4d, 8e1b5512, 3b98206b; Apache-2.0 file headers as upstream; Kemu's own code is GPL-2.0-or-later per its LEGAL.md, the fork's licence file was not found: 404 on LICENSE).

- `runtime/host/java/apklayer/host/AndroidHardcodedSystemProperties.java`: AOSP libcore `libart/src/main/java/java/lang/AndroidHardcodedSystemProperties.java` (Apache-2.0), package adapted for the guest property view.
- `runtime/host/java/apklayer/host/PropertiesWithNonOverrideableDefaults.java`: extracted from AOSP libcore `ojluni/src/main/java/java/lang/System.java` (GPLv2 with Classpath Exception), original notices retained; package and visibility adapted.

- `runtime/patches/dalvik/system/{BaseDexClassLoader,PathClassLoader}.java`: AOSP libcore `dalvik/src/main/java/dalvik/system/` at local LineageOS libcore commit `4ebfb391ee0109d16abe6e2bc965724b940928c5` (Apache-2.0). Original headers retained. Thin adaptations register parallel loading on HotSpot, delegate converted class/resource lookup, and replace unavailable sun.misc.CompoundEnumeration with equivalent lazy iteration.

- Guest environment implementation (`patches/bionic_translation/0067-isolated-guest-environment.patch`): AOSP bionic `libc/bionic/env.cpp`, local LineageOS commit `ff3bb041547924ac1a7504e4b3bd3ea18169ca2f`; BSD 3-clause (UC Regents 1987/1993), license retained in the copied file. Adapted for private guest storage and host pthread locks; native-bridge delegation and initial environment snapshots are apklayer additions.

- Native exec argument collection (`patches/bionic_translation/0068-guest-exec-environment.patch`): adapted from AOSP bionic `libc/bionic/exec.cpp`, local LineageOS commit `ff3bb041547924ac1a7504e4b3bd3ea18169ca2f`; BSD 3-clause (UC Regents 1991/1993), license retained. Guest environment selection and delegation to the existing shared executable search are apklayer integration.

- Guest process launches (`patches/bionic_translation/0069-guest-process-launch.patch`, libc/libc-spawn.cpp): AOSP bionic `libc/bionic/spawn.cpp` (attribute and file-action records and accessors), `libc/bionic/system.cpp` and `libc/stdio/stdio.cpp` (popen, fclose's wait), local LineageOS tree; BSD 2-clause (The Android Open Source Project 2017), license retained. The conversion to glibc's spawn objects, the parent-side PATH search and the FILE/pid table are apklayer integration.

- ReBAR buffer placement (`patches/angle/0008-prefer-rebar-memory-for-dynamic-buffers.patch`): imported unchanged from waydroid-nvidia (`github.com/Shiro836/waydroid-nvidia`, `angle/patches/0001-Vulkan-Prefer-ReBAR-memory-for-dynamic-buffers-on-discrete-GPUs.patch`), which modifies Google ANGLE; BSD-3-Clause (ANGLE), as its `angle/patches/` are. Applies cleanly on apklayer's pinned ANGLE revision; the x86_64/x86/host libraries in `runtime/angle` were rebuilt with it (only the libGLESv2 libraries changed).

- Gamepad key layouts (`runtime/host/resources/keylayout/*.kl`): AOSP `frameworks/base/data/keyboards` (Generic, Xbox 360/One, DualShock 4, DualSense, Switch Pro), local LineageOS commit `ff3bb041547924ac1a7504e4b3bd3ea18169ca2f`; Apache 2.0, headers retained, unmodified. Read by `HostGamepad.java`.

- FSR 1 EASU/RCAS (`bridge/shell/sharpen_fsr.h`, GLSL for GLES2): AMD FidelityFX Super Resolution 1, `ffx_fsr1.h` (and `ffx_a.h` for the helper functions) from github.com/GPUOpen-Effects/FidelityFX-FSR (`ffx-fsr/`, master as of 2026-11-23, MIT, (c) 2021 Advanced Micro Devices), read from a scratch download and not vendored. Exact (2026-11-23 port, line by line from FsrEasuF/FsrEasuTapF/FsrEasuSetF/FsrRcasF): the 12-tap pattern, the luma (`b*0.5 + (r*0.5 + g)`), the bilinear-weighted direction and length accumulation, the direction normalisation and zero guard (1/32768), the length shaping, the kernel stretch, the lobe `0.5 + ((1/4 - 0.04) - 0.5) * len` (apklayer: the 0.5 shrinks by up to 0.3 in calm areas, docs/PATCHES.md), the clipping point, the 2/5 and 25/16 polynomial weights, the min/max of the four nearest texels, RCAS's ring min/max limiter, FSR_RCAS_LIMIT (0.25 - 1/16), the resolve; the sharpness constant is FsrRcasCon's exp2(-stops) (default 0.2 stops = 0.87, our render-sharpness medium; low 1 stop, high 0 stops, off no RCAS). Differs: the EASU luma is taken on the 8 bit lattice (`floor(c * 255 + 0.5)`, what the reference's gather of 8 bit texels sees; the sampler's unorm conversion is off by ~1e-4 on NVIDIA and turned equal lumas into a direction tie break), the RCAS result is clamped to the 5-tap cross's range widened by 2% (`HALO_OV`; the reference only keeps it inside 0..1), equal-texel early-outs that give the same output, the gather4 loads are twelve texel-centre fetches (the same texels), the approximate rcp/rsq (APrxLoRcpF1, APrxLoRsqF1, APrxMedRcpF1) are exact divisions and inversesqrt, the zero guards in RCAS's divisions (the reference relies on the GPU's max() ignoring NaN), the math in mediump like the reference's 16 bit path (FSR_EASU_H / FSR_RCAS_H) but with normal-range guards (epsilons 1/16384, the direction scaled by 16 before its length test; 2026-12-10), no `FsrRcasInput` transfer function (the apps' buffers are gamma encoded, the perceptual space the reference wants), FSR_RCAS_DENOISE is ON (the reference ships it off); the lobe is also scaled down in busy texture (`BUSY_LO`/`BUSY_HI`, total variation of the 3x3 against its range; not AMD's); the earlier private tweaks (sharper EASU lobe 0.25 - 0.10, gradient-coherence stretch, RCAS fade in low contrast, ratio-dependent sharpness) were removed. Not AMD's: the source-larger-than-output average in FS_UP (FS_DOWN: Lanczos 2 area filter in light, gamma 2.0).
- SMAA 1x (`bridge/shell/sharpen_smaa.c`, `sharpen_smaa_fs.h`, `sharpen_smaa_area.h`, `sharpen_smaa_search.h`, `tools/gen/smaa/*.glsl`): iryoku/smaa (github.com/iryoku/smaa, MIT, Copyright (C) 2013 Jorge Jimenez, Jose I. Echevarria, Belen Masia, Fernando Navarro, Diego Gutierrez). The shaders are a GLSL ES 1.00 port of SMAA.hlsl, the area and search tables are `Textures/AreaTex.h` and `SearchTex.h` verbatim (with their MIT notice); presets from SMAA.h.
- CMAA2 (`bridge/shell/sharpen_cmaa.c`, `sharpen_cmaa_cs.h`, `tools/gen/cmaa/cmaa.comp`): GameTechDev/CMAA2 `CMAA2.hlsl` (MIT, Copyright (C) 2018 Intel Corporation), ported to GLSL ES 3.10 compute; quality presets from `CMAA2_STATIC_QUALITY_PRESET`.

- Snapdragon Game Super Resolution 1 (`bridge/shell/sharpen_fast.h` FS_FAST, `render-filter fast`, 2026-12-12): Qualcomm Innovation Center, BSD-3-Clause, github.com/SnapdragonStudios/snapdragon-gsr `sgsr1_shader_mobile.frag`, taken from our own GLES2 port that was in `sharpen.c` until bd3546e8 (not downloaded again). Exact: the 12 taps, the mean of the four nearest, `std = 2.181818 / sum`, `weightY` with `fastLanczos2` and the 0.55 distance factor, the clamp to the four nearest, the delta limit 23/255. Differs (docs/PATCHES.md): textureGather is point fetches of the same texels (external images have no gather), the kernel's weights (from green) are applied to r, g and b, the base is a bilinear computed from the four nearest, the edge gate is their green range through smoothstep(2/255, 6/255), the sharpening factor is `1 + render-sharpness` and fades out with the busy-texture test, which also keeps the bilinear base there. SGSR 2 needs motion vectors and depth and is not used.
- Neural upscaler experiment (`tools/nnup/weights/*.npz`, not shipped yet): ESPCN_x2 from fannymonori/TF-ESPCN and FSRCNN_x2 / FSRCNN-small_x2 from Saafke/FSRCNN_Tensorflow, both Apache-2.0, converted from their frozen graphs; see `tools/nnup/weights/README.md`.
- Neural upscaler network (`bridge/native/nn/student.bin`, shipped in `share/apklayer/bridge/native/nn/`): a small student distilled from nagadomi/waifu2x `upconv_7` (photo, MIT, Copyright (c) 2015 nagadomi) on local images (tools/nnup/distill.py), then fine-tuned (2026-12-11, tools/nnup/gametrain.py) on frames of Xiph's public-domain game recordings (media.xiph.org/video/derf/twitch/: CSGO, GTAV, Fallout 4, Minecraft, Rust; Witcher 3 held out) and on synthetic UI pictures drawn with the system's Liberation, DejaVu and Noto fonts (training only, nothing of them is in the weights' file); its output is derived from that model, so its MIT notice applies. `tools/nnup/weights/*.npz` (ESPCN, FSRCNN, Apache-2.0) are evaluation references only and are not shipped.
- Test only, not vendored: `tests/hals/astc-bc` builds against an astc-encoder source tree (Apache-2.0, ARM; its astcenc library and its bundled stb_image, public domain/MIT) given on the command line (ANGLE's `third_party/astc-encoder` or the prebuilts' `common/gfxstream/third_party/astc-encoder`); nothing of it is copied into the repo.
- Not vendored: `bridge/arm32` builds against Dynarmic (`github.com/Vita3K/dynarmic` e6fc9c5d, 0BSD; its bundled fmt, mcl, xbyak, zydis, robin-map) given on the command line (docs/ARM32.md). Shipped in the prebuilts' `x86_64/arm32-bridge`, with their licences in its `LICENSES`.

- androidx.print:print 1.0.0 (classes.jar) and androidx.annotation 1.6.0, Apache-2.0: `tests/apps/{hello-print2,apklayer-print-handler}/jars/` (test apps that use PrintHelper; from the local Gradle cache).
