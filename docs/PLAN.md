# apklayer: open work

Short lines only (rule: `CLAUDE.md`). Old details: `docs/history/`.
Parked: `docs/NOTPLAN.md`, `docs/ART-DEFERRED.md`.

## Rules
- Releases only on GitHub.
- No per-app hacks.
- Hardware only through Android's own interfaces.
- Replace a mapped library with a temp file and `mv`, never `cp`.
- No cached app processes. Always-on only for push.
- A background start (boot receiver, job) at the moment an app's window starts gives the app a second main process.

## Droidian
- WhatsApp calls: not checked with a working sound server (this phone's PulseAudio segfaults).
- Vendor codec service can deadlock and needs a reboot.
- `APKLAYER_AOT=off` crashed in libjvm once; not reproduced since.
- First response to a touch is about 60-85 ms (UBports 31 ms): every frame is GPU-composed (the composer cannot copy device gralloc buffers).

## Bugs
- Sailfish 5.2 (Phone 22): the background process that records the startup cache sometimes crashes (SIGSEGV loading libandroid_runtime.so); not seen in 10 forced recordings.
- Sailfish: on a small system partition the packages alone can fill it; only the runtime's room check counts the space behind /home (not run on a phone).
- Sailfish 5.2 (Phone 22): the phone rebooted while Android's Files was starting; cause unknown.
- Ubuntu Touch WhatsApp (#26): media download, logged-out screen and first-sync hang not explained; OMX allocator and microphone grant fixes not checked on a phone.
- Ubuntu Touch: Lomiri has no window raise; Back to the caller's window is untested there.
- Droidian (Quintus): no sensors: its sensorfwd speaks only HIDL, the vendor has only an AIDL sensors HAL (a Droidian gap, not apklayer's).
- Camera1 front preview in a portrait window once not mirrored (1 of 6 runs).
- UT: slow start (F-Droid 6.7 s with a spare, 13 s cold), F-Droid stalls, a few late scroll frames.
- UT: the first starts after an update are slower until an idle instance has made the AOT cache (about 2 min).

- Camera1 front preview in a portrait window is wrong in about 1 run of 10 under CPU load (not mirrored, a quarter black); the frames the app gets are right.
- UT: SurfaceFlinger composites every frame; no HWUI frame metrics.
- Video encoding is software only (needs an Android-side build; the server is in the owner's use).
- AIDA64 aborts at render scale 200 (NVIDIA PC).
- Minecraft: crashes in PairIP check.
- Bamboo Launcher on x86_64: Minecraft's own ARM Java crashes in the translator as it starts; arm64 not run.
- Bilibili: MediaFormat crash (needs a real key).
- Frame generation: about 3 ms of latency at 60 Hz on top of the one frame it holds (12 ms on a shared GPU).
- Frame generation: with an empty shader cache, a new window has none for its first 3 s or more (the render filter alone works; that part is NVIDIA only).
- Frame generation: fast-turning swords, thin and small things still double or vanish at times; a menu without a border can tear.
- Frame generation on NVIDIA: no in-between pictures behind a game whose frame is one long draw, or one long pass without ANGLE; the 32-bit ANGLE 0009 to be run in an app.
- Frame generation: a game of about 40 fps that fills the GPU in one submission a frame on 60 Hz often stays about 100 ms old.
- Frame generation: on a full GPU a 144 or 180 Hz display misses part of its pictures behind a slow or Vulkan game (check with a real game).
- Frame generation can lower a slow GPU's real frame rate more than it adds: no comparison with "off" that pauses it (Starling has one, `worth.rs`).
- Feather (cheap frame generation and upscaler): not measured on Intel or a phone (its fewer passes of 2026-12-31 neither, nor on AMD), no moving scene of a real game looked at; small things that move on their own are still often wrong.
- Frame generation on integrated GPUs: a translucent HUD still smears in part; cost not measured on one.
- GPU reset, hang or lost device: noticing and recovery never seen with a real one.
- AMD integrated, full GPU: frame generation in an app is old and makes no pictures in between; `APKLAYER_FRAME_PACE=1` does not help there (SurfaceFlinger's copy waits behind the game); a full load can reset the compute ring.
- GLES apps without ANGLE (AMD, Intel): a game that fills the GPU kept its window empty; fixed, to be run on arm64.
- cage: it ignores window geometry, so our title bar is off the screen (workaround: fullscreen).
- Video with ANGLE on NVIDIA: fixed, to be run on arm64.
- arm32 on x86_64: gamepads, large video.
- Clipboard: no paste in manager on Lomiri; UT copies HTML/images as text.
- `car usb` on the Volla Quintus (Droidian): the phone hard reset once while turning it on and off; cause unknown.
- Android Auto: usb-moded handover, the wireless Wi-Fi join of a car's access point (not run).
- Droidian (Quintus): the RFCOMM kernel module is not loaded and cannot autoload, so Bluetooth serial profiles fail (wireless Android Auto).
- Droidian (Quintus): with `media` = device the hardware encoder gives no input surface (Android Auto has no video).
- Build server: stale `vendor/apklayer/.find-ignore`; builds use the partial copy `vendor/apklayer-wgpu` (owner's to remove).

## Checks still to run
- AV1 through VA; Intel Arc/Xe buffers and VP8.
- Game A/B for berberis 0304 and 0306.
- CPU-drawn tiled windows (NVIDIA PC).
- 3DMark through its UI; frame generation in a real game, over 60 Hz, on GNOME and wlroots, on AMD and Intel.
- Scaled single layer; fp16 filter speed on a phone.
- X23 recheck (codec list too); Lipstick with the new vsync source.
- MacBook: 25 stale dbus sessions (owner's).
- Input: real stylus; RTL and layouts; text-input-v3 and mouse capture on KWin, Phosh.
- Packaging: Flatpak portal, deb via pkexec, NVIDIA sandbox, a day with the sandbox, JDK 25 speed on phones, system-app reinstall.
- Hardware: NFC, Bluetooth pairing, USB serial, push.
- Phones: Sailfish (keyboard, Bluetooth, location, tests), UT (rotation, dialogs), Halium HALs, notifications.
- By a person: file chooser, pkexec, Google sign-in, audio by ear, keyboard look, window raise on KWin.
