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

Interfaces: `Accessible` (relations: `android:labelFor` gives LABEL_FOR / LABELLED_BY, and the field takes the label as its name), `Component` (extents in
window, parent and screen coordinates of the app's screen; `GrabFocus`, `ScrollTo`), `Action`, `Text` (caret, selections, `SetCaretOffset`, character, word, line
granularity; lines split at newlines), `EditableText` (insert, delete, set contents), `Value` (SeekBar, ProgressBar; settable). The frontmost window is ACTIVE
(`window:activate`). Changes go back to the app through `apklayer ui act X Y NAME` (select, insert, delete, settext, value, reveal, focus: the view's own
accessibility actions) and `ui tap`; the calls are queued and answer at once (libatspi waits 800 ms), the new state arrives as the next update.

Updates are pushed: `apklayer ui watch <package> [HASH]` (HostUiAutomation) answers when the app's dump changed (the app's main thread compares it every
100 ms while a helper waits), so the helper has no timer; measured: a text change in the app is an AT-SPI `text-changed` event after 0.09 s.

Auto-start: the hub reads `org.a11y.Status ScreenReaderEnabled` (settings.py); while it is on, HubScreenReader runs one `atspi.py --auto <package>` per app window
process of the instance (scan once a second) and ends them when it goes off or the app ends. Nothing is started by hand. The flag also reaches the apps:
`AccessibilityManager.isEnabled()` and its state listeners follow it (HostConfiguration), `Settings.Secure accessibility_enabled` too.

Tests (each in a throwaway D-Bus session with its own accessibility bus, `DISPLAY=:71`/`:72` names its socket `bus_71`/`bus_72`: never start a session bus without a
DISPLAY here, the launcher would replace the desktop's `at-spi/bus` socket): `tests/run a11y` (tests/vm/a11y.py, hello-a11y: auto start and stop, roles,
relations, focus events, Text, EditableText, Value, ScrollTo, dialog window extents, AccessibilityManager); `tests/run a11y-orca` (tests/vm/a11y-orca.py: the real
Orca on a private Xvfb reads the app; what it says comes from its debug log "SPEECH OUTPUT": the focused field and its label and text, a focused button, a label).

Not covered: `Selection`, `Table`; text layout (word wrap lines, character extents are the node's box); a keyboard-driven Orca session (no key input into the private
X server); no accessibility-service events for apps (`getEnabledAccessibilityServiceList` is empty, the apps' own services are not run).
