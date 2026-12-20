# Steam Deck / SteamOS Game Mode (untested on real hardware)

Game Mode runs gamescope: one fullscreen Wayland (Xwayland) window at a time, a controller and the touchscreen, no desktop. Checked here
only: `tests/run gamemode` (the fullscreen request and the shortcut output on a normal Wayland desktop). Not checked: a Steam Deck, SteamOS,
gamescope itself (it does not start on the test VM: its Vulkan compute pipelines fail on llvmpipe).

## Commands

- `apklayer gamemode <package>`: `apklayer run` with the window asked for fullscreen (`xdg_toplevel.set_fullscreen`), so no title bar and no
  navigation bar, whatever `window-mode` says. The shell also does this when `GAMESCOPE_WAYLAND_DISPLAY` is set (gamescope sets it), so a plain
  `apklayer run` started inside gamescope is fullscreen too. The setting is read when the window shell starts: stop the instance
  (`apklayer stop`) if a desktop-mode shell is still running.
- `apklayer gamemode` (no argument): the manager, for choosing an app with the controller (gamescope shows it fullscreen). Its pointer
  and keyboard navigation work with the touchscreen; there is no controller focus navigation in it yet.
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
  Not tested on a Deck. Not covered: gyro (no `Sensor` from Steam Input), the two touchpads (as mouse they reach the app as a pointer only),
  the four back buttons and the quick-access buttons (only what the Steam Input layout maps to pad buttons or keys). If the raw Deck
  controller (28de) is also visible as an event node a game can see two pads; set the layout to "Gamepad" so Steam hides it.
- Touchscreen: `wl_touch` through gamescope, as on any compositor (`bridge/shell/touch.c`).
- The Deck's Flatpak needs `/dev/input`: `flatpak override --user --device=all io.github.erfanoabdi.Apklayer`.
