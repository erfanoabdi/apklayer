# apklayer: status

Read first: `CLAUDE.md` (rules), `goal.md`, this file. Open work: `docs/PLAN.md`. History: `CHANGELOG.md`.

## URGENT (2026-12-05): the build tree is destroyed
`~/los24` on `aer_erfan_ubuntu` (with `out/`) was deleted by a task's build script. No AOSP or Berberis builds until the owner decides how to restore it; keep writes on that disk low if file recovery is wanted. Cause and evidence: `CHANGELOG.md` 2026-12-05.

## State (2026-11-17)
- About 60 real apps draw and run, current F-Droid versions included (`tests/corpus/results.md`); Google apps through microG; GApps account setup remains unresolved: GMS 26.44 locally added the account, but its later setup screen reported a Google server communication error (CHANGELOG 2026-11-15). Full suite on UTM (2026-11-04, after the startup/media/installer/cleanup rounds): 43 of 44 groups pass; vulkan-present cannot pass on either VM; it passes on the owner's x86_64 PC (real GPU), where the x86_64 route runs.
- Released: v0.1.0, v0.2.0, v0.2.1 (2026-11-04), v0.3.0 (2026-11-05; one Meson build), up to v0.5.0 (2026-11-17), v0.5.1 (2026-11-17), v0.5.2 (2026-11-17), v0.5.3 (2026-11-20, re-released with the Sailfish RPMs), v0.5.4 (2026-11-20; runtime bundle 0.5.3 from prebuilts 77dd42af), v0.5.5 (2026-11-21), v0.5.10 (2026-12-04, hot release: GApps persistent-process crash, mouse wheel/buttons/capture; runtime bundle 0.5.9, prebuilts 3c0ea154), v0.5.11 (2026-12-05: performance rounds 2-3, berberis 0258-0288, Google Sign-In calling activity; runtime bundle 0.5.11, prebuilts 39c34c8d), v0.5.6 prepared (runtime bundle 0.5.6 from prebuilts e8904ab0; next runtime 0.5.5 from prebuilts 99acf395 (local, not pushed); docs/RELEASE-0.5.0.md; runtime bundle 0.5.0, `tools/release/versions`; docs/RELEASES.md). Since 0.1.0: Bluetooth, USB, camera, fake sensors/GNSS/vibrator (`providers.toml`), `apklayer logs|report`, the host binder context (Halium), apps' real target SDK. Meet works in a call: join, sound, remote video (owner checked, 2026-11-04).
- Halium (Volla X23, Ubuntu Touch, 2026-11-05): with `graphics = device` apps and GL games draw on the device's Mali GPU; `camera = device` works (camera2 and Camera1, Open Camera live on both cameras); vibrator, GNSS (lomiri), sensors (sensorfw), audio (PulseAudio backend) and H.264 video all run on the phone; media = device (the device's hardware Codec2: H.264 decode into a SurfaceView, encode; 2026-11-09) works and is the default on Halium with graphics = device (docs/HALIUM.md "Hardware providers").
- Ubuntu Touch as a click (2026-11-09): `tools/release/click.sh`, release job `click`; the Volla X23 runs it instead of the deb (no root, its own JDK, survives updates and reboots; docs/HALIUM.md "Ubuntu Touch: the click").
- Window style (2026-11-05): mobile (maximized, navigation bar, phone density) or desktop, `apklayer settings set window-mode`; immersive mode done, phone window check pending (docs/PLAN.md "Needs real hardware or a person").
- Per-app sandbox (2026-11-08, milestone two, still off by default: `APKLAYER_SANDBOX=1`): Android's /data view and groups, kernel caller uids, D-Bus helpers through apklayerd, a spare per app, the deb's AppArmor profile/udev rule/unit; what remains before it is the default: docs/PLAN.md "Sandbox (before it can be the default)".
- Background push (2026-11-05, microG 2026-11-08): installing microG Services turns the instance always on (`apklayer instance autostart <id> on|off`); with every app closed microG checks in, keeps its connection to Google (heartbeats, reconnects) and gets real FCM tokens, and a cloud message wakes the closed app (groups `push`, `push-microg`). A real message on Parallels is prepared, it needs a deb with this round (docs/PLAN.md "Needs real hardware or a person").
- Binder (2026-11-09, for 0.4.9): apklayer's userspace binder (bridge/binderd, docs/BINDER.md) is the default, no root step; the kernel's is an option (`apklayer binder kernel`, the manager's Hardware page). Test groups run on userspace; `binder-kernel`, `host-binder-kernel` keep the kernel's.
- Runtime identity (2026-11-13): app property calls use AOSP defaults; VMRuntime queries and native maps/smaps/map_files/status group views are covered. Native suite (24 tests, including ELF/module/unwind checks), runtime-identity/art-maps APKs and native-bridge pass on UTM ARM64 and x86 translation with userspace binder. Waydroid ART baseline obtained. App/shared/provider classes now have actual PathClassLoader ownership; JNI/CDS tests pass on both architectures, and WebView survives new configuration contexts. Installed and in-memory DEX now share property/native-load/service transformations with per-loader metadata. Actual ART layouts/JNI IDs, boot-parent identity and other inspection gaps remain active in PLAN.
- GLES ANGLE: Hardware tab has an auto/on/off switch, also shown in the Graphics provider card. Google ANGLE `f0d596b6` x86_64/x86 libraries built for Android 17 API 37 (no ARM64 payload) with Vulkan and GLES 3.2 override are in `runtime/angle/vendor`; Linux ANGLE host EGL/GLES for GBM transfer and, in ANGLE mode, SurfaceFlinger's compositor EGL/GLES are in `runtime/angle/host`. PGR/Azur Lane logs showed compositor import failures; the compositor now selects Linux ANGLE in source and NVIDIA CPU-mapped windows retain tiled allocation. AIDA64 logs showed NVIDIA Android WSI present-fence status returning `VK_ERROR_OUT_OF_HOST_MEMORY`; ANGLE patch 0003 disables that path. 3DMark's virtual display is black and reports its acquire limit plus sync timeouts. The x86_64 EGL shim and Noble package (including patched Android x86/x86_64 ANGLE libraries) built successfully. PGR, AIDA64, Azur Lane, and 3DMark still need runtime checks. GLES 3.2 still needs a dedicated probe.
- Guest code on native arm64 (2026-11-14): app-namespace callers see Android's linker view (bionic_translation 0073: dlopen of host/private libraries fails, dladdr/dl_iterate_phdr show Android modules) and raw `svc` syscalls are answered through the path layer and /proc views (0074 + bridge/native/raw_syscall.c: guest libraries in one address window, seccomp-bpf trap on the instruction pointer; design in docs/PLAN.md). A guest launch maps `#!/bin/sh` to `/system/bin/sh` on every path. Tests: tests/native/raw-syscall.c, hello-environment.
- Open work by area: `docs/PLAN.md`.

## How to work here
- A new machine: `docs/INSTALL.md` (prebuilts branch, build, first app).
- Build: `meson setup b --prefix <dir> -Dprebuilts=<prebuilts> && ninja -C b && meson install -C b --skip-subprojects [--only-changed]` builds and stages everything (bionic_translation as a patched subproject, pinned jars, native runtime, host classes, framework jars instrumented once; `-Dgfxstream=` for ES 1); the tree's `bin/apklayer` uses that install. Staging from the tree: `tools/stage`.
- Upstream edits are patch files only (`patches/`, applied by `patches/apply`; index in `docs/PATCHES.md`). Android-side modules: edit `aosp/`, `tools/sync-aosp.sh`,
  incremental builds in `~/los24` (`docs/AOSP-BUILDS.md`), then install the output on both VMs (take a module's library from `out/soong/.intermediates/vendor/apklayer/...`: `m <module>` does not refresh `system/lib64`) and run `tools/gen/tree-files-lock.py`.
- Tests: one `tests/run [-j N] [group...]` per VM tree at a time (a lock refuses a second; put groups in one run with -j) (groups in `tests/groups.toml`; each its own instance; it pushes the tree, then `ninja` and `meson install` into `<repo copy>/inst`; `-Dprebuilts` from `APKLAYER_PREBUILTS` in `APKLY_VM_ENV`).
  Second VM: `APKLY_VM_CONF=parallels`; named instances: `APKLY_SLOTS="a b"` (space-separated). Corpus: `CORPUS_INSTANCE=<id> python3 tests/corpus/run.py <app>`.
- Screenshots: `apklayer [--instance ID] screenshot <package> <out.png>` (the app's own SurfaceFlinger picture). Input into one instance's window:
  `instance.inject` (tests/lib/instance.py); kernel keys (`instance.keys`) go to the shared desktop's focus and are only for input-desktop.
- CLI (`cli/`): `--version | reconvert <pkg>|--all-stale | launcher show|hide | install [--system] | run | list | uninstall | stop [<package>] | hub | wait hub | screenshot | info | clear-data | permissions [grant|revoke] | instances |
  instance create|remove|autostart <id> [on|off] | prop [set|unset] | status | ime enable|disable | settings [list]|set KEY VALUE|unset KEY | gpus | gpu set|unset | daemon | home-access <pkg> on|off | logs [<pkg>] | report <pkg> | providers [set <domain> <backend> [k=v...]|unset <domain>]`. State and logs: `~/.local/state/apklayer/<instance>/`.
- Hardware plugins (out of tree, `apklayer-dev`): `docs/PLUGINS.md`; example in `examples/`.
- Manager UI: `manager/fetch-slint.sh && meson setup manager/b manager && ninja -C manager/b`.

## Test VMs
- **UTM** (default): host and password in `tests/vm/local.conf` (untracked; `local.conf.example`). Ubuntu 26.04 arm64, GNOME Wayland, Venus Vulkan 1.4, virgl
  ES 3.0, 10 CPUs, 30 GB. Repo copy `~/apklayer`, runtime `~/arm64-native`, libraries `~/android-arm64`, bionic_translation `~/bt-arm`. After a reboot:
  `sudo tools/host-setup/binder.sh [instance...]` (only for the kernel-binder groups). `/tmp` is tmpfs: no big files there.
- **Parallels**: `ssh parallels@10.211.55.4` (key auth, passwordless sudo), Ubuntu 24.04 arm64, glibc 2.39 (rebuild glibc parts there; Android libraries copy as
  they are), 12 CPUs. Runtime `~/apklayer-rt` (env `~/.config/apklayer/env`), repo copy `~/apklayer`. Its default instance holds the owner's apps.
- Neither VM can present Vulkan; a real PC is needed for that and for x86_64.

## References on this machine
Mac.apk, Robolectric, android_translation_layer (all in `~/GitHub`), Husk (GPL, read-only reference, never copied). LineageOS tree `~/los24` in OrbStack
`ubuntu22-x86` (`orb -m ubuntu22-x86 bash -c ...`).

## Facts that bite
- `ro.*` properties are write-once: every stack start gets a fresh store.
- Process lookup: Android processes carry their process name in `/proc/<pid>/cmdline`; find an instance's processes by `APKLAYER_INSTANCE` in `/proc/<pid>/environ`
  or the recorded `run.*` pids (killing rules: `CLAUDE.md`). Do not attach `jcmd` to app JVMs (it ended Fennec).
- After an edited bionic_translation patch: ninja and install (the reconfigure resets the subproject when the edited series no longer matches; a new patch is picked up by ninja itself).
- Files deleted in git stay on the VMs after a push: remove them there by name. macOS tar: `COPYFILE_DISABLE=1`, `tar -c -f - --no-xattrs`.
- dex2jvm needs `android-all` on its own classpath; its output needs `@DoNotInstrument` (`DenyInstrument`). gcc 15 makes implicit declarations errors.
