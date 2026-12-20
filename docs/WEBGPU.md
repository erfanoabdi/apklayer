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

## Run on a real GPU (not done here)
`tests/run webgpu` on the owner's x86 PC or a GPU MacBook. Not run in this task: no APK or GPU host was used; code only type-checked.
