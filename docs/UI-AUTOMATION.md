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

**What the dump covers**: every shown window of the app (activity, dialogs, popups), each view with uiautomator's attributes, and the nodes
of views that draw their content themselves through their accessibility provider (Jetpack Compose, WebView). Password fields have no text.
Games and other apps that draw on a SurfaceView or GL surface have one node for it: use `apklayer screenshot` and coordinates.

**How it works**: the CLI calls the instance hub's binder dump (`servicetool dump apklayer.instance ui ...`), the hub (`HubUi`) hands the
command to the package's window process (`ENDPOINT_UI`), which reads its windows on the main thread (`HostUiTree`) and sends input the way the
window shell's does (`HostUiAutomation`). Only the same Linux user's processes may call it. Test group: `ui` (tests/vm/ui.py).
