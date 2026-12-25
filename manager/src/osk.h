// The on-screen keyboard of Lomiri (Ubuntu Touch) and Lipstick (Sailfish OS): Slint asks for one through text-input-v3 only, which those have
// not. A focused field shows Maliit's (as bridge/shell/maliit.c does for the apps) and takes what it types as key presses.
#pragma once
#include <slint.h>

#include <functional>

namespace manager::osk {
// a text field took or lost the focus; dismissed: the user put the keyboard away, the field should let go of the focus (or a tap on it shows nothing)
void focus(slint::Window& window, bool focused, std::function<void()> dismissed);
}
