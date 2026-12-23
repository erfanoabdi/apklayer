<p align="center"><img src="data/apklayer.svg" width="180" alt="apklayer logo: an Android robot in layered glass"></p>

# apklayer

Run Android APKs natively on Linux: Android's own native libraries, no emulator, no VM.

apklayer runs apps on **Android's own native libraries** (a LineageOS 24 `gsi_arm64` build: SurfaceFlinger, HWUI, libandroid_runtime, media, binder), loaded on the host by
bionic_translation, with apklayer's own hardware layer underneath (graphics, audio, media, GPU) on the host's standard interfaces (GBM/EGL/Wayland, PipeWire, GStreamer).
The framework runs on the JVM as unmodified AOSP (`android-all`) with Robolectric shadows.

```
app.apk ──dex2jvm──> JVM classes ─> android-all + Robolectric shadows, Android's native libraries   (runtime/host, bridge/native)
        │ binder (apklayer's userspace binder; the kernel's binderfs as an option)
        ▼
Android services as host processes: servicemanager, SurfaceFlinger, gralloc, HWC, audio, media     (aosp/, bridge/hals)
        │ dmabuf, real vsync
        ▼
apklayer-shell ──> one Wayland window per app                                                       (bridge/shell)
```

**Translation mode (x86_64 hosts, arm64 apps):** an app whose native code is translated runs with the optimizing translator by default; one that draws wrong (a game's 3D scene as noise) can run lite-translated, slower: the app's page in the manager has a "Lite translation" switch, or `apklayer app <package> translation-mode default|lite|interpret` (prints the mode without an argument); it applies from the app's next start.

**Window style:** on a phone or in a mobile shell (Lomiri, Phosh, Plasma Mobile, Sailfish) apps open maximized with an Android navigation bar (Back; Home is the shell's own) and the phone's real density; on a desktop they are normal windows. Change it with `apklayer settings set window-mode auto|mobile|desktop` (or `window-mode.<package>` for one app) or in the manager; it applies at once.

**Navigation bar on desktop windows:** where the compositor draws the title bar (KDE, sway and other wlroots desktops) it has no Back button, so a desktop-style window gets the same navigation bar as the mobile style (Back only, at the bottom of the window, shown to the app as its navigation bar inset, hidden in fullscreen; a tap gives Android's light haptic click where the instance has a vibrator). On GNOME the shell's own title bar has Back and no bar is added. `apklayer settings set navbar auto|on|off` (auto: where the compositor draws the title bar) or the manager's Settings page; it applies at once.

## What it does

**Hosts and packages.** Linux with Wayland; an X11-only desktop needs `12to11` (AUR, or built with `patches/12to11`), started automatically: each app window is an X window (`docs/X11.md`). arm64 hosts run arm64 apps natively; x86_64 hosts run arm64 apps through the Berberis translator and armeabi-v7a apps through a Dynarmic-based arm32 path, with x86-64-v3 libraries picked at launch where the CPU has them (`docs/X86_64.md`, `docs/ARM32.md`). No root and no kernel module: binder is apklayer's own userspace binder (the kernel's is an option). No VM, no container, no Android system image.

| Package | For |
|---|---|
| deb (noble, trixie, resolute; arm64, amd64) | Ubuntu, Debian |
| RPM (Fedora 44, 45, Rawhide; x86_64, aarch64) | Fedora |
| `.pkg.tar.zst` (x86_64) | Arch Linux |
| click | Ubuntu Touch 24.04 phones (no root, survives OTA updates) |
| RPM (aarch64) | Sailfish OS phones |
| Flatpak, Nix flake (NixOS and home-manager modules) | any Linux |

Packages, the runtime bundle and `releases.json`: `docs/RELEASES.md`. Install steps: `docs/INSTALL.md`.

**Phones.** Ubuntu Touch and Sailfish (Halium): the device's own GPU (Mali), cameras (camera2 and Camera1), hardware video decode and encode, sensors, GPS, vibration, audio, on-screen keyboard and file picker through the shell's own services (`docs/HALIUM.md`). Open items for phones are listed in `docs/PLAN.md`.

**Graphics.** Android's own HWUI and SurfaceFlinger, frames to the compositor as dmabufs with real vsync. GLES and Vulkan (own Vulkan HAL), checked on NVIDIA, AMD, Intel and Mali; choose the GPU per instance (`apklayer gpu set`). Optional ANGLE. Render scale 30-200 %, render filters (FSR 1, SGSR, a neural upscaler) and frame generation (2x, 4x or 6x) per app or globally.

**Windows and input.** One Wayland window per app; mobile style (maximized, Android navigation bar, the phone's density) or desktop style, chosen automatically on phones. Fractional scaling, keyboard layouts and dead keys, Wayland text input and Maliit, mouse with wheel and capture, multi-touch, pen, gamepads (Xbox, DualShock 4, DualSense, Switch Pro; rumble), clipboard (text, HTML and one image both ways between the desktop selection and the app's ClipboardManager; not copied files, not Sailfish where Lipstick has no clipboard, not sandbox mode).

**Hardware and services.** Camera, sensors, GNSS and vibrator as plugins (`docs/PLUGINS.md`), Bluetooth (BlueZ), USB, NFC (tags and readers, `docs/NFC.md`), VPN (`VpnService` on a real TUN device, `docs/VPN.md`), audio in and out, WebView, notifications, keystore, microG (Google Sign-In, Play license checks, push) or Google's own apps (`apklayer setup --microg|--gapps`). Several instances side by side, each with its own data. Text-to-speech (`TextToSpeech`) speaks through the desktop's speech-dispatcher (`docs/TTS.md`).
**Steam Deck.** `apklayer gamemode <package>` runs an app fullscreen for SteamOS Game Mode (gamescope), `--steam-shortcut` prints Steam's "Add a Non-Steam Game" fields (`docs/GAMEMODE.md`).
**Key mapping.** Touch-only games on a keyboard, mouse or gamepad: keys and buttons bound to taps, swipes, holds and a joystick finger, an in-window editor, `apklayer keymap` (`docs/KEYMAP.md`). With a gamepad alone (Steam Deck): profile templates (`apklayer keymap template`), the D-pad and back paddles as controls and an editor driven by the pad (Back+Start); checked with virtual pads on aarch64, not on a Deck.

**Hardware and services.** Camera, sensors, GNSS and vibrator as plugins (`docs/PLUGINS.md`), Bluetooth (BlueZ), USB, NFC (tags and readers, `docs/NFC.md`), VPN (`VpnService` on a real TUN device, `docs/VPN.md`), audio in and out, WebView, notifications, keystore, microG (Google Sign-In, Play license checks, push) or Google's own apps (`apklayer setup --microg|--gapps`). Several instances side by side, each with its own data.
**Hardware and services.** Camera, sensors, GNSS and vibrator as plugins (`docs/PLUGINS.md`), Bluetooth (BlueZ), USB, NFC (tags and readers, `docs/NFC.md`), VPN (`VpnService` on a real TUN device, `docs/VPN.md`), audio in and out, WebView, notifications, keystore, microG (Google Sign-In, Play license checks, push) or Google's own apps (`apklayer setup --microg|--gapps`). Several instances side by side, each with its own data. Printing: `PrintManager.print` runs the app's adapter and sends the PDF to the desktop's print dialog (`docs/PRINTING.md`).

**Encrypted data.** `apklayer --instance ID encrypt enable|unlock|lock|status|disable`: an instance's app data, storage and /data in a gocryptfs (file contents and names encrypted, passphrase on stdin, no root; needs `gocryptfs` and `fuse3`); a locked instance does not start (`docs/ENCRYPTED-DATA.md`).

**Autofill.** Choose one autofill service (`apklayer settings set autofill-service <package>`): a focused sign-in field asks it, and its datasets are picked in a dialog outside the app, then filled (`docs/AUTOFILL.md`; save requests, unlock screens, Credential Manager and passkeys included).

**Apps.** About 60 real apps draw and run (`tests/corpus/results.md`): Thunderbird, Element, Organic Maps, OsmAnd, VLC, mpv, FluffyChat, Telegram, NewPipe, Firefox (Fennec), Jellyfin, WireGuard, Termux and more, plus native and Unity games. Known failures and partial apps are listed in the same file.

**Screen readers.** `python3 bridge/portal/atspi.py <package>` (or `apklayer portal helper atspi.py <package>`) exports a running app's accessibility tree on the desktop's AT-SPI bus, so Orca and other AT-SPI clients read its names, roles, bounds, text fields and click actions (`docs/SCREEN-READER.md`: what is covered).

**Testing and CI.** `apklayer ui` drives an app the way `adb shell uiautomator dump` and `input` do (dump as uiautomator XML, tap, type, swipe, key, wait for text), by selector, with exit codes for scripts; it needs no desktop focus, so several jobs run in parallel instances. `apklayer screenshot` takes the app's own SurfaceFlinger picture. The adb equivalents are in `docs/UI-AUTOMATION.md`. The project's own suite runs each test group in its own instance (`tests/run`, `tests/groups.toml`).
**Testing and CI.** `apklayer ui` drives an app the way `adb shell uiautomator dump` and `input` do (dump as uiautomator XML, tap, type, swipe, key, wait for text), by selector, with exit codes for scripts; it needs no desktop focus, so several jobs run in parallel instances. `apklayer screenshot` takes the app's own SurfaceFlinger picture. The adb equivalents are in `docs/UI-AUTOMATION.md`; `apklayer adb on` makes the instance an adb device (`emulator-<n>` on loopback, only your `~/.android/adbkey.pub`) for `adb install`, `push`, `pull`, `screencap`, Android Studio and Gradle installs. The project's own suite runs each test group in its own instance (`tests/run`, `tests/groups.toml`).

**Not there yet.** Per-app sandbox (opt-in: `APKLAYER_SANDBOX=1`). Google account setup with Google's own apps (microG works). Fingerprint, telephony and DRM. Android multi-window modes, drag and drop, HDR. Vulkan presentation on virtual machines (it needs a real GPU). Some apps still fail; see `tests/corpus/results.md` and `docs/PLAN.md`. Status: `STATUS.md`.

## Build and run
**Installing on a new machine: `docs/INSTALL.md`** (step by step, with the Android parts from the `prebuilts` branch; no LineageOS tree needed).
Settings (graphics, JVM, /proc and /etc views, audio, permissions; global and per app): the manager's Settings page or `apklayer config`; the environment variables that remain are debug switches and internals: `docs/ENV-VARS.md`.
Writing a hardware plugin (sensors, GNSS, vibrator or camera backend, built out of tree against `apklayer-dev`): `docs/PLUGINS.md`.
For development, the Android side comes from a LineageOS tree built once; `CHANGELOG.md` logs the incremental builds, rules in `docs/AOSP-BUILDS.md`.
```sh
meson setup b --prefix ~/apklayer-install -Dprebuilts=<prebuilts checkout>   # bionic_translation (subproject, patched), pinned jars: fetched
ninja -C b                                   # tool, shell, converter, host HALs, native runtime, host classes, framework jars (instrumented once)
meson install -C b --skip-subprojects        # the runtime into the prefix (bin/apklayer uses it)
# no root step: binder is apklayer's own (docs/BINDER.md); the kernel's: sudo tools/host-setup/binder.sh, apklayer binder kernel
bin/apklayer install app.apk | run <package|app.apk> | list | uninstall <package> | screenshot <package> <out.png> | ui <command> <package> (CI: docs/UI-AUTOMATION.md) | stop
bin/apklayer instances | instance create|remove|wipe <id> | prop [set KEY VALUE | unset KEY] | info | clear-data | permissions [grant|revoke] | stop <package> | status
bin/apklayer gpus | gpu set <id>|unset         # the host's GPUs; the instance runs on the chosen one (default: the desktop compositor's)
```

**apklayer-manager** (`manager/`): a Material 3 window over the CLI for phones and desktops: apps (install, open, stop, clear data, uninstall,
info), instances, per-instance Android property overrides, what the instance sees of the device. Built on its own (prebuilt Slint, no Rust):
```sh
manager/fetch-slint.sh && meson setup manager/b manager && ninja -C manager/b && manager/b/apklayer-manager
```

## Logs and bug reports
Every launch of an app writes its log, from the desktop's app grid as well as from a terminal: the app's output, its `android.util.Log` lines and native logs.
- `apklayer logs <package>`: the log of the app's last launch (`--previous`: the launch before). `apklayer logs` lists all log files of the instance (`~/.local/state/apklayer/<instance>/`).
- `APKLAYER_LOGCAT=1 apklayer run <package>`: the same log live in the terminal, Android log included.
- `apklayer report <package>`: one archive (`apklayer-report-<package>.tar.gz`) with the apklayer version, your distribution, desktop and GPU, the app's info and permissions, its last two launch logs and the instance's service logs.

To report a bug: open the app again, reproduce the problem, run `apklayer report <package>` and attach the archive to a [new issue](https://github.com/erfanoabdi/apklayer/issues/new/choose) together with the app's link and version and the steps to reproduce. Look through the archive first: logs can contain account names, URLs and file names.

## Community
Questions and chat: the Telegram group [@apklayer_chat](https://t.me/apklayer_chat). Bugs go to [GitHub issues](https://github.com/erfanoabdi/apklayer/issues/new/choose) (with `apklayer report`, see above).

## Layout
`cli/` the tool · `runtime/` app host, dex2jvm, Robolectric overlays · `bridge/` JNI shim, shell, host HALs · `aosp/` Android-side modules · Meson builds everything (`meson.build`); `tools/` staging from the tree (`tools/stage`), generators, host setup ·
`tests/` VM tests, sample apps · `examples/` an out-of-tree plugin · `docs/` plan, architecture, patches, licenses · `STATUS.md`, `goal.md`, `CLAUDE.md` (agent rules).

## License
AGPL-3.0-or-later for everyone (`LICENSE`, `NOTICE`); commercial licenses are available from Navotpala Tech (Bliss Co-Labs), info@navotpala.tech (`COMMERCIAL.md`). Third-party parts keep their licenses (`docs/THIRD_PARTY.md`).
