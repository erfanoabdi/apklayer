// `apklayer keymap <package> list|clear|set <tap|hold|swipe|joystick|toggle> ...|unset <key>`: the key mapping of a touch-only game
// (~/.config/apklayer/keymap/<package>.conf, read by the shell: bridge/shell/keymap.c, docs/KEYMAP.md).
#pragma once

#include <string>
#include <vector>

namespace apklayer {
int keymapCommand(const std::vector<std::string>& args);
const char* keymapTemplate(const std::string& name);  // the lines of a profile template, nullptr for an unknown name
std::vector<std::string> keymapTemplateNames();
}
