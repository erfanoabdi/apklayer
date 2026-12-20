# Driving apps from CI: `apklayer ui`

What `uiautomator dump`, `input tap` and `input text` give a CI job on Android, for an app running in an apklayer instance. The commands go to
the app's own window process (no desktop, no window focus, no shell test input), so several jobs can drive several instances at once.

```sh
apklayer run com.example.app &                         # or: apklayer --instance ci1 run ...
apklayer ui wait com.example.app timeout=60000          # until its first window shows
apklayer ui wait com.example.app text="Sign in"         # until a node matches
apklayer ui dump com.example.app -o screen.xml          # uiautomator XML (Appium/uiautomator2 parsers read it)
apklayer ui tap com.example.app id=username             # a finger tap on the match's center
apklayer ui text com.example.app "ci-user"              # typed into the focused field (as an input method commits it)
apklayer ui key com.example.app ENTER
apklayer ui tap com.example.app text~=continue          # contains, any case
apklayer ui swipe com.example.app 500 1500 500 300      # scroll down
apklayer ui gone com.example.app timeout=5000 text="Loading…"
apklayer screenshot com.example.app result.png
apklayer stop com.example.app
```

| command | arguments | prints |
|---|---|---|
| `dump` | `[-o FILE]` | the windows as uiautomator XML |
| `find` | `SELECTOR...` | every match: bounds, center, class, id, text, desc |
| `tap`, `longtap` | `X Y` or `SELECTOR...` | `tap X,Y` (long: 800 ms) |
| `swipe` | `X1 Y1 X2 Y2 [MS]` | default 300 ms |
| `text` | `STRING` | into the focused text field; fails when none has focus |
| `key` | `CODE` or `NAME` | Android keycodes: `BACK`, `ENTER`, `TAB`, `DPAD_DOWN`, `KEYCODE_ESCAPE`, `66` |
| `back` | | the Back key |
| `wait` | `[timeout=MS] [SELECTOR...]` | the first match (default 10 s); without a selector, until the app shows a window |
| `gone` | `[timeout=MS] SELECTOR...` | until nothing matches |

**Selectors**: `KEY=VALUE` terms that must all hold. `text=` and `desc=` exact; `text~=` and `desc~=` contain (any case); `text/=` and `desc/=`
a regular expression over the whole string; `id=` the full resource name (`pkg:id/name`) or its entry name; `class=` the full or the simple
class name; `clickable=`, `checked=`, `enabled=`, `selected=`, `focused=`, `scrollable=` `true|false`; `index=N` the N-th match (from 0),
counting from the frontmost window (a dialog's button before the activity's).

**Exit status** 0 done, 1 failed with the reason on stderr (no match, no window, a timeout), 2 a usage error.

