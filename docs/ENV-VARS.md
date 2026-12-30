# Environment variables and JVM properties

A user sets **settings** (below), in the manager's Settings page (global, and per app in the app's page; GLES ANGLE is in Hardware) or with
`apklayer config list | get KEY | set KEY VALUE | unset KEY [--app <package>]`. They live in `~/.config/apklayer/config` (`key=value`, or
`<package>:key=value`), one table in `cli/config.cpp` feeds the CLI and the manager. Every apklayer command reads the file, and the launcher hands a
setting on to the runtime as the variable of the table's second column; a variable already set in the environment wins over the file (that is how
the debug switches and the tests work).

Nothing else is a user option. The rest of this page is for people who work on apklayer.

## Settings (the manager, `apklayer config`)

| key | variable | default | what it does | per app |
|---|---|---|---|---|
| `gl-hide` | `APKLAYER_GL_HIDE` | empty | GL extensions hidden from Android code (a driver that advertises a format it decodes wrongly) | yes |
| `gles-claim` | `APKLAYER_GLES_OVERRIDE` | auto | auto: apps are told OpenGL ES 3.2 where the host driver is older but copes; off: the driver's version | |
| `gles-angle` | `APKLAYER_GLES_ANGLE` | auto | auto, off: native GLES (NVIDIA too since 2026-12-26); on: ANGLE on the selected GPU. ANGLE enables Vulkan presentation for its Vulkan renderer, even when the general Vulkan setting is off | |
| `vulkan` | `APKLAYER_VULKAN_PRESENT` | auto | auto: Vulkan where the host can present; off: none; on: also where the probe finds no device | yes |
| `aot` | `APKLAYER_AOT` | on | JDK 25 AOT cache for the app JVMs; off: the class data cache only | |
| `jvm-mem` | `APKLAYER_JVM_MEM` | tuned | tuned: apklayer's heap and compiler sizing; default: the JVM's own | yes |
| `game-memory` | `APKLAYER_GAME_MEMORY` | auto | auto: while a game runs (`gamemode`, or a Unity, Unreal, Godot or Cocos library in the app) the instance keeps no spare JVM, ~150 MB less; it is prepared again when the game ends; on: this app counts as a game; off: it does not | yes |
| `jvm-compiler` | `APKLAYER_JIT` | c1 | c2: the app's JVM (window, spare, component host) has HotSpot's full tiering, C2 thresholds 4x the defaults and no AOT training replay: hot Java 2-2.6x faster, start ~15% slower, 35-65 MB more per app; c1: C1 only, as the hub | yes |
| `jvm-options` | `APKLAYER_JOPTS` | empty | extra JVM options, space separated | yes |
| `java` | `APKLAYER_NATIVE_JAVA` | the system's Java 25 | the java the apps run on (a phone's small root file system) | |
| `permissions` | `APKLAYER_PERMISSIONS` | ask | grant: every runtime permission an app requests is granted without the prompt | yes |
| `proc-view` | `APKLAYER_PROC_VIEW` | app | host: /proc as the host has it, not only the app's own processes | yes |
| `status-view` | `APKLAYER_STATUS_VIEW` | app | host: a translated (arm64 on x86_64) app's /proc/<pid>/status keeps the x86 kernel's lines (x86_Thread_features*, untag_mask, 32 Mems_allowed groups); default is an arm64 kernel's | yes |
| `etc-view` | `APKLAYER_ETC_VIEW` | app | host: the host's /etc | yes |
| `cpufreq-view` | `APKLAYER_CPUFREQ_VIEW` | app | host: the host's /sys/devices/system/cpu/cpu<N>/cpufreq and cpu_capacity files (x86_64 hosts: apps see none by default) | yes |
| `pts-view` | `APKLAYER_PTS_VIEW` | app | host: all of the host's terminals | yes |
| `raw-syscall-view` | `APKLAYER_RAW_SYSCALL_VIEW` | on | off: an app's own system calls see the host's /proc, /etc and identity | yes |
| `webview-provider` | `APKLAYER_WEBVIEW_PROVIDER` | Chromium when installed | none, or the package of a provider | yes |
| `camera-mount` | `APKLAYER_CAMERA_MOUNT` | none | `[NAME:]DEGREES` the PipeWire cameras are turned on the display (portrait monitor: 90); the provider option `mount=` wins | |
| `audio-output` | `APKLAYER_AUDIO_TARGET` | the default sink | the PipeWire/PulseAudio sink apps play to | |
| `keystore-pam-service` | `APKLAYER_PAM_SERVICE` | login | the PAM service (/etc/pam.d) that checks the lock screen's password; any stack works (sssd, LDAP, FreeIPA); `apklayer-pamcheck` | |
| `audio-input` | `APKLAYER_AUDIO_TARGET_IN` | the default source | the source apps record from; a sink's name: its monitor, which is also what a playback-capture `AudioRecord` reads (docs/ANDROID-AUTO.md "Audio") | |

