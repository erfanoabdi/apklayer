# Binary releases

What a release is made of, where each piece is installed, the `releases.json` format the manager's updater reads, and how to cut a release.
Open work: `docs/PLAN.md` "Click, Flatpak, packaging, releases"; the release plan as decided: `docs/history/PLAN-2026-11-10.md` "Next phase: binary releases".

## The pieces

| Piece | Made by | For |
|---|---|---|
| `apklayer_X.Y.Z-1~<codename>1_<arch>.deb` (uploaded with `.` for `~`) | `debian/` through `tools/release/build-deb.sh` | one OS release (noble, trixie, resolute) and CPU (arm64; amd64 experimental) |
| `apklayer-X.Y.Z-1.fc<N>.<cpu>.rpm`, `apklayer-devel-...` | `rpm/fedora/apklayer.spec` through `tools/release/fedora-rpm.sh` | Fedora 44, 45, Rawhide (x86_64, aarch64), section "The Fedora RPMs" |
| `apklayer-X.Y.Z-1-x86_64.pkg.tar.zst` | `arch/PKGBUILD` through `tools/release/arch-pkg.sh` | Arch Linux (x86_64), section "The Arch package" |
| `apklayer.erfanoabdi_X.Y.Z_arm64.click` | `tools/release/click.sh` (the noble arm64 deb's tree and a JDK image) | Ubuntu Touch 24.04 (arm64), section "The click" |
| `apklayer-runtime-<cpu>-<R>.tar.zst` + `.sha256` | `tools/release/runtime-bundle.sh <prebuilts> <cpu> <out>` | every Linux of that CPU (`<cpu>`: `arm64`, `x86_64`, the prebuilts' names) |
| `SHA256SUMS` | the release job | every file of the release |
| `releases.json` on the `pages` branch | `tools/release/releases-json.py` | the manager's updater (no GitHub API rate limit) |

`tools/release/versions` names the runtime version `R` the package needs (`runtime=`); the deb installs it as `/usr/share/apklayer/versions`
(the CLI's sign that it runs installed). Bump it whenever the prebuilts branch changes; a release that keeps it ships the same bundle again (the manager
downloads it only when the version changes). The workflow's first job (`tools/release/check-runtime.py`) enforces this: it fails before any build when the
runtime version was already released from another prebuilts commit (`runtime.prebuilts` in releases.json; older entries take their
`prebuilts-v<version>` tag), naming both commits. `converter_abi` and `data_format` are `kConverterAbi` and `kDataFormat` of `cli/version.h`;
`apklayer --version` prints them with the package version.

## The deb

Everything glibc-linked, built from the tag with the prebuilts as build inputs (`debian/rules`: the Meson build and install of `docs/INSTALL.md` with `-Dandroid_runtime=false`):

| Path | What |
|---|---|
| `/usr/bin/apklayer` -> `/usr/lib/apklayer/cli/apklayer`, `/usr/bin/apklayer-manager` | the CLI, the manager |
| `/usr/lib/apklayer/` | a mirror of a meson build dir (`cli/`, `bridge/shell/apklayer-shell`, `runtime/dex2jvm/dex2jvm.jar`), `bionic_translation/{b,cfg.d}` (the subproject at `subprojects/bionic_translation.wrap`'s revision with `patches/apply`), `native/` (the package's half of the native dir: `bin/` btload, aprop, getprop; the preload, NDK and HAL libraries; `native-runtime.jar` with the JNI shim; `jdk-patch/`; `aosp/host-classes.jar`; `share/bionic_translation/cfg.d` the library mapping; `libs/`, the Maven jars an install runs), `apklayer-manager/libslint_cpp.so` |
| `/usr/share/apklayer/` | the CLI's root: `versions`, `tools/{build,sysapps.list,host-setup}`, `runtime/host/jvm.args`, `bridge/native/{apklayer.prop,bionic_translation.cfg,android-root}`, `bridge/portal`, `aosp/hals/**.xml` |
| `apklayer-binder.service` | kernel binder only (`apklayer binder kernel`): binderfs and the instances' devices at boot (`tools/host-setup/binder.sh`); shipped disabled (`sudo systemctl enable --now apklayer-binder`): the userspace binder, the default since 0.4.9, needs no root step |

Ubuntu keeps `binder_linux` (only the kernel binder option needs it) in `linux-modules-extra-<kernel>`, which only the kernel metapackages pull in: the noble deb suggests
`linux-modules-extra-generic | linux-image-generic | linux-image-generic-hwe-24.04` (`debian/<codename>.substvars`, written by `build-deb.sh`). Other kernels must bring the module.
Debian builds it into its kernel package. Per-codename source patches, if one is ever needed: `debian/patches/<codename>/series` (copied into place by `build-deb.sh`).

## The click

Ubuntu Touch 24.04 (arm64) installs apklayer as a click (docs/history/PLAN-2026-11-10.md "Plan: Ubuntu Touch click package", docs/HALIUM.md "Ubuntu Touch: the click"):
no root, nothing on the read-only rootfs, and it survives OTA updates. `tools/release/click.sh <version> <prebuilts> <out> [<deb>]` (noble arm64, the
deb's Build-Depends and `click`; the release job passes the noble arm64 deb it built):

| Piece | What |
|---|---|
| `usr/...` | the noble arm64 deb unpacked as it is (`dpkg-deb -x`), without its root-side files (units, udev rule, the sandbox's AppArmor profile) |
| `usr/lib/apklayer/native/jdk/` | the runtime's JDK image (`jdk-image.sh` at build time: every module of the build's JDK (25 for the click, 21 or 25 elsewhere), java.base with the jdk-patch built in, the CDS archive; ~160 MB unpacked). The CLI takes it before any system Java (cli/env.cpp `findJava`; `APKLAYER_NATIVE_JAVA` still wins) and runs it as the image it is (no `--patch-module`, class data sharing on); `setup-runtime.sh` makes no per-user image from it and puts the JNI shim into the framework jars with its `jar` when the phone has no `zip` |
| `apklayer.desktop`, `manifest.json`, `apklayer.apparmor` | the manager as the click's app (`Exec=usr/bin/apklayer-manager`), app id `apklayer.erfanoabdi_apklayer`; framework `ubuntu-touch-24.04-1.x`, AppArmor template `unconfined` (policy version 2404.1: aa-clickhook refuses another for this framework, and Lomiri's launch then fails with "profile does not exist") |

The click lives in `/opt/click.ubuntu.com/apklayer.erfanoabdi/<version>/` (the user data partition), which an update replaces and removes at once:
everything that outlives a process names it through the click's own `current` link (`cli/layout.cpp` selfPath: the CLI's root, the launchers' Exec,
the always-on unit, `-Dapklayer.cli`, the runtime's links into the package half, which setup-runtime.sh now makes from the unresolved path).
A running always-on hub keeps its old, deleted files until its next start; launches after an update run the new version.
The Android runtime bundle comes from `apklayer setup` (the manager's first run) into `~/.local/share/apklayer`, as with the deb. The manager installs no click update
(one registered for the person alone would shadow it): a newer version in `clicks` is told by a dialog, once, and the banner stays.

## The Arch package

`arch/PKGBUILD` is debian/rules' build for Arch Linux (x86_64): the same Meson build and install with prefix `/usr`, the same files (headers and
`apklayer-plugin.pc` in the one package, `/usr/lib/pkgconfig`; plugins in `/usr/lib/apklayer/plugins`), JDK 25 from `jdk25-openjdk`
(`/usr/lib/jvm/java-25-openjdk`, which the CLI takes over Arch's default newer JDK), stripped except libdl_bio. `arch/apklayer.install` does the deb's
postinst and postrm (AppArmor profile where AppArmor has userns rules, subordinate ids, render nodes) and enables apklayerd for every user
(`systemctl --global`); pacman's own hooks update the MIME and desktop databases. `tools/release/arch-pkg.sh <version> <prebuilts> <out>` runs makepkg
(as root in a container: pacman installs the dependencies, a user `builder` builds) and fails when a library the package links to belongs to a
package `depends` does not list. The release job `arch` (`.github/workflows/arch.yml`, also runnable by hand for a test package) builds it in
`archlinux:base-devel`, installs it there and runs `apklayer --version`. The manager updates it from the release's package (`pacman -U` through PackageKit or pkexec). No aarch64 build yet (Arch Linux ARM has no official container for GitHub's arm runners).

## The Fedora RPMs

`rpm/fedora/apklayer.spec` is debian/rules' build for Fedora 44, 45 and Rawhide (x86_64, aarch64; 43 dropped at its end of life; Rawhide's RPMs are `fc46` until 46 branches), kept apart
from Sailfish OS's `rpm/apklayer.spec` so `diff rpm/apklayer.spec rpm/fedora/apklayer.spec` shows what differs. `tools/release/fedora-rpm.sh <version>
<prebuilts> <out>` builds it as root in `registry.fedoraproject.org/fedora:<N>` (dnf builddep, `git archive` of HEAD as Source0, rpmbuild); the
release job `fedora` (`.github/workflows/fedora.yml`, also runnable by hand for test RPMs) builds the six, installs each in its container and runs
`apklayer --version`. The manager updates it from the release's RPM (`packages` in releases.json).

| | Sailfish OS (`rpm/apklayer.spec`) | Fedora (`rpm/fedora/apklayer.spec`) |
|---|---|---|
| CPUs, Release | aarch64; `1` | x86_64 and aarch64; `1%{?dist}` (`fc44`...) |
| Build root | the Platform SDK's SailfishOS-5.0.0.62 target as a docker image (rpm/Dockerfile) | Fedora's own container |
| JDK 25 | `temurin-25-jdk`, built by us (rpm/temurin-25-jdk.spec) | Fedora's `java-25-openjdk-devel` (`/usr/lib/jvm/java-25-openjdk`) |
| libmd, libbsd, libunwind | built by us (rpm/*.spec) | Fedora's |
| Audio, input | PulseAudio only | also PipeWire (`libpipewire-0.3`) and libinput, as the deb |
| apklayer-manager | Slint built from source (sailfish-slint.sh; the prebuilt compiler needs a newer glibc), on Lipstick's wl_shell (`-Dwlshell=true`) | Slint's prebuilt (manager/fetch-slint.sh), xdg-shell |
| Desktop file | Lipstick's icon path, no single-instance lock, sailjail off | as installed |
| wget | Recommends (Chum only) | Requires `/usr/bin/wget` (wget2-wget) |
| Sandbox side | none | the deb's: AppArmor profile where AppArmor has userns rules, udev render rule, subordinate ids, `apklayerd` user unit on by a preset |
| Requirements filter | `.*\.so\(\)` and `lib[a-z]*_bio`: Sailfish's rpm writes unversioned sonames as `libc.so()(64bit)` | `lib*.so` bare or with `(`: Fedora's rpm writes `libc.so`, `libc.so(LIBC)(64bit)`; `lib*_bio` (`libstdc++_bio`) |
| Strip | rpm's | rpm's off (`__strip /bin/true`), `strip --strip-unneeded` on every ELF but libdl_bio, as dh_strip; shebang mangling off under /usr/lib/apklayer |
| `/userdata/apklayer` | made in %post (phones with a small home) | no |

## Nightly builds

`.github/workflows/nightly.yml`, every night at 03:00 UTC (and by hand: Actions -> nightly -> Run workflow; `force` builds even when nothing
changed). Switched off on GitHub for now (owner, 2026-12-14; `gh workflow enable nightly.yml`). It builds main's debs, Arch package and Fedora RPMs (deb.yml, arch.yml, fedora.yml), as one
GitHub pre-release with the tag `nightly`, deleted and made again each time (only the latest nightly exists). Version `<meson.build's version>+git<UTC
date>.<commit>`: after that release, before the next (dpkg, pacman, rpm and compareVersions agree); asset names have `.` for `~` and `+`. Not in
releases.json (the manager's updater never offers one; compareVersions counts a nightly newer than its release, so no downgrade is offered either),
not tagged `v*` (release.yml does not run), no Flatpak, Sailfish or click. The runtime (`tools/release/nightly-prebuilts.py`, in the job `prep`): `runtime=` not released yet: the
prebuilts branch tip and its bundles; released, with the tip's `common/`, `arm64/`, `x86_64/` trees equal to the released commit's: that commit and no
bundle (commits that only touch `experiments/` change nothing); released from other content: the nightly fails with "bump runtime=", so no bundle
ever carries a released version with other files. When neither main nor the prebuilts commit changed since the last nightly (its notes say `Built from main <commit>, prebuilts <commit>`), nothing is built.

## The runtime bundle

The Android half (Apache-2.0 content of the prebuilts branch for one CPU). Files at the top of the tarball:

```
runtime.json        {"version": R, "cpu": "arm64", "main_commit": "<main commit the prebuilts match>", "contents": [...]}
android-libs/       Android's libraries (prebuilts <cpu>/android-libs/lib64)
android-root/       the Android root (prebuilts <cpu>/android-root)
aosp/               Robolectric_all.jar, sim-classes/, android-all/ (the framework, under both names Robolectric asks for)
android-stub.jar    the SDK's android.jar
arm32-bridge/       x86_64 only: armeabi-v7a apps (prebuilts x86_64/arm32-bridge; docs/ARM32.md)
system-apps/        the providers, DocumentsUI and webview.apk for the first run
```

Install (what apklayer-manager does): unpack into `~/.local/share/apklayer/runtime/R/` (`$XDG_DATA_HOME` is honoured) and point the symlink
`runtime/current` at `R`; by hand: `mkdir -p ~/.local/share/apklayer/runtime/R && tar --zstd -xf apklayer-runtime-<cpu>-R.tar.zst -C ~/.local/share/apklayer/runtime/R && ln -sfn R ~/.local/share/apklayer/runtime/current`.
The installed CLI takes `runtime/current` (else `runtime/R` of its `versions`) as its native dir: on first use, and again after each package or runtime update, it runs
`<share>/tools/setup-runtime.sh` (installed from `tools/release/setup-runtime.sh`; run under a lock) which refuses a runtime another build's half owns (its `native-runtime.jar` link resolves elsewhere; a dev tree must use `APKLAYER_NATIVE`) and otherwise links the package's half in (with its library mapping), puts the JNI shim into the framework jars
and instruments the framework once (a few minutes). Without the bundle, commands that start Android code say where it is missing.
Environment variables (`APKLAYER_NATIVE`, `APKLAYER_ANDROID_LIBS`, ...) still override every path; a source tree keeps working as before (no `versions` at its root).

## releases.json

```json
{
  "latest": "0.1.0",
  "releases": [
    {
      "version": "0.1.0",
      "date": "2026-11-05",
      "notes_url": "https://github.com/erfanoabdi/apklayer/releases/tag/v0.1.0",
      "converter_abi": 1,
      "data_format": 1,
      "runtime": {"version": "0.1.0", "prebuilts": "<prebuilts commit>", "assets": {"arm64": {"url": "https://github.com/.../apklayer-runtime-arm64-0.1.0.tar.zst", "sha256": "...", "size": 520000000, "unpacked_size": 1640000000}}},
      "debs": {
        "noble": {"arm64": {"url": ".../apklayer_0.1.0-1.noble1_arm64.deb", "sha256": "..."}, "amd64": {"url": "...", "sha256": "..."}},
        "trixie": {"arm64": {"url": "...", "sha256": "..."}}
      }
    }
  ]
}
```

- `releases` is newest first; `latest` is its first version. A missing OS or CPU means no deb was built for it (amd64 is experimental).
- Keys of `debs` are codenames (`VERSION_CODENAME` of `/etc/os-release`); CPU keys everywhere are Debian architectures (`dpkg --print-architecture`:
  `arm64`, `amd64`), also for the runtime assets (the bundle file of `amd64` is named `x86_64`).
- `converter_abi` and `data_format` are `cli/version.h`'s numbers at the tag (`docs/history/PLAN-2026-11-10.md` "Next phase: binary releases" item 8).
- `runtime.prebuilts` is the prebuilts commit the bundle was built from (what `PREBUILTS_REF` resolved to; the build jobs check out that commit).
- `packages`: the rpms (`sailfish`, `fc44`...) and the Arch package (`arch`), keyed like `debs` then by CPU (0.5.30 on). The manager takes its target from the installed package's version (`~trixie1`, `.fc44`), else os-release; assets carry `size` for the progress text.
- `debs[""]`: the trixie debs again, for managers up to 0.5.29, which look up `VERSION_CODENAME` alone (empty on Droidian, Sailfish OS, Fedora, Arch).
- The manager downloads `runtime.assets.<arch>` into `runtime/<runtime.version>/` when that version differs from what it has, checking `sha256`.
- `size` and `unpacked_size` (bytes, since 0.4.10) let setup check the free space before it downloads; the bundle's zstd frame also records its
  unpacked size (runtime-bundle.sh: `--stream-size`), checked again before unpacking (a bundle without one is counted by decompressing it).

## Cutting a release

Tags are plain `vX.Y.Z` (no `-rc`: `releases-json.py` sorts versions as integers and fails after the builds). The release is made at once, not as a draft; `docs/RELEASE-0.5.0.md` is the worked checklist with verification and rollback.

1. On `main`: `tools/release/versions` (`runtime`, bumped if the prebuilts changed), `cli/version.h` and the code are what should ship; set
   `meson.build`'s project version to X.Y.Z for source builds (the deb's `apklayer --version` prints the package version either way).
2. Tag the prebuilts commit the release builds from, then main, and push both tags:
   ```sh
   git tag prebuilts-vX.Y.Z <prebuilts commit>
   git tag vX.Y.Z <main commit>
   git push origin prebuilts-vX.Y.Z vX.Y.Z
   ```
3. The `release` workflow first checks `runtime=` against releases.json (a runtime version released from other prebuilts fails: bump it), then builds the four debs and the bundle, makes the GitHub Release `vX.Y.Z` and commits the entry to `releases.json` on `pages`.
   A dry run without releasing: Actions -> release -> Run workflow (version, prebuilts ref); it prints the `releases.json` entry.
   One kind of package alone, as a test (artifacts, nothing released): Actions -> deb, arch or fedora -> Run workflow (version, prebuilts ref); release.yml calls these three workflows.
4. Once: the `pages` branch exists on GitHub and Pages serves it (Settings -> Pages -> Deploy from branch `pages`, `/`).

Local build of one deb, the same steps (Ubuntu 24.04 container or machine, in the source tree):

```sh
sudo apt-get build-dep ./
tools/release/build-deb.sh noble 0.1.0 <joined prebuilts checkout> out/
tools/release/runtime-bundle.sh <prebuilts> arm64 out/
```

`runtime-bundle.sh` also builds the TTS engine into the bundle (docs/TTS.md), so it needs an Android SDK (`ANDROID_HOME` with `platforms;android-36.1` and
`build-tools`, from `sdkmanager`), a JDK and `zip`; it stops at once, saying so, without one.

## First run: `apklayer setup`

One command does the per-user first run and the runtime updates; apklayer-manager runs it and shows its lines (`manager/src/setup.cpp`), the deb's postinst
downloads nothing. The code that looks releases.json up, downloads with a SHA256 check and unpacks the bundle is `common/` (fetch, releases, json, proc),
compiled into both the CLI and the manager.

```
apklayer [--instance ID] setup [--check] [--update] [--bundle <file|file://|URL>] [--microg | --gapps] [--fdroid]
apklayer setup --move-data <dir>
```

Output, tab separated: `step <id> <state> <detail>` (ids: binder, java, runtime, providers, system-apps, microg, gapps, fdroid; states: todo, running, done,
failed, skipped), `progress <0..1|-1>`, and with `--check` (which changes nothing) `latest <version> <runtime version> <date>`. Idempotent: the runtime
is fetched when none is installed (`--update`: when the release has a newer one), the system apps the runtime changed since the last setup (each APK's sha256 in `~/.local/share/apklayer/system-apps.sha256`; replaced with their data kept; `setup-done` marks the first setup).
Space: the bundle downloads into `runtime/.downloads` (the runtime's file system, one place to check), and before a download or an unpack
setup compares the file system's free space (statvfs) with the bundle plus its unpacked size and a tenth (common/fetch.cpp `runtimeRoom`). It
fails early (`Not enough space for the Android runtime: it needs X, Y free in <dir>`, with `apklayer setup --move-data <dir>`), or removes the
runtimes other than the current one first when only that makes room (an update would remove them after switching anyway; it says so); the
current one is never removed. `apklayer setup --move-data <dir>` moves `~/.local/share/apklayer` to `<dir>` and leaves a symlink;
the first setup does it by itself on a small home with a writable `/userdata/apklayer` (docs/HALIUM.md, Sailfish). Checks: manager/tests/updater_test.cpp
(fake statvfs), tests/vm/setup-space.sh `<cli>` (a 100 MB loop-mounted data home, root).
Offline: `--bundle apklayer-runtime-<cpu>-<R>.tar.zst` (a `.sha256` beside it is checked) or `APKLAYER_RUNTIME_BUNDLE`; `APKLAYER_RELEASES_URL` names another releases.json.
On a Halium device the step `providers` seeds a new instance with graphics and camera = device (docs/HALIUM.md).
Nothing in it runs as root (no pkexec, no sudo): binder is only checked (the userspace binder, the default, needs nothing; an instance on the kernel binder needs its nodes, which the
optional `apklayer-binder.service` makes at boot; a failed step names the command), java checks for the Java 25 (`apklayer config set java <path>` names another), and the WebView's switch file is the instance's own. A runtime directory
missing `android-root/system`, `android-libs` or `aosp/android-all` (a bundle made from a prebuilts checkout of links, before runtime-bundle.sh copied
through them) counts as not installed: setup unpacks it again, and such a bundle is refused. `apklayer --version` also prints `defaultInstance`
(`ut` on a Halium device), which the manager uses when no instance is named.
