// A Halium device (Ubuntu Touch, docs/HALIUM.md): what apklayer detects and sets up by itself there. The device's HALs as hardware providers
// (graphics, camera, vibrator) are the automatic choice of cli/providers.cpp (cli/device_hals.cpp), audio's PulseAudio backend too.
#pragma once

#include "layout.h"

namespace apklayer {

// What marks a Halium device: its Android's system and vendor trees and a binder of the device's own, binderfs or (a kernel without it) /dev/binder.
inline bool haliumLayout(bool androidSystem, bool binderfs, bool devBinder, bool vendorLib) { return androidSystem && (binderfs || devBinder) && vendorLib; }
// The machine runs its own Android (an LXC container or droid-hal: /android/system, /vendor) with binderfs or /dev/binder.
bool isHalium();
// Halium devices called their default instance "ut" until 0.5.26: that data stays in apklayer/ut and is "default" now, "ut" an alias of it.
bool hasUtData(const std::string& dataHome);
// An instance's data folder: apklayer/<id>; "default" is apklayer/0, on such a phone apklayer/ut.
std::string instanceRoot(const std::string& dataHome, const std::string& id);
// Environment a Halium session needs that its login does not set: PULSE_SERVER (the session's socket) for the PulseAudio backend.
void haliumEnvDefaults(Env& env, const Layout& layout);
// A launch from Lomiri's drawer (lomiri-app-launch: APP_ID, its unit): a window shell of its own, started in that unit before the launch leaves it, so
// Lomiri gives its Wayland client (the app's window) to the app (card, name, icon) and drops it when the launch ends. Sets APKLAYER_APP_SHELL (its socket).
// Not for a package already running in the instance: its launch is handed to the running app.
void startLomiriAppShell(const Layout& layout, const std::string& instanceId, const std::string& package);
// Resumes that shell whenever it is stopped, for as long as this process lives: its parent's to call once this process left the launch's unit.
void keepLomiriAppShellRunning();

}  // namespace apklayer
