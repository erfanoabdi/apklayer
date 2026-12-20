# WebGPU in the WebView (investigation, 2026-12-20)

Status: **not verified to work.** The switch to try it exists; success can only be asserted on a real-GPU host (UTM has no Vulkan presentation).

## What apklayer uses
- Provider `com.android.webview` (the LineageOS/AOSP `webview.apk`, installed by `apklayer setup` step `webview` from the prebuilts' `system-apps/webview.apk`; INSTALL.md section 6). Its Chromium version is not recorded in this repo and no APK is on the Mac: read it from the app's `[wv] created ... userAgent=` line (`Chrome/<version>`) of group `webview`.
- Chromium reads its switch file `/data/local/tmp/webview-command-line` (`webview <switches>`) only on an eng/userdebug build; apklayer fakes userdebug for the provider's creation (ShadowHostWebViewFactory.getProvider) and the CLI writes the file in the instance's own /data (`cli/run.cpp`, `webviewSandboxOff`: `--no-sandbox --disable-seccomp-filter-sandbox`).

## What WebGPU needs (from Chromium's documents, standard web search, not checked against this APK)
- Dawn is part of the Chromium GPU code; on Android it runs on Vulkan 1.1+ (Android 12+ for Chrome; OpenGL ES backend `--use-webgpu-adapter=opengles` experimental since Chrome 127 for devices without Vulkan 1.1).
- Chrome shipped WebGPU on Android in 121. For WebView, the blink-dev intents say WebGPU is available in WebView; WebGPU Compatibility mode lists WebView from M146 (origin trial before). Whether a given WebView build has it enabled by default depends on the milestone; an older build needs `--enable-unsafe-webgpu` (and `--enable-features=Vulkan`) and may still lack WebView support. **A provider older than about M121 cannot do it; a newer one must be fetched** (who: the owner, from the LineageOS tree: the tree's Chromium WebView prebuilt version decides; a newer APK drops into `prebuilts/<abi>/system-apps/webview.apk`, no native rebuild).
- WebGPU needs a secure context: the probe page uses base URL `https://probe.example/`.

## What our side exposes
- Vulkan HAL (`aosp/hals/graphics/vulkan`) raises the app's requested API version to at least 1.1 (Driver.cpp) and forwards the host driver's device; the version and extensions are the host GPU's (plus our ASTC/ETC2 emulation). Dawn's required extensions are not checked against it: needs a real run (`adb`-style logcat of the renderer, `chrome://gpu` equivalent is not reachable).
- Risk: the WebView's GPU process runs inside the apklayer host JVM stack; Chromium's own Vulkan init (`--enable-features=Vulkan`) and Dawn's external-memory/ycbcr needs (VK_ANDROID_external_memory_android_hardware_buffer, VK_KHR_sampler_ycbcr_conversion) must be offered by the HAL. Unknown until run.

## What was added
- Setting `webview-flags` (`apklayer config set webview-flags "--enable-unsafe-webgpu --enable-features=Vulkan" [--app PKG]`, env `APKLAYER_WEBVIEW_FLAGS`): appended to the switch file at app launch. Limit: one file per instance, the latest launch's flags win (a per-app value applies only while that app is the latest to start).
- hello-wvprobe `-Dhello.wvgpu=1`: page logs `navigator.gpu`, `requestAdapter()` and adapter info; the app prints `[wg] PASS|FAIL <detail>` (`gpu:none` = API not exposed: provider too old or flag not read; `gpu:noadapter` = Dawn found no usable Vulkan device).
- Group `webgpu` (optional): `tests/run webgpu`; `WEBGPU_FLAGS` env overrides the switches.

## Run (2026-12-20, Parallels, software Vulkan: llvmpipe/lavapipe, Mesa 25.2; the real-GPU x86 PC was not reachable from the Mac's network)
Provider Chrome/156.0.8078.47. `tests/run webgpu` (hello-wvprobe `-Dhello.wvgpu=1`; the page now also runs a compute shader, v[i] = v[i]*2+1 over 64 floats, and prints `[wg] PASS gpu:ok compute=64 values correct ...`).
- `--enable-unsafe-webgpu --enable-features=Vulkan` (the group's default): the renderer's native code crashes (exit 139, in libhwui). Not pursued.
- `--enable-unsafe-webgpu` alone: `navigator.gpu` exists and `requestAdapter()` returns an adapter on llvmpipe; `requestDevice()` fails: Dawn "vkCreateDevice failed with VK_ERROR_EXTENSION_NOT_PRESENT" (loader: VK_EXT_image_drm_format_modifier not supported by the selected physical device).
- `--use-webgpu-adapter=opengles`: `requestAdapter()` gives null.
- Cause (found by reading, host `vulkaninfo` shows lavapipe lists VK_ANDROID_external_memory_android_hardware_buffer itself): Driver.cpp passed the host's AHB extension through, createDevice maps that name to the dma-buf extensions lavapipe lacks. Fix written in `aosp/hals/graphics/vulkan/Driver.cpp` (the host's entry is dropped unless hardwareBufferSupported): **not built and not run** (HAL builds are on the build server, off limits in this task). After a build: `APKLY_VM_CONF=<conf> WEBGPU_FLAGS="--enable-unsafe-webgpu" tests/run webgpu` (set `WEBGPU_FLAGS` in APKLY_VM_ENV) must print `[wg] PASS gpu:ok compute=64 ...`; on the Intel PC also try the group's default flags.

## Review of the HAL fix and state of the run (2026-12-20, later)
- Review: hiding the host's own AHB extension is right. Dawn (Vulkan backend) offers shared textures over AHB on Android only when the device lists VK_ANDROID_external_memory_android_hardware_buffer; with it listed Dawn also enables VK_EXT_image_drm_format_modifier and the dma-buf memory extensions, which lavapipe lacks. The HAL re-adds the name only when `hardwareBufferSupported(physical)` (dma-buf extensions present), so a host that has them (Intel/AMD) keeps AHB sharing; lavapipe gets Dawn's no-AHB path, enough for compute. Nothing else needs emulating for compute.
- Baseline reproduced on Parallels with the old HAL (`[wg] FAIL gpu:error ... requestDevice ... VK_ERROR_EXTENSION_NOT_PRESENT`, loader: VK_EXT_image_drm_format_modifier). Setup that worked: tree `~/apklayer-wgpu` (prebuilts = `cp -al ~/prebuilts`, the only copy that passes `tools/check-prebuilts.sh`), JDK 25 put first in PATH through APKLY_VM_ENV (the meson build bakes /usr/bin/java at configure time: delete `b/` after a wrong first run), `WEBGPU_FLAGS=--enable-unsafe-webgpu`.
- The fixed library is NOT built yet: see CHANGELOG build log (empty `vendor/apklayer/.find-ignore` hides the tree from Soong; a kernel checkout in `kernel/xiaomi/sm8350` broke Soong's namespace import). The PASS line is still open.

## MacBook Intel + AMD (2026-12-20, real Vulkan: RADV NAVI14, ANV UHD 630; KDE Wayland)
`tests/run webgpu` with `--enable-unsafe-webgpu` (and `--ignore-gpu-blocklist`, `--use-webgpu-adapter=opengles`): `navigator.gpu` exists, but `requestAdapter()` gives null for every option (default, high-performance, low-power, compatibility, forceFallbackAdapter) on both GPUs: no adapter at all, so the lavapipe Driver.cpp fix is not the cause here. With `--enable-features=Vulkan` Chromium logs "Vulkan not supported with in process gpu" and "GrContext creation failed", then the app crashes (SIGSEGV). Chromium's own logs do not reach the output (vmodule ignored), so the reason Dawn finds no adapter in the in-process GPU of the WebView is not yet known. The probe page now tries the options above and reports which worked (`core`/`compat`).
