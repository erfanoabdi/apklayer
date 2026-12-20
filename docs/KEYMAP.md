# Key mapping for touch-only games

A keyboard, mouse or gamepad plays a game that only knows touches. The mapping is a file per app, `~/.config/apklayer/keymap/<package>.conf`
(`$XDG_CONFIG_HOME` if set), read by the shell (`bridge/shell/keymap.c`); it is read again whenever it changes.

```
toggle f8                              # optional; F8 is the default
tap q 0.25 0.50                        # a key down: a finger down and up at that spot
hold space 0.75 0.25                   # the finger is down while the key is
swipe e 0.2 0.2 0.8 0.2                # on key down: a finger from one spot to the other (8 steps, no timing)
joystick w s a d 0.5 0.8 0.1           # up down left right keys, centre, radius (a share of the shorter side): one finger around the centre
```

Positions are 0..1 of the app's area, so a resize or a scale change keeps them. Keys: `a`..`z`, `0`..`9`, `f1`..`f12`, `space enter esc tab up down left
right lshift lctrl lalt`, `mouse1`..`mouse5` (left, right, middle, side, extra), `pad-a pad-b pad-x pad-y pad-lb pad-rb pad-back pad-start pad-l3 pad-r3`,
or `k<evdev code>`.

- **On and off:** F8 turns the mapping on or off for the focused window (a window with no mapping keeps its F8). While it is on, a mapped key does not reach
  the app; every other key types as before. Off, nothing changes.
- **Editor:** Ctrl+F8. An overlay shows the spots. Click a spot (left button), press its key: saved at once (the same key again moves it). Right click
  within 24 px of a spot deletes it. Esc ends. The editor makes taps; `hold`, `swipe` and `joystick` come from the CLI or the file.
- **CLI:** `apklayer keymap <package> list | clear | unset <key> | set tap|hold <key> x y | set swipe <key> x1 y1 x2 y2 | set joystick <u> <d> <l> <r> cx cy r | set toggle <key>`.

The fingers are `MSG_TOUCH` with ids from 1000 (shell.h), next to the compositor's touches; the host gives them Android pointer ids as for any finger.

Limits: no mouse look (a captured mouse's motion is not turned into a swipe), no gamepad sticks (buttons only; the stick still reaches the app as
a gamepad), no mapping edit of `hold`/`swipe`/`joystick` in the overlay, the mapping is per window (it turns off when another window gets the keyboard), a
swipe has no speed. Tested with the shell's test input only (`tests/vm/keymap.py`, group `keymap`); not with a real mouse or gamepad, not on phones.
