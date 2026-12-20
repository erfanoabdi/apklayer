# Key mapping for touch-only games

A keyboard, mouse or gamepad plays a game that only knows touches. The mapping is a file per app, `~/.config/apklayer/keymap/<package>.conf`
(`$XDG_CONFIG_HOME` if set), read by the shell (`bridge/shell/keymap.c`); it is read again whenever it changes.

```
toggle f8                              # optional; F8 is the default (pad-start works too)
tap q 0.25 0.50                        # a key down: a finger down and up at that spot
hold space 0.75 0.25                   # the finger is down while the key is
swipe e 0.2 0.2 0.8 0.2 600            # on key down: a finger from one spot to the other over 600 ms (no ms: instant, 8 steps)
joystick w s a d 0.5 0.8 0.1           # up down left right keys, centre, radius (a share of the shorter side): one finger around the centre
look mouse 0.5 0.5 0.15 1.0            # mouse look: centre, radius, sensitivity (pixels per count); the finger drags, and is put down at the centre past the radius
look pad-r 0.7 0.5 0.15 1.0            # the right stick as the camera: deflection is the speed (500 px/s at full, times the sensitivity)
stick pad-l 0.3 0.7 0.1                # the left stick as a joystick wheel finger (pad-r also works)
macro m 0.1 0.1 200 0.2 0.2 200        # taps in sequence: x y and the ms until the next (up to 8)
pinch p 0.5 0.5 0.05 0.25 400          # two fingers along x around the centre, from radius 0.05 to 0.25 (shorter side) over 400 ms
```

Positions are 0..1 of the app's area, so a resize or a scale change keeps them. Keys: `a`..`z`, `0`..`9`, `f1`..`f12`, `space enter esc tab up down left
right lshift lctrl lalt`, `mouse1`..`mouse5` (left, right, middle, side, extra), `pad-a pad-b pad-x pad-y pad-lb pad-rb pad-back pad-start pad-l3 pad-r3`,
the triggers `pad-lt pad-rt` (an axis past half), or `k<evdev code>`.

- **On and off:** F8 turns the mapping on or off for the focused window (a window with no mapping keeps its F8). Each window keeps its own state: it stays on
  when another window had the focus; the fingers lift and the pointer lock goes while the focus is away. While it is on, a mapped key does not reach the app;
  every other key types as before. Off, nothing changes. Mouse look locks the pointer (pointerlock.c) while it is on; a gamepad stick or trigger that is
  mapped does not reach the app as a joystick.
- **Editor:** Ctrl+F8. An overlay shows the controls (tap blue, hold green, swipe orange with its end, joystick purple, mouse look pink). Tab picks the
  tool (tap, hold, swipe: two clicks, joystick: four keys, mouse look: one click); click a spot, press the key; drag a mark to move it, a swipe's end,
  or a ring to resize; click a mark and press a key to bind it again; right click within 24 px deletes; F9 the next profile; Esc ends. Saved at once.
- **Profiles:** `<package>.conf` is the default, `<package>@<name>.conf` another; `<package>.profile` names the active one.
- **CLI:** `apklayer keymap <package> list | clear | unset <key> | set <kind> ... | profile list|use <name>|new <name> | export <file|-> | import <file>`
  (kinds as the lines above; `import` checks every line).

The fingers are `MSG_TOUCH` with ids from 1000 (shell.h), next to the compositor's touches; the host gives them Android pointer ids as for any finger.

Tests: `tests/vm/keymap.py` (basics), `keymap-more.py` (timed swipe, macro, pinch, mouse look, per-window state, resize), `keymap-edit.py` (editor, overlay pixels,
profiles, import/export), group `keymap`; `keymap-pad.py` (a uinput gamepad), `keymap-mouse.py` (a uinput mouse through Mutter, alone).
The overlay is a shell surface, so `apklayer screenshot` (SurfaceFlinger's) does not show it; the test input step `overlay:<png>` writes the overlay's pixels.

Phones (Halium: Sailfish, Ubuntu Touch): the app windows there are fullscreen touch surfaces and the screen is the input, so there is nothing to map: the shell
code runs the same, but a key mapping is for a keyboard, mouse or gamepad on a desktop; a pad on a phone works through the same gamepad hook if one is connected.
Limits: a look finger stays down (at the last place) while the mouse rests; macros and pinches are written by the CLI or file, not the editor.
