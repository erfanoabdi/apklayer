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

## In progress (agents, 2026-12-15)
- Audio, storage, VPN, USB groups on UTM.
- Bilibili #6-#9 groups, pendingintents 25 times.
- pthread wrappers + NativeActivity test: done on a branch, to merge.

## Bugs
- Frame generation drops pictures on AMD and Intel.
- AIDA64 aborts at render scale 200 (needs the NVIDIA PC).
- Minecraft crashes in Google's PairIP check.
- Software-drawn ProgressBar draws nothing.
- 0304 slows ldar loops: check it out of line.
- VP9 async decoder: open point after perf5.
- Bilibili: ijkplayer MediaFormat.getInteger NPE.

## Checks still to run
- HEVC, AV1, NV12 on an AMD or Intel VA host.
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
- F1-F12 have no Android keycode.
- Mouse capture with a real mouse.

## Packaging
- Double-click of .apk/.apks/.xapk in GNOME Files and Dolphin.
- Flatpak launcher portal dialog.
- Flatpak openjdk25 extension and 26.08 runtime install.
- Deb install through PackageKit and pkexec.
- NVIDIA sandbox broker on a real NVIDIA box.
- Release-candidate deb with the sandbox on for a day.
- JDK 25 on the phones: speed not measured.
- System-app reinstall on a runtime change (phone).

## Hardware
- NFC: PC/SC reader, neard, permission check, chooser.
- Bluetooth: pairing on real devices, PIN dialog.
- USB serial adapter.
- Push: work-runtime test app, jobs, resume after suspend.
- Push: real Telegram/WhatsApp message through microG.
- Sailfish: landscape keyboard, manager text field, Bluetooth.
- Sailfish: location fix outdoors, sensors with screen off.
- Sailfish: re-run phone-test groups (phone must be unlocked).
- Ubuntu Touch: rotation, compact Install dialog, update banner.
- Halium: vendor HALs, media = device.
- Lomiri notifications: popup tap and actions.
- Lipstick notifications: swipe-away, actions, stacking.

## By eye
- Window raise, text magnifier, portal file chooser, pkexec.
- Google Sign-In in Play-services apps.
- Fullscreen: NewPipe player, default insets.
- Godot 4 game, JW Library thumbnails, NewPipe download.
- Playback, audio, colours, IME look.

## x86_64 (2026-12-15)
- arm32 apps on x86_64, a trial (reopened by the owner, 2026-12-15; closed 2026-11-08): hello-arm32's JNI calls through an ARM32 JIT and Android's arm32 libc in the 64-bit JVM; no graphics yet.
- Two builds on one machine delete each other's AOT cache, and it is not made again (CHANGELOG 2026-12-15).
