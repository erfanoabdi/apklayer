<p align="center"><img src="data/apklayer.svg" width="180" alt="apklayer logo: an Android robot in layered glass"></p>

# apklayer

Run Android APKs natively on Linux: real Android userspace, no emulator, no VM.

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

**Works:** over 40 real apps draw and run (current F-Droid versions of Thunderbird, Element, Organic Maps, OsmAnd, VLC, mpv, FluffyChat, Telegram, NewPipe, Firefox (Fennec) and more: `tests/corpus/results.md`): GPU rendering, WebView, SurfaceView/TextureView, native games, media and audio (record and play), the system's own providers (settings, media, contacts, calendar, downloads, documents), keystore2, app installs from stores, apps talking to each other through the instance hub, several instances side by side.
**Host:** arm64 Linux (needs the staged Android libraries); x86_64 is staged but untested. **In progress:** Vulkan presentation (needs a real GPU), startup time. Status: `STATUS.md`, plan: `docs/PLAN.md`.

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
bin/apklayer instances | instance create|remove <id> | prop [set KEY VALUE | unset KEY] | info | clear-data | permissions [grant|revoke] | stop <package> | status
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
