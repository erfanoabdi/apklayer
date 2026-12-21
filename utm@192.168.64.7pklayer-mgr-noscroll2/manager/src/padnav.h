// Controller navigation of the manager (Game Mode, no keyboard or mouse): the D-pad or left stick moves the highlighted app, A selects and then opens it,
// X stops it, B goes back to the list. Reads the Linux gamepads' evdev nodes (like bridge/shell/gamepad.c) on a thread of its own.
#pragma once
#include <functional>

namespace manager {

enum class PadKey { Up, Down, Select, Back, Stop };

// Starts the reader thread; `act` is called on the UI thread (slint::invoke_from_event_loop) for each press.
void startPadNav(std::function<void(PadKey)> act);

}  // namespace manager
