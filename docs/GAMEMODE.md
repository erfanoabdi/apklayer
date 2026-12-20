# Steam Deck / SteamOS Game Mode

Game Mode runs gamescope: one fullscreen Wayland (Xwayland) window at a time, a controller and the touchscreen, no desktop. Checked here
only: `tests/run gamemode` (the fullscreen request and the shortcut output on a normal Wayland desktop). Not checked: a Steam Deck, SteamOS,
gamescope itself (it does not start on the test VM: its Vulkan compute pipelines fail on llvmpipe).

## Commands

- `apklayer gamemode <package>`: `apklayer run` with the window asked for fullscreen (`xdg_toplevel.set_fullscreen`), so no title bar and no
  navigation bar, whatever `window-mode` says. The shell also does this when `GAMESCOPE_WAYLAND_DISPLAY` is set (gamescope sets it), so a plain
  `apklayer run` started inside gamescope is fullscreen too. `gamemode` tells a shell that is already running (MSG_GAMEMODE), also one of a
  desktop-mode run and an app whose window exists: its window goes fullscreen; a later plain `apklayer run` switches it off again (not inside
  gamescope). `tests/run gamemode`.
- `apklayer gamemode` (no argument): the manager, for choosing an app with the controller (gamescope shows it fullscreen). Controller
  navigation (manager/src/padnav.cpp, on with `gamemode`, in gamescope, or APKLAYER_PADNAV=1): D-pad or left stick up/down move the highlight,
  A selects the app and then opens it, B goes back to the list, X (or Y) stops it. `tests/run padnav`.
- `apklayer gamemode --add-to-steam <package> [--name <title>] [--steam-dir <Steam root>]`: writes the shortcut into every user's
  `userdata/<id>/config/shortcuts.vdf` of the native, `~/.local/share/Steam` and Flatpak Steam installs (the file is backed up as
  `shortcuts.vdf.apklayer-<time>` first, an entry is only appended, never added twice, a file it cannot parse is left alone). Steam rewrites
  the file when it exits: run it in Desktop Mode with Steam closed. In the Flatpak the entry is `flatpak run --command=apklayer ...`.
- `apklayer gamemode --steam-shortcut <package>`: prints the fields of Steam's "Add a Non-Steam Game" (Desktop Mode: Library, Add a Game,
  Add a Non-Steam Game, Browse to the Target; then the shortcut's Properties):

```
Target:          /usr/bin/apklayer
Launch Options:  gamemode org.example.app
Exec:            /usr/bin/apklayer gamemode org.example.app      (for a .desktop file)
```

  In the Flatpak the Target is `flatpak` and the Launch Options `run --command=apklayer io.github.erfanoabdi.Apklayer gamemode <package>`.
  Rename the shortcut to the app's name. For the manager use the same fields with `gamemode` alone.

Install on an immutable SteamOS: docs/INSTALL.md, "SteamOS (Steam Deck)".

## Input

- Controller: Steam Input shows an app a virtual Xbox 360 pad (045e:028e) when the shortcut uses a gamepad layout (the default "Gamepad"
  template); `docs/GAMEPAD.md`'s Xbox 360 layout then gives buttons, sticks, triggers and D-pad, and rumble when the node takes force feedback.
  The raw Deck controller (28de:1205, Steam Controller 28de:1102/1142) is hidden from the apps while a virtual pad (045e:028e, 28de:11ff) is
  present and offered again when it goes (bridge/shell/gamepad.c; `tests/run gamepad` with uinput pads of both identities).
- Key mapping on the pad alone (no keyboard): `docs/KEYMAP.md` "Gamepad profiles" (templates, `auto on`, pad editor Back+Start); a mapping starts on in game mode.
- Back buttons, trackpads, gyro: not read raw. Bind them in the shortcut's Steam Input layout to pad buttons or keys (back buttons to
  A/B/X/Y or shoulder buttons, a trackpad to a stick, mouse or D-pad); the app then sees those as the virtual pad's.
- Touchscreen: `wl_touch` through gamescope, as on any compositor (`bridge/shell/touch.c`).
- The Deck's Flatpak needs `/dev/input`: `flatpak override --user --device=all io.github.erfanoabdi.Apklayer`.
