// Always-on instances: `apklayer instance autostart <id> [on|off]` (a systemd user unit that starts the stack and hub at login and keeps them up).
#pragma once

#include "layout.h"

namespace apklayer {

// the instance's marker file exists: its hub never exits when idle (HubDirectory.alwaysOn reads the same file)
bool autostartOn(const Instance& instance);
// always on with no hub up (after `apklayer stop`): start its unit again; true when the unit's hub is coming
bool startAutostartUnit(const Instance& instance);
void stopAutostartUnit(const Instance& instance);  // `apklayer stop`: the unit too, and wait for it
// <id> [on [--no-start]|off]: no state prints on|off; on writes the marker and the unit and enables it (--no-start: not now, only at login),
// off removes the marker and disables the unit
int autostartCommand(const Layout& layout, const std::vector<std::string>& args);
int idleStopCommand(const Layout& layout, const std::vector<std::string>& args);
// the unit written again when the CLI it names is gone (another install replaced this one)
void refreshAutostart(const Layout& layout);

// A Halium phone's instance under its old name "ut" (hasUtData): an always-on unit moves to "default", and a stack still running as "ut" is
// stopped, or "default" would start a second one on the same data
void retireUtInstance(const Layout& layout);

}  // namespace apklayer
