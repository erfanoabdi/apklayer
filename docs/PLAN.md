# apklayer: open work

Short lines only (rule: `CLAUDE.md`). Old details: `docs/history/`.
Parked: `docs/NOTPLAN.md`, `docs/ART-DEFERRED.md`.

## Rules
- Releases only on GitHub.
- No per-app hacks.
- Hardware only through Android's own interfaces.
- Replace a mapped library with a temp file and `mv`, never `cp`.
- No cached app processes. Always-on only for push.

## Next release
- The haydn camera and codec fixes (av 0001-0009) are not in the prebuilts.

## Droidian
- Vendor codec service can deadlock and needs a reboot.
- `APKLAYER_AOT=off` crashes in libjvm.
- Stack start once failed: "cannot open the display".
- First response to a touch is about 85 ms (UBports 31 ms).

## Bugs
- Ubuntu Touch WhatsApp (#26): media download, logged-out screen and first-sync hang not explained; OMX allocator and microphone grant fixes not checked on a phone.
- Ubuntu Touch: apklayer's window can stay frozen after switching away during setup, until Lomiri restarts (#18).
- Ubuntu Touch: Lomiri has no window raise; Back to the caller's window is untested there.
- Wanted: stop an instance when no app is running (#25; would end background notifications).
- Droidian: with the screen off, the power saver freezes apklayer, so setup or an app install stalls until it wakes.
- Droidian: no real sensors when sensorfwd does not answer (seen beside Waydroid's sensor service); apklayer uses the fake ones.
- Drag and drop: no icon on a drag to the desktop.
- X11: PRIMARY not bridged; 150 % untried; dialog parenting.
- UT: slow cold start, F-Droid stalls, a few late scroll frames.
- UT: SurfaceFlinger composites every frame; no HWUI frame metrics.
- Video encoding is software only (needs an Android-side build; the server is in the owner's use).
- AIDA64 aborts at render scale 200 (NVIDIA PC).
- Minecraft: crashes in PairIP check.
- Bilibili: MediaFormat crash (needs a real key).
- Godot 4 game crashes compiling shaders (x86_64).
- Scoped storage: a later run follows a link to `Android/data` itself made in the app's own data.
- Frame generation: about 3 ms of latency at 60 Hz on top of the one frame it holds (12 ms on a shared GPU).
- Frame generation: with an empty shader cache, a new window has none for its first 3 s or more (the render filter alone works; that part is NVIDIA only).
- Frame generation: fast-turning swords, thin and small things still double or vanish at times; a menu without a border can tear.
- Frame generation on NVIDIA: no in-between pictures behind a game whose frame is one long draw, or one long pass without ANGLE; the 32-bit ANGLE 0009 to be run in an app.
- Frame generation: a game of about 40 fps that fills the GPU in one submission a frame on 60 Hz often stays about 100 ms old.
- Frame generation: on a full GPU a 144 or 180 Hz display misses part of its pictures behind a slow or Vulkan game (check with a real game).
- Frame generation on integrated GPUs: a translucent HUD still smears in part; cost not measured on one.
- GPU reset, hang or lost device: noticing and recovery never seen with a real one.
- AMD integrated, full GPU: frame generation in an app is old and makes no pictures in between; `APKLAYER_FRAME_PACE=1` does not help there (SurfaceFlinger's copy waits behind the game); a full load can reset the compute ring.
- GLES apps without ANGLE (AMD, Intel): a game that fills the GPU kept its window empty; fixed in source, libapklayer_egl's prebuilts to update; Intel and arm64 not run.
- cage: our title bar is off the screen, with a black strip below (not in fullscreen).
- Video with ANGLE on NVIDIA: fixed in source, vulkan.apklayer's prebuilts to update; arm64 not run.
- Codecs: a reclaim can stall 10 s because `processinfo` is not served (#26 logs; likely no camera service; not reproduced).
- arm32 on x86_64: gamepads, large video.
- ARM bridge: an app's data folder is now searched for libraries by name, not only allowed (PR #27).
- Clipboard: no paste in manager on Lomiri; UT copies HTML/images as text.
- Android Auto: wired rerun, usb-moded handover, fastboot resets, wireless.
- Build server: stale `.find-ignore`; codec2 crop patch only on the server.

## Checks still to run
- Back from a screen another app opened: the caller's window comes to the front with real input (phone, Droidian).
- Droidian: install WhatsApp with the converter's 1 GB cap.
- AV1 through VA; Intel Arc/Xe buffers and VP8.
- Game A/B for berberis 0304 and 0306.
- CPU-drawn tiled windows (NVIDIA PC).
- 3DMark through its UI; frame generation in a real game, over 60 Hz, on GNOME and wlroots, on AMD and Intel.
- Scaled single layer; fp16 filter speed on a phone.
- videoview: assert which GPU ran.
- X23 recheck (codec list too); Lipstick with the new vsync source.
- MacBook: 25 stale dbus sessions (owner's).
- Input: real stylus; RTL and layouts; text-input-v3 and mouse capture on KWin, Phosh.
- Packaging: Flatpak portal, deb via pkexec, NVIDIA sandbox, a day with the sandbox, JDK 25 speed on phones, system-app reinstall.
- Hardware: NFC, Bluetooth pairing, USB serial, push.
- Phones: Sailfish (keyboard, Bluetooth, location, tests), UT (rotation, dialogs), Halium HALs, notifications.
- By a person: file chooser, pkexec, Google sign-in, audio by ear, keyboard look, window raise on KWin.