Not here on purpose: the window style, colour scheme and the other host settings are `apklayer settings` (live in a running instance, also in the
manager); the instance's GPU, binder, hardware providers and Android properties have commands of their own (`gpu`, `binder`, `providers`, `prop`).

## Debug (stay environment variables, never documented to users)

Read where they are needed; set them for one command (`APKLAYER_RUNTIME_DEBUG=1 apklayer run <package>`).

| variable | effect |
|---|---|
| `APKLAYER_RUNTIME_DEBUG` | start-up timeline on stderr, the shell's and HAL's frame lines, every log line the runtime would drop |
| `APKLAYER_LOGCAT` | the app's android.util.Log on its output (also `-Dapklayer.logcat=true`) |
| `APKLAYER_CRASH_TRACE` | frame-pointer chain on SIGSEGV/SIGABRT (the launcher sets it to 1) |
| `APKLAYER_DUMP_ON`, `APKLAYER_DUMP_ABORT` | the first log line containing the text prints the JNI/native state; with ABORT the process aborts there |
| `APKLAYER_JNI_EXC`, `APKLAYER_JNI_ROUTE_DEBUG` | pending Java exception after a JNI call from native code; the JNI system route |
| `APKLAYER_PATHS_DEBUG`, `APKLAYER_RAW_SYSCALL_DEBUG`, `APKLAYER_LINKER_DEBUG` | the path layer's, the raw-syscall filter's, the linker's trace |
| `APKLAYER_BINDER_DEBUG`, `APKLAYER_BINDERD_DEBUG` | the userspace binder route's and its daemon's trace |
| `APKLAYER_DEBUG_INPUT` | the shell logs focus changes and key codes |
| `APKLAYER_PTRACER` | allow ptrace by any process (gdb, strace) |
| `APKLAYER_PRESENT_FENCE` | `gpu`: no sync object for presents (HAL tests) |
| `APKLAYER_CDS` | `off`: no class data sharing archive (a corrupt archive) |
| `APKLAYER_GST_AMC` | keep the Android-MediaCodec GStreamer elements on Halium |
| `APKLAYER_CODEC_VP9_SOFTWARE` | `1`: host VP9 always through libvpx (vp9dec), also where a hardware (VA, nvcodec) VP9 decoder exists (A/B, 2026-12-10) |
| `APKLAYER_CODEC_VIDEO_META` | `0`: the host decoder's appsink does not offer GstVideoMeta (decoders copy into the default layout again; A/B) |
| `APKLAYER_CODEC_SYNC_VPX` | `1`: Codec2 VP8/VP9 on the old synchronous HostDecoder (waits for each picture); for the full old path add `APKLAYER_CODEC_VP9_SOFTWARE=1` |
| `APKLAYER_COMPOSITOR_GPU` | the compositor's GPU (id or render node), where its dmabuf feedback names none (a nested or virtual KWin) |
| `APKLAYER_BACKEND` | `auto` (default) `wayland` `x11` `nested`: where windows go; on an X11 desktop without Wayland 12to11 is started (docs/X11.md) |
| `APKLAYER_GPU` | the instance's GPU for one command (the persistent choice is `apklayer gpu set`) |
| `APKLAYER_GPU_PRIORITY` | unset or `low`: app processes (Android app uids) create their GL contexts at `EGL_CONTEXT_PRIORITY_LOW_IMG` and their Vulkan queues at global priority LOW where the host driver offers it (aosp/hals/graphics/GpuPriority.h), so SurfaceFlinger, the shell's filter and framegen and the desktop compositor go first on a busy GPU; logcat `apklayer.egl` / `apklayer.vulkan` "GPU priority: ..." says what the driver gave. `default`: no priority asked (the earlier behaviour, the A/B switch) |
| `APKLAYER_VULKAN_TEXTURE_EMULATION` | ASTC/ETC2 emulation of the Vulkan HAL on a device without them (TextureEmulation.cpp): `0` off, `force` on every device (group `vulkan-textures`) |
| `APKLAYER_VULKAN_TEXTURE_BC` | emulated 2D ASTC (TextureBc.h): on a device that samples BC and has the transcoder's needs (BC3 storage-compatible views, clustered/shuffle subgroups of 16 or more; not Intel) the output image is BC3/BC3_SRGB, transcoded on the GPU (a quarter of RGBA8's memory and sampling bandwidth, lossy: ~42 dB on photos, near a CPU BC1 encoder); `0`: RGBA8 as before (A/B switch). 1D/3D ASTC, ETC2 and `APKLAYER_VULKAN_ASTC_DECODER=old` keep RGBA8 |
| `APKLAYER_GLES_ASTC_BC` | `0`: native GLES on an AMD GPU keeps Mesa's RGBA8 decode of ASTC; by default the CLI (cli/env.cpp) sets Mesa's driconf `transcode_astc=true` for the Android processes on AMD (radeonsi has no ASTC; Mesa then transcodes ASTC to BC3/DXT5 on the GPU; Mesa 23.1+, in Debian 13's 25.0.7). A `transcode_astc` already in the environment is kept |
| `APKLAYER_VULKAN_TEXTURE_REDECODE`, `APKLAYER_VULKAN_TEXTURE_REGION` | emulated ASTC/ETC2 (compressed_image_info.cpp): `REDECODE=1` decodes again at a barrier from a read-only layout (default: no decode, the blocks cannot have changed); `REGION=0` decodes whole mip levels after a copy (default: only the 8x8 groups the copies of that command buffer wrote) |
| `APKLAYER_VULKAN_TEXTURE_TRACE` | `1`: log each emulated ASTC/ETC2 image's creation, memory requirements, bind, views, copies and decodes, and any image with size-0 requirements; `nodecode` (diagnostic): also skip the decoder |
| `APKLAYER_GFX_LINEAR` | Unset on AMD and Intel: a GPU-render buffer gets an explicit single-plane tiled modifier that EGL and the host's Vulkan drivers of that GPU import (for a buffer that may reach the compositor, only one the compositor lists), else LINEAR. `1`: always LINEAR where GBM makes one (the off switch of the tiled buffers). `0`: GBM's own implicit layout, exported without a modifier: on RADV that scrambles the picture into tiles (Endfield), diagnostic only; it is the default on NVIDIA |
| `APKLAYER_GFX_AMD_LINEAR_MOD` | AMD only. Unset: a CPU-drawn (USE_LINEAR) buffer is allocated with the explicit modifier LINEAR, so it is exported as modifier 0 and not as radeonsi's implicit DRM_FORMAT_MOD_INVALID (the mapper's direct mmap and shadow paths, the shell's Vulkan filter and ZeroFG then take it without a copy). `0`: the old plain `gbm_bo_create(USE_LINEAR)`, the A/B switch. A buffer for another GPU always keeps the plain call |
| `APKLAYER_GFX_SHADOW` | Unset: a tiled buffer a process draws with the CPU and the driver cannot map (a software-rendered window on NVIDIA, or under ANGLE) keeps a CPU copy between locks (bridge/hals/graphics/shadow.c): it is read through the GPU once, at its first write lock; later locks return the copy and each unlock only uploads it. `0`: every lock reads the whole buffer back through the GPU again (the earlier behaviour; use it if a buffer that is also GPU-rendered shows old pixels after a CPU lock). Also a LINEAR single-plane RGB buffer the app draws with the CPU (CPU write-often, no GPU render/data, video, camera or protected use: perf5 redraw) gets a cached copy at its first write lock, as the driver's dma-buf mmap of it is uncached (33 MB/s reads on NVIDIA); unlock writes back the locked rows. `=0` turns both off |
| `APKLAYER_GFX_DCC`, `APKLAYER_GFX_VK_CHECK` | the tiled GPU-render buffers and GLES window surfaces above (bridge/hals/graphics/modifiers.c `apklayer_gfx_metadata_planes`): unset, AMD (amdgpu) also takes modifiers with metadata planes (DCC: every plane travels in the gralloc handle and every reader passes them all, CHANGELOG 2026-12-10 amdperf3/dcc), other GPUs single-plane ones only; `DCC=0` single-plane only everywhere (the off switch); `DCC=1` metadata planes on any GPU (Intel CCS too: not checked on an Intel host). A modifier is kept only when the host's Vulkan drivers list it with GBM's plane count. `VK_CHECK=0` skips the check against the host's Vulkan drivers (vkmodifiers.c) and takes EGL's list alone |
| `APKLAYER_GFX_WINDOW_MODIFIERS` | AMD and Intel (Mesa), native GLES apps. Unset: an EGL window surface's gbm_surface (aosp/hals/graphics/egl/EglWindow.cpp) is made with the explicit tiled modifier the graphics HAL picks for a scanout GPU-render buffer of that size (`apklayer_gfx_window_modifiers`, modifiers.c; the same list as `APKLAYER_GFX_LINEAR` unset, probed at the window's size), instead of Mesa's implicit layout (radeonsi: tiled, exported without a modifier; iris on Arc, Meteor Lake and later: LINEAR). `0`: the plain `gbm_surface_create` as before (the A/B switch). Also off with `APKLAYER_GFX_LINEAR` set, under ANGLE, on a GPU that is not the compositor's, when the compositor lists no tiled modifier, and on NVIDIA |
| `APKLAYER_COMPOSITOR_MODIFIERS` | the compositor's 8888 format/modifier pairs (`fourcc:modifier` hex words) the graphics HAL picks a scanout buffer's tiled modifier from. Set by the CLI from the shell's query and cached in `$XDG_RUNTIME_DIR/apklayer-compositor-modifiers` under the compositor socket's identity (a restarted or other compositor is asked again; a failed query is not cached). Set it yourself to override; `-` or an empty value: none (scanout buffers stay LINEAR). Clear the cache by deleting that file |
| `APKLAYER_FRAMEGEN_ZFG_SHARP` | frame generation: sharpening (CAS) of the generated pictures, `0` (default, none) to `1`; `0.6` was the default until 0.5.23 |
| `APKLAYER_FRAMEGEN_ENGINE` | frame generation's engine: unset or `reallyzero` ZeroFG's economy engine, `zero` its quality engine, `apklayer` our motion pass alone, `feather` our cheap one for every window (without half-float targets ZeroFG). For an app, `apklayer run` sets `feather` from the setting framegen-engine and the graphics HAL tells the shell |
| `APKLAYER_SHARPEN_UP` | `feather`: our cheap upscaler in SGSR 1's place for every window (a test knob; the setting is render-filter feather); the shell reads it at its start |
| `APKLAYER_SHARPEN_GATHER` | `0`: SGSR 1 (render-filter sgsr1) by point fetches also where textureGather works (a test knob) |
| `APKLAYER_SHARPEN_BUDGET_MS`, `APKLAYER_SHARPEN_WAKEFD` | the shell's render filter: SGSR 1's time budget per frame (default 16 ms of GPU time by timer queries, the fence's wall time where they do not work; after 12 frames in a row over it the window is shown unfiltered until its size changes; `0` turns the guard off); `0`: the main loop polls every 2 ms while a filter job runs instead of being woken by the render thread's eventfd |
| `APKLAYER_SHARPEN_FP16`, `APKLAYER_SHARPEN_PASSTIME` | the shell's render filter, GLES backend (A/B and measuring knobs): `FP16=0` runs RCAS, the neural upscaler's sharpening, in 32 bit (default: its math in mediump, which Mesa's radeonsi / zink run as 16 bit; positions stay highp); `PASSTIME=N`: SGSR 1's GPU time (timestamp queries) averaged and logged every N frames; it waits for the results each frame, so only for measurements |
| `APKLAYER_FRAMEGEN_STILL` | frame generation makes no pictures where nothing moves: a pair is still when at most this many of a thousand 16x16 blocks changed (default 0: none); `off`: always generates |
| `APKLAYER_FRAMEGEN_LIGHT` | on a dedicated GPU, frame generation's cheaper pictures (our motion pass alone): `0` never, `1` always (default: while another load fills the GPU) |
| `APKLAYER_FRAMEGEN_TRACE` | a file that gets one line per game frame, callback and picture (`tests/vm/framegen-load.py` reads it) |
| `APKLAYER_FRAMEGEN_MIDS` | `1`: one picture between ZeroFG and GL instead of two in turn (a test knob) |
| `APKLAYER_FRAMEGEN_NEWEST` | `0`: in-between pictures also behind a game that fills the GPU (default: its newest frame alone there, `fgc_newest`) |
| `ANGLE_SPLIT_RENDER_PASS_MS` | ANGLE on NVIDIA: a long render pass is submitted in pieces of about so many ms, so that the compositor and frame generation get the GPU in between; `0` off (default: `2` with frame generation on, else off) |
| `APKLAYER_FRAMEGEN_ZFG_FLOW`, `_ZFG_CAND`, `_ZFG_HALO`, `_ZFG_LIGHT`, `_ZFG_DIRECT`, `_ZFG_WAIT`, `APKLAYER_FRAMEGEN_HYBRID` | ZeroFG's test knobs (all `APKLAYER_FRAMEGEN_...`), default on an integrated / a dedicated GPU: `FLOW=width,steps[,coarse patch step]` 640,6 / 640,6 (480,6,6: 0.3 ms less on the Adreno 732, HUD text breaks at 720p); `CAND` final-pass candidates 0 / 0 (1 with `APKLAYER_FRAMEGEN_ENGINE=zero`), 2 is the full form; `HALO` occlusion halo disguise 0 / 1; `LIGHT` light final pass 1 / 0; `DIRECT=0` never lets ZeroFG write the output buffer itself; sharpens (where `_ZFG_SHARP` asks for it) in a GL pass, not in ZeroFG's submission; `WAIT=1` waits for ZeroFG's start instead of showing real frames meanwhile; `HYBRID` the weight of our motion pass's picture 0 / 0.5 |
| `APKLAYER_VULKAN_ASTC_DECODER` | `old`: the Vulkan HAL's ASTC emulation decodes per block with the old shader instead of the per-pixel default (diagnostic, Endfield's tiles on RADV) |
| `APKLAYER_BOOT_BROADCASTS`, `APKLAYER_MEDIA_WATCHES` | `0`/a package: BOOT_COMPLETED receivers; the hub's inotify budget |
| `APKLAYER_DISPLAY_WIDTH`, `_HEIGHT`, `_DPI` | the virtual display (720x1280, 320 dpi) |
| `APKLAYER_COND_SIGNAL` | bionic `pthread_cond_signal` (bionic_translation 0092): unset: one waiter (glibc's own) on glibc 2.41 and later, every waiter on older glibc (lost wakeups, BZ #25847); `0`: always every waiter (0015's broadcast); `1`: always one waiter |
| `APKLAYER_DISPLAY_SLICE_US` | the EEVDF scheduler slice in microseconds of the display path's processes (shell, binderd, SurfaceFlinger, composer, a launch's vdisplay sink), set by the CLI at their spawn (cli/util.cpp shortSlice; Linux 6.12+, no privilege; the kernel clamps it to 100-100000); default 100, `0`: the kernel's default slice |
| `APKLAYER_VULKAN_DISPLAY_TIMING` | `0`: the Vulkan HAL does not offer `VK_GOOGLE_display_timing` (default: offered with VK_ANDROID_native_buffer; Android's loader implements it: desired present times and the refresh cycle, no past presentation timings) |
| `APKLAYER_VDISPLAY_TIMES` | `1`: the virtual display prints `[vdisplay] t=<s%1000>.<us> frame N queued +0 woke +us acquired +us fenced +us presented +us` per presented frame (CLOCK_MONOTONIC, as the shell's `t=` lines): SurfaceFlinger's queueBuffer to the hand-over to the shell |
| `APKLAYER_VDISPLAY_RELEASE_WAKE` | `all`: every wl_buffer.release wakes the virtual display's present thread (default: only while a refused acquire waits for one) |
| `APKLAYER_MAPPER_META_KEEP` | `0`: the mapper maps a buffer's metadata page for each query and unmaps it after (default: mapped once at import, unmapped at free) |
| `APKLAYER_MAPPER_MAP_KEEP` | `0`: the mapper maps a buffer at every CPU lock and unmaps it at the unlock (default: a plain mmap of the buffer, LINEAR dma-buf or shared memory, is kept from its first lock until the buffer is freed; each lock and unlock only starts and ends the CPU access with DMA_BUF_IOCTL_SYNC) |
| `APKLAYER_MAPPER_LOCK_REGION` | `0`: an unlock writes the whole buffer back (a tiled CPU-drawn buffer's GPU upload on NVIDIA) (default: only the rows of the lock's access region, e.g. Surface.lockCanvas's dirty bounds) |
| `APKLAYER_COMPOSER_CLIENT_FENCE_WAIT` | `1`: the composer's present waits (up to 1 s, on SurfaceFlinger's main thread) for the GPU fence of a composition onto the headless primary display, as before (default: no wait) |
| `APKLAYER_COMPOSER_VSYNC_EVERY` | `N`: on a steady vsync grid only every Nth tick goes to SurfaceFlinger (default `1`: every tick; a settling timeline and the 2 s after a hotplug always get all) |
| `APKLAYER_VDS_DEVICE` | `0`: SurfaceFlinger composes every app window with RenderEngine as before (default: HAL virtual displays; the composer copies a window that is one opaque or premultiplied layer on the GPU, its crop into its display frame, scaled bilinear when the sizes differ, composer/VirtualDisplays.h; the kind of copy or the reason for RenderEngine is in the composer's log) |
| `APKLAYER_VDISPLAY_FULL_DAMAGE` | `1`: every window frame damages the whole window (default: the composer's layer damage goes to the shell) |
| `APKLAYER_VDISPLAY_DUMP` | `<dir>`: every frame a window shows is written to `<dir>/vdisplay-<stack>.rgba` (+ `.size`), for pixel checks (slow) |
| `APKLAYER_COMPOSER_SLOWER_HOTPLUG` | `1`: the composer sends SurfaceFlinger a hotplug for a slower output too (default: for a faster one only; RefreshHotplug.h) |
| `BERBERIS_HEAVY_DENY`, `BERBERIS_HEAVY_SKIP` | keep ARM64 instruction groups out of the heavy tier (`simd,fp,simdldst,ldst,excl,atomic,pair,single,lit,sp,ld,st,dpreg,dpimm,branch`), or skip heavy optimization passes (`loop,fwd,local,put,fold,dce,flags,vex,lea,nop,merge,cold,fwdblk,place`); default: none (every pass runs; 0081 removed 2026-11-28); bisecting a two-gear miscompile (binary_translation 0079). `BERBERIS_FLAGS=glibc-host-thread-id-handoff,disable-heavy-opts` skips them all (keep the first flag: apklayer sets it) |
| `BERBERIS_GUEST_AFFINITY` | `keep`: a guest's `sched_setaffinity` is applied again (property `berberis.guest_affinity`; default: answered 0 and not applied, binary_translation_lite 0289: Unity's big-core pinning crowded its threads onto four SMT cores) |
| `BERBERIS_HEAVY_DUMP` | file that gets each heavy region appended (`pc count words...`, hex), to replay a game's regions in a test (binary_translation 0082) |
| `APKLAYER_UNSTRIPPED` | a directory of unstripped libraries for `tools/debug/symbolize-trace.py` |
| `-Dapklayer.perf`, `.runms`, `.debugkeys`, `.debugwheel`, `.runtimetrace`, `.rawtraces`, `.traceroots`, `.tracebind`, `.tracestart`, `.traceuncaught` (every exception reaching the default uncaught handler, printed before the app's own handler, which may end the process: Play services), `.threads`, `.tracewindows` | JVM-side traces and the run time of a test launch (through the `jvm-options` setting) |
| `-Dapklayer.vsync.offmain=false` | a Java Choreographer on a looper other than main (Unity's) gets its vsync from the main run loop's clock advance again (default: the `apklayer-vsync-clock` thread delivers it at its time; LoopWake.java); through `APKLAYER_JOPTS` or the `jvm-options` setting |
| `-Dapklayer.loop.precise=false` | the window run loop's sleep rounded up to whole milliseconds again (default: the end of the last millisecond is parked, so a Java Choreographer's vsync is not up to 1 ms late) |
| `-Dapklayer.vsync.frames=false` | the main thread's Java Choreographer on the refresh-interval timer alone again (default: each frame waits for the shell's frame callback of the compositor, the timer only when none comes within two intervals; HostFrames.java). With `-Dapklayer.perf` the clock line counts compositor refreshes with 0/1/2+ Java frames and their phase, in both modes |
| `-Dapklayer.input.batch=false` | every pointer move goes to the app at once again (default: moves between two frames reach it as one MotionEvent with history at the frame's input callback, as InputEventReceiver batches them; HostMotionBatch.java) |
| `APKLAYER_SHADER_DISK_CACHE=0` | an app's EGL blob cache (ANGLE's shaders, program binaries, Vulkan pipeline cache) and Skia's shader caches stay in memory (default: kept in the app's code_cache, as Android's setupGraphicsSupport) |
| `APKLAYER_GFX_EGL_RELEASE=1` | the graphics HAL ends its EGL display after each modifier query (cli/stack.cpp sets it for the allocator only, which then does not keep the GPU driver loaded) |
| `APKLAYER_THP=system` | the host's transparent huge page policy for an instance's processes (default: huge pages only where a process asks, PR_THP_DISABLE_EXCEPT_ADVISED, kernel 6.18 on) |
| `APKLAYER_RENDER_FILTER` | the app's render filter, set by `apklayer run` from the setting render-filter: `off` (also empty or unset), `neural`, `feather` (our cheap upscaler), or `fast` = SGSR 1; any other value also means SGSR 1 |
| `APKLAYER_SHARPEN_AA`, `APKLAYER_SHARPEN_TEMPORAL` | the shell's render filter (test knobs): `AA=off` leaves out the anti-aliasing (CMAA2) of the neural upscaler and of a render scale above 100, `AA=smaa` runs its fallback SMAA; `TEMPORAL=off` leaves out the neural upscaler's temporal stabiliser, `=es2` runs its four-pass form. SGSR 1 has neither pass |
| `APKLAYER_FRAMEGEN_AT_GAME_SIZE` | `0`: SGSR 1 runs before frame generation, which then works at the window's size (default: frame generation at the game's size, SGSR 1 on each picture after it) |
| `APKLAYER_SHARPEN_ASYNC=0` | the shell's render filter waits for the GPU on its thread again (default: the frame is committed when its fence signals) |
| `APKLAYER_SUSPEND=0` | a window the compositor suspends (xdg_toplevel suspended) keeps its app running (default: an inactive, already shown window is stopped like a minimized one) |
| `APKLAYER_POINTER_COALESCE=0` | the shell sends every pointer motion (default: at most one per display frame; buttons, axis, keys flush it first) |
| `APKLAYER_VSYNC_CLOCK=0` | the shell answers vsync requests only from the compositor's frame callbacks (default: its own clock answers after 1.5 silent frames, in phase with the compositor's last frame) |
| `APKLAYER_SHELL_PERF=1` | the shell logs its thread's busy time and motion counts |
| `APKLAYER_AUDIO_SLICE_US` | scheduler slice (us) of the audio HAL and audioserver threads, default 100, 0: the kernel's |
| `APKLAYER_AUDIO_LATENCY` | PipeWire playback node.latency in frames at the stream's rate, default 256, 0: PipeWire's |
| `APKLAYER_LAZY_GRACE_S` | seconds a lazy media service (codec2, media, extractor) stays up without clients, default 60, 0: ends at once |
| `APKLAYER_PREINSTRUMENT_DIRECT=0` | (at build time) every instrumented framework method stays on Robolectric's invokedynamic delegator (default: a method no shadow can take calls its original directly) |
| `BERBERIS_INVAL_TRANSLATING=all`, `BERBERIS_BG_SETTLE=off`, `BERBERIS_LITE_ATOMICS_FLAGS=off`, `BERBERIS_LITE_ATOMICS_TRYLOCK=on`, `BERBERIS_EXCL_HASH=off`, `BERBERIS_LITE_XMM_LEND=off`, `BERBERIS_LITE_XMM_SCALAR=off`, `BERBERIS_LITE_FP_FLAGS=off` | Berberis 0290-0303 back to the previous behaviour, one each (patches/binary_translation_lite/README.md "0290 on") |
| `BERBERIS_STLR_LAZY=off`, `BERBERIS_VFORK_FAST=off` | Berberis 0304 (STLR fences again instead of the next acquire load) and 0306 (a vfork child turns the lock-free thread lookup off for good) back to the previous behaviour (patches/binary_translation_lite/README.md "0304 on") |

## Test only

`APKLAYER_INPUT_DIR` (the shell's gamepad scan and watch directory, default `/dev/input`; docs/GAMEPAD.md), `APKLAYER_TEST_INPUT` (the shell takes injected input), `APKLAYER_OUTPUT_MM`, `APKLAYER_OUTPUT_PX` (a simulated phone output), `APKLAYER_SUBSURFACES`
(a compositor without subsurfaces), `APKLAYER_PICKER`, `APKLAYER_CHOOSER` (stand-ins for the file dialog and the app chooser), `APKLAYER_PRINT_SINK` (a file or directory: the PDF of a print job goes there, not to the desktop's print dialog, `docs/PRINTING.md`),
`APKLAYER_GEOCLUE_PROBE`, `APKLAYER_PLUGIN_PATH` (a plugin under development), `APKLAYER_RELEASES_URL`, `APKLAYER_RUNTIME_BUNDLE`,
`APKLAYER_MICROG_INDEX`, `APKLAYER_FDROID_INDEX` (offline and local setup sources). Set by `tests/` and `tools/`; `tests/` use the debug
switches above the same way.

## Plumbing (set by apklayer for its own processes; not options)

Paths and ids the launcher computes and the native and Java sides read: `APKLAYER_INSTANCE`, `_INSTANCE_ROOT`, `_NATIVE`, `_ANDROID_LIBS`, `_ANDROID_ROOT`,
`_BT`, `_DEPS`, `_ROOT`, `_BUILD`, `_JAVA`, `_CLI`, `_LOGS`, `_STORAGE`, `_DATA`, `_OWN_DATA`, `_PROPERTIES`, `_APK_PATHS`, `_HOST_LIBS`,
`_HOST_BINDER`, `_HOST_HWBINDER`, `_BINDER`, `_BINDER_DIR`, `_RENDER_NODE`, `_COMPOSITOR_NODE`, `_GLES_VERSION`, `_ANGLE_ACTIVE`, `_ANGLE_LIBS`, `_VULKAN_HOST`, `_VULKAN_VERSION`,
`_NO_SYSTEM_SERVER`, `_WINDOW_MODE`, `_WINDOW_OPEN`, `_SHELL`, `_APP_SHELL`, `_APP_ID_PREFIX`; per launch: `_INTENT_FILE`, `_INTENT_TEXT`, `_RESULT_FILE`,
`_COMPONENT_HOST`, `_ISOLATED`, `_PROCESS`; pipes between our processes: `_DAEMON_READY_FD`, `_HUB_READY_FD`, `_SHELL_READY_FD`, `_STARTED_FD`,
`_SPARE_FD`, `_GUEST_ENV_FD`, `_STACK_PREPARED`; services started on first use: `_LAZY_NAMES`, `_LAZY_FIFO`, `_LAZY_SERVICE`; the sandbox and
apklayerd: `_SANDBOX` (opt-in, docs/INSTALL.md), `_SANDBOX_PRELOAD`, `_SANDBOX_STORAGE`, `_PEER_PID`, `_BROKER`, `_BROKER_HOME`, `_BROKER_LOG`,
`_UNIT`; the 32-bit runtime: `_ARM32`, `_ARM32_PRELOAD`. The JVM properties `-Dapklayer.package|data|uid|libdir|apps|cli|native|androidlibs|storage|
nativejar|platformres|applog|processname|isolated|componenthost|layerstack|displaywindow|shell|nativebridge|system|hostidlems|...` are the same kind:
`cli/run.cpp` and `cli/env.cpp` pass them on the command line. Moving this set into command-line arguments or one internal file is open (docs/PLAN.md).

## Vendored: not apklayer's

`runtime/dex2jvm/` (upstream, unchanged, docs/THIRD_PARTY.md) keeps only the `DEX2JVM_*` switches of its `Options` class (SYNTHETIC_PREFIX, REDIRECT_UNSAFE/EXIT, THREADS, LOG_TAG, PARSED_MARKER, LIBRARY, TEST_FAIL_CLASS: set by tests/vm/dex2jvm-stub.sh). Its ~25 other experiment/debug/force knobs (FRAME_*, *_DEBUG, *_FORCE, SPLIT_*, MONITOR_COVER*, NARROW_TRY, SUPER_IFACE*, INIT_REPOINT, ...) were read but set nowhere: removed 2026-11-14, their code is hard-coded to the default.
Build-time only: `APKLAYER_PREBUILTS`, `_SLINT`, `_ARCH`, `_VARIANT`, `_PRODUCT`, `_MAVEN`, `_DEPS_LOCAL`, `_ORB`, `_SAILFISH_CACHE`, `_CLICK_JAVA`.

## Removed (2026-11-14)

`APKLAYER_START_SHELL`, `APKLAYER_LAZY_SERVICES`, `APKLAYER_SETTINGS_IN_HUB`, `APKLAYER_PRELOAD_EXTRA` (their default is the only behaviour now) and the
never-set `-Dapklayer.autotap`, `.autotap.ms`, `.debugclickables`, `.debugdata`, `.notaskroot`, `.startservice`, `.tracesvc`, `.sdk`, `.qualifiers`.

Counts: variables read by the code 114 -> 110 (15 settings, 24 debug, 12 test only, 58 plumbing, 1 build); `System.getProperty`/`getBoolean` names
of the runtime 48 -> 39.
