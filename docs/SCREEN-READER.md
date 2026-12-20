# Screen readers (AT-SPI)

`bridge/portal/atspi.py <package>` makes a running app readable by the desktop's screen reader (Orca) and any other AT-SPI client. Run it next to the
app (as the user, on the desktop session; from a sandbox through `apklayer portal helper atspi.py <package>`; the instance comes from
`APKLAYER_INSTANCE` / `--instance`). It prints `ready` once exported and runs until killed.

How: the node tree is the one `apklayer ui dump` prints (HostUiTree), polled once a second. It is exported on the accessibility bus (`org.a11y.Bus`
GetAddress) as an application embedded into the registry (`org.a11y.atspi.Socket.Embed`), with `Accessible`, `Component`, `Action`, `Text`,
`Application` and the `Cache` libatspi reads. Android view classes become roles (Button push button, EditText text entry, CheckBox, RadioButton,
Switch/ToggleButton, SeekBar slider, ProgressBar, ImageView, TextView label, other views panel; each window a frame). Name: the content
description, else the text (a password's text is not in the dump). Extents are the app's pixels; window and parent coordinates are relative to those
nodes. States: enabled, showing, focusable, focused, checked, editable. Action `click` on clickable nodes (`focus` on focusable ones); `DoAction` and
`GrabFocus` tap the node's center through `apklayer ui tap`, the app's own input path.

Events (when a dump differs from the last one): `object:state-changed:focused` and `:checked`, `object:text-changed:insert|delete`,
`object:property-change:accessible-name`, `object:children-changed` for windows, Cache Add/RemoveAccessible.

Android side: `settings.py` reports `org.a11y.Status ScreenReaderEnabled` as `screen-reader`; the hub writes it to `Settings.Secure
accessibility_enabled`. Not checked: that `AccessibilityManager.isEnabled()` in an app follows it. Apps get no accessibility-service events.

Test: `tests/run a11y` (tests/vm/a11y.py, hello-input) reads the tree with libatspi as Orca does and does a click through `Action.DoAction`.

Not covered: the helper is started by hand (not when Orca starts); the dump is polled (events lag up to a second), not pushed; caret, selection,
`SetCaretOffset`, text insertion, `Value` (sliders, progress), `Selection`, `Table`, relations, scrolling, per-line/word text granularity (the whole text
is one line); the window's desktop (screen) offset in `GetExtents` for the screen coordinate type; focus events are emitted but not tested; no Orca
speech was verified.