**Coordinates** are the app's pixels, the same as the dump's `bounds` (not the desktop's logical pixels): a `tap X Y` taken from a dump
hits that node whatever the window's scale.

## From adb to apklayer

| Android (adb) | apklayer |
|---|---|
| `adb install app.apk` | `apklayer install app.apk` (`-d` downgrade) |
| `adb shell am start -n pkg/.Main` | `apklayer run pkg` |
| `adb shell uiautomator dump` | `apklayer ui dump pkg [-o file]` |
| `adb shell input tap X Y` | `apklayer ui tap pkg X Y`, or by selector: `apklayer ui tap pkg text=Login` |
| `adb shell input text "hi"` | `apklayer ui text pkg "hi"` |
| `adb shell input keyevent BACK` | `apklayer ui key pkg BACK` (or `ui back pkg`) |
| `adb shell input swipe x1 y1 x2 y2 ms` | `apklayer ui swipe pkg x1 y1 x2 y2 [ms]` |
| long press | `apklayer ui longtap pkg X Y` or by selector |
| (Espresso/UiAutomator waits) | `apklayer ui wait pkg [timeout=MS] SELECTOR`, `ui gone`, `ui find` |
| `adb exec-out screencap -p` | `apklayer screenshot pkg out.png` |
| `adb logcat` | `apklayer logs pkg` |
| `adb shell pm clear pkg` | `apklayer clear-data pkg` |
| `adb shell am force-stop pkg` | `apklayer stop pkg` |
| several emulators | `apklayer --instance ci1 ...`, `apklayer --instance ci2 ...` (each its own apps, data and hub) |

## An adb endpoint: `apklayer adb on`

`apklayer [--instance ID] adb on|off|status` lets the host's adb, Android Studio and Gradle see the instance as a device, as the Android Emulator does
(Innkeeper's idea): a small adbd (cli/adb.cpp) listens on `127.0.0.1` on an odd port of 5555..5585, where the adb server scans for emulators, so
`adb devices` lists `emulator-<port-1>` without `adb connect`, and Gradle's `installDebug` / `connectedAndroidTest` take the serial. Off by default; `on`
survives `stop` (the instance's hub starts it again). Only the key in `~/.android/adbkey.pub` is accepted (the client signs a token, checked in
cli/adb_auth.cpp; a public key of another client is never accepted, nothing is shown to the user). Loopback only.

Its commands map onto the ones above, no Android shell: `getprop`, `pm list packages`, `pm install` / `cmd package install -S N` (what `adb install`
streams) / `install-create|write|commit` (split APKs) / `uninstall` / `clear`, `am start -n pkg/.Activity` (runs `apklayer run` and waits for the window),
`am force-stop`, `am instrument -w [-r] [-e K V] <test pkg>/<runner>`, `input tap|swipe|text|keyevent`, `screencap -p`, `logcat` (the app's log; followed
until the client ends, `-d`/`-t N` print and end), `dumpsys [-l|package P|window|activity|<service>]` (a service's own dump), `settings get|put|delete|list
global|secure|system` (the hub's Settings provider, the one apps read), `wm size|density`, `echo`, `exit N`, and `sync:` (`adb push`/`pull` for
`/data/local/tmp`, `/sdcard`, `/storage/emulated/0` of the instance). `input`, `screencap` and `logcat` act on the package `am start` launched last.
The protocol: `shell_v2` (the exit status; stderr apart; a pty for `adb shell` without a command: a small shell over this same table, prompt and echo),
`forward tcp:|localabstract:|localfilesystem:|jdwp:<pid>` (the device's streams are connections from this machine's loopback: same port numbers),
`reverse tcp:A tcp:B` (the device side listens on 127.0.0.1:A; A = B is refused, one loopback would loop), `adb connect 127.0.0.1:<port>` (the same
endpoint over TCP), `jdwp` / `track-jdwp`. Apps `am start` and `am instrument` launch run with the JDWP agent on a free loopback port
(`APKLAYER_ADB_JDWP=0` turns that off); `adb forward tcp:N jdwp:<pid>` + a debugger attaches (pids are the app JVM's). Anything unknown answers
`not supported` on stderr (exit 127).

**`am instrument`**: the test package's `<instrumentation android:targetPackage>` names the app; it is stopped, then started as one JVM whose loader also
holds the test package's classes, with the runner (`AndroidJUnitRunner` or any `Instrumentation`) started in place of the launcher activity
(`HostInstrumentation`). `getTargetContext()` and the application are the real app; `sendStatus`/`finish` come back as `am` prints them
(`INSTRUMENTATION_STATUS: key=value`, `INSTRUMENTATION_STATUS_CODE`, `INSTRUMENTATION_RESULT`, `INSTRUMENTATION_CODE`; without `-r` the `stream` text).
The instrumentation context is the app's (the test package's own resources are not mapped), which tests of a plain runner do not need.

**Gradle** (group `adb-gradle`, optional, heavy): `gradlew installDebug` and `connectedDebugAndroidTest` of a generated app run against the endpoint
(`ANDROID_SERIAL=emulator-<n>`, `ANDROID_ADB_SERVER_PORT`). Android Studio itself is a GUI IDE: it was not run (no display session on the test VMs for it);
its device, install, run and test paths are the ones Gradle uses through the same adb server.

## A CI job

```sh
set -e
I="apklayer --instance ci1"
$I install app.apk
$I run com.example.app &                      # runs until stopped; its output is also in `$I logs`
trap '$I stop com.example.app; $I clear-data com.example.app' EXIT
$I ui wait com.example.app timeout=60000 text="Sign in"
$I ui tap  com.example.app id=username
$I ui text com.example.app "ci-user"
$I ui tap  com.example.app text="Sign in"
$I ui wait com.example.app timeout=15000 text~=welcome
$I screenshot com.example.app out/welcome.png
$I ui dump com.example.app -o out/welcome.xml
```

Every `ui` command exits non-zero on failure, so `set -e` fails the job at the first step that does not happen. Give a `wait` a timeout that
fits a loaded runner: the app's first window and its first dump can take several seconds when the host is busy (one `ui wait` failed with
"main thread did not answer in 5000 ms" while another test group loaded the VM; the same run passed alone), so retry a first `wait` once
rather than shortening timeouts. One instance runs one job's apps: use a separate `--instance` per parallel job; a command for a package that
has no window in that instance exits 1 ("shows no window in instance ...").

**Tested** (group `ui`, UTM and Parallels, test app `hello.input`): wait, dump, `dump -o`, tap by selector and by `X Y`, longtap, swipe, text,
key, back, find, gone, failures and exit codes, screenshot, a second `--instance`. WebView (group `ui-webview`: the WebView node, tap X Y, text accepted; arrival of the text in the page is not checked). a dump of 12000 views (4.5 MB, larger than a binder reply) arrives whole. **Not tested yet**: input into a Compose text field, apps with several windows beyond the test app's.

**What the dump covers**: every shown window of the app (activity, dialogs, popups), each view with uiautomator's attributes, and the nodes
of views that draw their content themselves through their accessibility provider (Jetpack Compose: its nodes, with text and bounds, are in the dump; `wait`, `find` and `tap` by text work: checked on Simple Play Integrity Checker 1.4.0). A WebView shows as one `android.webkit.WebView` node: the page's own elements are not in the dump (Chromium's accessibility tree is off), so tap and type by coordinates; a page's field takes focus only once the page has loaded (about 15 s after the window on the test VM), before that `ui text` fails with "no text field has focus". Password fields have no text.
Games and other apps that draw on a SurfaceView or GL surface have one node for it: use `apklayer screenshot` and coordinates.

**How it works**: the CLI calls the instance hub's binder dump (`servicetool dump apklayer.instance ui ...`), the hub (`HubUi`) hands the
command to the package's window process (`ENDPOINT_UI`), which reads its windows on the main thread (`HostUiTree`) and sends input the way the
window shell's does (`HostUiAutomation`). Only the same Linux user's processes may call it. Test group: `ui` (tests/vm/ui.py).
