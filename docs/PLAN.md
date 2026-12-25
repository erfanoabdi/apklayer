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
- New runtime bundle and version bump (old runtime hangs with the new package).
- Ship the camera/codec libs (haydn), arm32 0.5.19 runtime, the Settings and SettingsIntelligence APKs and android-root's etc/aconfig files (owner's OK).

## Droidian
- Vendor codec service can deadlock and needs a reboot.
- `APKLAYER_AOT=off` crashes in libjvm.
- Stack start once failed: "cannot open the display".
- First response to a touch is about 85 ms (UBports 31 ms).

## Bugs
- Ubuntu Touch: apklayer's window can stay frozen after switching away during setup, until Lomiri restarts (#18).
- Ubuntu Touch: keyboard fixes not yet checked on a phone (#24).
- Wanted: stop an instance when no app is running (#25; would end background notifications).
- UTM: the `webview` test group fails.
- Settings: App info's buttons untested.
- A screen another app opens keeps its own window: Back does not return to the caller (Settings search results).
- Converting a large app takes ~4 GB of memory (WhatsApp); the Droidian phone stopped responding doing it.
- An instance's first start: an app can read device_provisioned as 0 (Settings writes it itself; cause unknown).
- Droidian: with the screen off, the power saver freezes apklayer, so setup or an app install stalls until it wakes.
- Droidian: no real sensors when sensorfwd does not answer (seen beside Waydroid's sensor service); apklayer uses the fake ones.
- Drag and drop: no hover feedback, no app to desktop.
- X11: PRIMARY not bridged; 150 % untried; dialog parenting.
- Hub dialogs without a requesting package guess their owner.
- Shell HELLO not verified: a client can name any package.
- Native test `fault-chain` aborts on Debian 13 (x86_64).
- Flaky tests: autofill, credentials, spare-race, native-surface.
- UT: slow cold start, F-Droid stalls, a few late scroll frames.
- UT: SurfaceFlinger composites every frame; no HWUI frame metrics.
- UT: `apklayer stop` leaves always-on dead until next login.
- Video encoding is software only.
- Old AOT configuration files stay in the cache; two builds delete each other's cache.
- AIDA64 aborts at render scale 200 (NVIDIA PC).
- Minecraft: crashes in PairIP check.
- Bilibili: MediaFormat crash (needs a real key).
- Godot 4 game crashes compiling shaders (x86_64).
- VP9 async decoder.
- Scoped storage: old links in the app's own data.
- Frame generation: about 10 ms of latency at 60 Hz on top of the one frame it holds.
- Frame generation: with an empty shader cache, a window that opens within about 3 s of its app's launch is unfiltered at first.
- Frame generation: swords, name plates, thin wires and fast projectiles still double or vanish; closing dialogues tear.
- Frame generation: pictures are late (100 ms and more) behind a game that fills the GPU.
- Frame generation: on a full GPU a 144 or 180 Hz display is taken for a slower one.
- Frame generation: the cheaper pictures can stay on when the game then fills the GPU, or on a slow dedicated GPU.
- Frame generation on integrated GPUs: a translucent HUD smears; the cost of the HUD fix is not measured on one.
- Shell: a GPU reset is not noticed.
- arm32 on x86_64: gamepads, large video.
- Desktop: Android keyboard shows no window.
- Clipboard: no paste in manager on Lomiri/GNOME; UT copies HTML/images as text.
- Android Auto: wired rerun, usb-moded handover, fastboot resets, wireless.
- Build server: stale `.find-ignore`; codec2 crop patch only on the server.

## Checks still to run
- AV1 through VA; Intel Arc/Xe buffers and VP8.
- Game A/B for berberis 0304 and 0306.
- CPU-drawn tiled windows (NVIDIA PC).
- 3DMark through its UI; frame generation in a real game, over 60 Hz, on GNOME and wlroots, on AMD and Intel.
- Scaled single layer; fp16 filter speed on a phone.
- videoview: assert which GPU ran.
- NewPipe fullscreen player.
- `ut` to `default` handover on a phone.
- X23 recheck (codec list too); Lipstick with the new vsync source.
- MacBook: 25 stale dbus sessions (owner's).
- Input: real wheel, stylus, mouse capture; RTL and layouts; text-input-v3 on GNOME, KWin, Phosh.
- Packaging: double-click APK, Flatpak portal, deb via pkexec, NVIDIA sandbox, a day with the sandbox, JDK 25 speed on phones, system-app reinstall.
- Hardware: NFC, Bluetooth pairing, USB serial, push.
- Phones: Sailfish (keyboard, Bluetooth, location, tests), UT (rotation, dialogs), Halium HALs, notifications.
- By a person: file chooser, pkexec, Google sign-in, audio by ear, keyboard look, window raise on KWin.
