# Car mode

A car-mode for a head unit, a car PC or a phone in a car (not Android Auto's protocol). One instance setting turns it on; the hub and the shell do the rest.

```
apklayer car on|off|status
apklayer run --car <package>          car on, then run
apklayer car driving on|off           the car is moving
apklayer car density 100..200         car-mode density in percent (default 125)
apklayer car night on|off|auto        night mode; auto = by the local time now (run it again at dusk and dawn)
apklayer car launcher [car|maps|music|messaging]   package, label, categories of the apps a car launcher shows
```
They are the instance settings `car`, `driving`, `car-density` (`apklayer settings`), applied live.

## What the apps see
- `Configuration.uiMode & UI_MODE_TYPE_MASK == UI_MODE_TYPE_CAR`, `UiModeManager.getCurrentModeType() == UI_MODE_TYPE_CAR` (HostConfiguration), resources with the `car` qualifier; CONFIGURATION_CHANGED.
- Broadcasts `UiModeManager.ACTION_ENTER_CAR_MODE` / `ACTION_EXIT_CAR_MODE`.
- Density raised by `car-density` percent (AppHost.hostResize), also live.
- The window style is mobile (maximized, no title bar) with the navigation bar (home, back, recents), whatever `window-mode` and `navbar` say.
- Driving state, without `android.car`: the system properties `sys.apklayer.driving` (1 only in car mode while driving) and `sys.apklayer.car`, read live with SystemProperties.get, and the broadcast `apklayer.intent.action.DRIVING_STATE_CHANGED` (extra boolean `driving`).

## Driving restriction
While car mode and driving are both on, the hub (HubActivities) refuses an activity that another app or process starts unless its manifest has `<meta-data android:name="distractionOptimized" android:value="true"/>` (Android Automotive's); the person sees "Not available while driving". The system's own starts pass.

## Car launcher
`carCategories` in the app's `info.properties` (AppMetadata, written at install; `apklayer reconvert` for older installs): a MAIN activity with CATEGORY_CAR_LAUNCHER, APP_MAPS, APP_MUSIC or APP_MESSAGING, or the app category maps/audio.

## Keys
The shell maps the media keys (play/pause, stop, next, previous), volume and mute, and the voice-assistant key (XF86Assistant / XF86VoiceCommand, where libxkbcommon has them) to Android's keycodes (bridge/shell/keyboard.c).

## Not done
A car bar of its own (voice, drawer, night buttons; the navigation bar is the bar), a graphical launcher (the listing is text), rotary knobs (evdev dial to DPAD), speed from gpsd/GeoClue (`driving` is set by hand), the restriction on keyboard input and video, activities started inside the app's own process (no hub involved), and a first launch by `apklayer run` of a non-optimized app while driving.
