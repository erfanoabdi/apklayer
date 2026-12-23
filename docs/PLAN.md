# apklayer: open work

Fix an item, then remove it. Do not remove an unfixed item.
Long text of each item: `docs/history/PLAN-2026-12-15.md`.
Parked: `docs/NOTPLAN.md`, `docs/ART-DEFERRED.md`.

## Rules
- Releases only on GitHub.
- No per-app hacks.
- Hardware only through Android's own interfaces.
- Replace a mapped library with a temp file and `mv`, never `cp`.
- No cached app processes. Always-on only for push.

## Bugs
- Droidian mt6877 AIDL Codec2 (hardware video): with the vendor and "software" stores declared in the instance VINTF, `IComponentStore` forwarded and only `debug.stagefright.c2-poolmask` set, buffer-mode encode/decode passes on c2.mtk (DEVICE PASS), but decode to a Surface reaches PLAYER PASS but the video stays black (no error in any log; output pool allocatorID 18 OK). Not shipped: the software decoders are used.
- Start time on Droidian mt6877 (2x A78, 6x A55), 2026-12-23, hello.system: 21 s from a stopped instance, 13 s with it running. CPU-bound (no IO or memory pressure): hub main thread ~6 s of CPU, spare JVMs start beside the launch; the AOT cache is in use. uclamp needs privilege, pinning to the big cores is slower (24 s), blocking the spare changes nothing (3 runs each, 19-21 s). The hub already boots beside the app and is ready ~10 s after the services; the AOT cache serves 7780 of its 11382 classes and 8608 of the app's 13029, the rest mostly lambda hidden classes (2426 in the hub). Thread-dump profile of the hub boot: loadNativeRuntime is the longest phase (20 of ~35 samples), then application setup; inside it no single hot spot (class static init such as ColorSpace, invokedynamic linking of Robolectric's shadow calls, some ASM instrumentation of classes not pre-instrumented).
- **Next release: ship a new runtime bundle and bump `tools/release/versions`.** The property store layout changed (2026-12-23): a new package with runtime 0.5.23 hangs at `servicemanager.ready`.
- Droidian mt6877: one start of the stack failed with the composer's "cannot open the display (is apklayer-shell running?)" (2026-12-23, seen once; seven further starts fine, also with the screen blanked).
- AIDL Codec2 vendors (mt6877, Android 15): no hardware codecs, `media` falls back to apklayer's. With the vintf fragment and `IComponentStore` forwarded, `c2.mtk.avc.decoder` is created but its frames never reach the Surface (black; error -38 without the poolmask), and the device's "software" store (AAC) is not found.
- Droidian mt6877 (Volla Quintus): a cold start of Files takes 25-40 s against 5 s warm: DocumentsUI blocks in `ProvidersCache.waitForFirstLoad` while every storage provider boots its own JVM (thread dumps, 2026-12-23).
- Drag and drop: desktop -> app works; hover feedback (DRAG_LOCATION before the drop) and app -> desktop drags are not done.
- X11: 150 % untried on a real 150 % desktop; hub dialogs without a requesting package still guess their owner. dialog parenting in mobile style is unchecked.
- Shell HELLO is not verified: a client can name any package (also as the hub's dialog for another app).
- `autofill` save checks and `credentials` (passkey, timeouts) fail at times beside 3 other groups, pass alone.
- The handover of a running or always-on `ut` to `default` is untried on a phone.
- `spare-race` fails with an empty class cache ("2 app-spare holders for 0 launchers", x86_64, 2026-12-23, before and after the memory-gaming merge); it passes once the AOT cache exists. The second holder is likely the one waiting for its training JVM to write the configuration (cli/spare.cpp); the test should allow it.
- X11: PRIMARY not bridged.
- Ubuntu Touch haydn: release the camera/codec libs (av 0001-0009); X23 recheck (also its codec list with the CLI's `ro.media.xml_variant.` copy).
- videoview passes on the MacBook with APKLAYER_GPU=renderD129 (AMD LINEAR path, 2026-12-16); the test does not assert which GPU ran.
- Frame generation: first picture of a pair 13-15 ms at 1080p is GPU work (ZeroFG 6 + GL passes 3-4 + CPU 2 ms); only a cheaper flow would shrink it.
- 25 stale dbus-daemon sessions on the MacBook (owner's).
- Scoped storage: old links in the app's own data.
- Frame generation: margin fixed (late 265 to 70 per 10 s).
  UHD 630 checked: late 345 to 22 at 720p, 140 to 60 at 1080p.
  Check 120 Hz (mp100).
  First picture 13-15 ms: GPU work, see the Bugs line.
  +20 ms latency at 30 fps; APKLAYER_FRAMEGEN_LATMARGIN=0 turns it off.
- AIDA64 aborts at render scale 200 (needs the NVIDIA PC; 2026-12-16: not reproducible on UTM (aarch64, no berberis) or on the MacBook x86_64 (hello-arm64 / hello-vulkan-arm64 through berberis at render scale 200, fullscreen 6880x2880 px, 4 reopens, 2 instances in parallel, 0 ENOMEM; plain memfd RW+RX mmap pair fine with 100000 GiB reserved); open: take `strace -f -e trace=mmap,memfd_create` and /proc/<pid>/{status,limits} of AIDA64 on the NVIDIA PC at the failure).
- Minecraft crashes in Google's PairIP check.
- VP9 async decoder: open point after perf5.
- Bilibili: ijkplayer MediaFormat.getInteger NPE.
  Not reproduced: VP8/VP9/H.264 output formats have crop-*,
  stride, slice-height, color-format. Needs the app's real key.
- native-surface: one IllegalArgumentException seen, not
  reproduced in 11 + 8 sequential + 8 four-way parallel runs; the
  per-tree APKLAYER_NATIVE is not shared (tests/lib/vm.py), alone
  groups run serially. Next time: keep the app log at once.
- Build server (`tools/aosp check`): the owner removes `vendor/apklayer/.find-ignore` and `vendor/apklayer-wgpu` (one source directory), then `tools/aosp setup`; the codec2 crop rect is only in the server's `vendor/apklayer` (commit 0d38958), not in `aosp/`.

- UT cold start (haydn, 2026-12-22): F-Droid 13 s, DocumentsUI 17 s after `apklayer stop` (8 s and 6 s with the stack up): every JVM spends 0.65-0.9 s in the bionic linker loading libandroid_runtime and ~2 s on the framework before the app; F-Droid waits ~3 s for the hub's registration; boot broadcasts and restored jobs start other apps during an on-demand start of an always-on instance (~0.5-1 s); `apklayer stop` leaves the always-on unit dead until the next login.
- UT screen changes (haydn, 2026-12-22): C1 still compiles 130-690 new methods (Compose, framework) after each F-Droid screen change, even on the 5th visit; `CompileThresholdScaling=0.2` gave no clear gain; app and framework classes come from custom loaders, outside the AOT cache. Touch to first buffer: median 21-29 ms before and after the vsync change (too noisy to call).
- `~/.cache/apklayer/cds/*.aotconf.*` of an ended training of another key stay (1 GB seen).
- UT smoothness (haydn, 2026-12-22): a few percent of scrolled frames a refresh late; F-Droid screen changes stall 100-280 ms (main thread + C1); SurfaceFlinger composites every frame (~20 % of a core); HWUI FrameMetrics never arrive (`-Dapklayer.perf`); Lipstick unchecked with the new vsync source.

- Settings: App info says "No permissions requested" for every app and the Permissions row opens nothing (no permission controller: PermissionControllerService does not bind). Clear storage/cache, Force stop, Disable, Uninstall there and subpages below the second level are not checked.

## Checks still to run
- AV1 through VA (needs a GPU with AV1 decode: Intel Arc/Xe, RDNA2+; the MacBook UHD 630 and Navi 14 have none) or the dav1ddec GStreamer element (Ubuntu 26.04 ships none: not in plugins-bad/good/libav; only gst-plugins-rs gst-plugin-dav1d, unpackaged, needs cargo build; only aom av1dec exists, not accepted by codec.c; unverified).
- Game A/B for berberis 0304 and 0306.
- Intel Arc/Xe: LINEAR buffers, VP8 through VA.
- Scaled single layer in a real app (setFixedSize).
- fp16 filter speed on a phone GPU.
- CPU-drawn tiled windows: needs AOSP build + NVIDIA PC.
- ANGLE on an arm64 desktop with a real Vulkan driver.
- 3DMark full run through its UI.
- Frame generation fast motion in a real game.

## Input
- Wheel and stylus on real hardware.
- Non-Latin input: RTL cursor, bidi, layout hotkeys.
- text-input-v3 on GNOME, KWin, Phosh.
- Mouse capture with a real mouse.

## Packaging
- Double-click of .apk/.apks/.xapk in GNOME Files and Dolphin.
- Flatpak launcher portal dialog.
- Deb through PackageKit/pkexec: only with a polkit agent in a desktop session (headless gives "Failed to obtain authentication").
- NVIDIA sandbox broker on a real NVIDIA box.
- Release-candidate deb with the sandbox on for a day.
- JDK 25 on the phones: speed not measured.
- System-app reinstall on a runtime change (phone).

## Hardware
- NFC: PC/SC reader, neard, permission check, chooser.
- Bluetooth: pairing on real devices, PIN dialog.
- USB serial adapter.
- Push: work-runtime test app (needs the AAR), resume after suspend.
- Push: real Telegram/WhatsApp message through microG.
- Sailfish: landscape keyboard, manager text field, Bluetooth.
- Sailfish: location fix outdoors, sensors with screen off.
- Sailfish: re-run phone-test groups (phone must be unlocked).
- Ubuntu Touch: rotation, compact Install dialog, update banner.
- Halium: vendor HALs, media = device.
- Lomiri notifications: popup tap and actions.
- Lipstick notifications: swipe-away, actions, stacking.

## By eye
- Needs a person: portal file chooser and pkexec (a logged-in desktop session), Google Sign-In (a Google account), audio by ear, Maliit/Lomiri keyboard look (phones), window raise of a relaunched app (KWin without a launcher's XDG_ACTIVATION_TOKEN keeps the other window on top; click-raise needs a pointer).
- Godot 4 game (Pomodorot, arm64 on the x86_64 MacBook, 2026-12-16): Godot's runtime GLSL compile fails ("ERROR: 0:93: 'return' : type does not match" in libgodot, variant_stages empty), then a null-shader SIGSEGV in berberis (fault_addr 0x60). Not on UTM (no Vulkan presentation there). No x86_64 Godot 4 game APK on the hosts.
- NewPipe fullscreen: host side fixed (synchronous hide, CHANGELOG 2026-12-16); the player itself is untested on a fresh data home (media.ccc.de link opens no player). Probe: tests/vm/newpipe-fullscreen.sh.
- IME look: on the desktop the Android keyboard (FlorisBoard enabled) shows no window; typing reaches the field.

## x86_64 (2026-12-15)
- arm32 apps on x86_64 (docs/ARM32.md): JNI, GL, Vulkan, sound, codec, camera, touch, keyboard and Back work (group arm32-input, Intel and AMD), NativeActivity and host name lookup too (runtime 0.5.19, in the prebuilts, not released yet: 0.5.18 lacks them); open: gamepads, large video.
- Two builds on one machine delete each other's AOT cache, and it is not made again (CHANGELOG 2026-12-15).
- The manager's text fields have no system clipboard on Lomiri (nor GNOME): Slint 1.18 uses wl-clipboard-rs, which needs a data-control protocol.
- Ubuntu Touch: HTML and images copied in a UT app reach Android apps as text only.
- Android Auto on a phone (docs/ANDROID-AUTO.md): wired rerun with click >= 0.5.22.7; usb-moded handover; unexplained fastboot resets with a second gadget; wireless Bluetooth handover and Wi-Fi join on hardware (needs a working BT car); forget the car network on leave.
