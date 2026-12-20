#include "keymap.h"

#include <cstdio>
#include <cstdlib>

#include "util.h"

namespace apklayer {

// A line is `tap|hold <key> x y`, `swipe <key> x1 y1 x2 y2`, `joystick <up> <down> <left> <right> cx cy radius` or `toggle <key>`;
// x, y are 0..1 of the app's area. set replaces the line of the same kind and key (a joystick, a toggle: the one there is).
int keymapCommand(const std::vector<std::string>& a) {
    const std::string usage = "keymap <package> list | clear | unset <key> | set tap|hold <key> x y | set swipe <key> x1 y1 x2 y2 | set joystick <up> <down> <left> <right> cx cy radius | set toggle <key>";
    if (a.size() < 2) die(usage);
    if (a[0].find_first_of("/ ") != std::string::npos) die("not a package name: " + a[0]);
    std::string path = join(getenvOr("XDG_CONFIG_HOME", join(homeDir(), ".config")), "apklayer/keymap/" + a[0] + ".conf");
    std::vector<std::string> lines;
    for (const std::string& raw : split(readFile(path).value_or(""), '\n')) if (!trim(raw).empty()) lines.push_back(trim(raw));
    if (a[1] == "list" && a.size() == 2) { for (const std::string& l : lines) printf("%s\n", l.c_str()); return 0; }
    if (a[1] == "clear" && a.size() == 2) { std::remove(path.c_str()); return 0; }
    std::vector<std::string> out;
    if (a[1] == "unset" && a.size() == 3) {
        for (const std::string& l : lines) if (split(l, ' ').size() < 2 || split(l, ' ')[1] != a[2]) out.push_back(l);
    } else if (a[1] == "set" && a.size() >= 4) {
        const std::string& kind = a[2];
        size_t need = kind == "tap" || kind == "hold" ? 3 : kind == "swipe" ? 5 : kind == "joystick" ? 7 : kind == "toggle" ? 1 : 0;
        if (!need || a.size() - 3 != need) die(usage);
        size_t first = kind == "toggle" ? a.size() : kind == "joystick" ? 7 : 4;  // the numbers follow the key names
        for (size_t i = first; i < a.size(); i++) {  // a position outside the area is a typo
            char* end = nullptr;
            double v = strtod(a[i].c_str(), &end);
            if (*end || v < 0 || v > 1) die("0..1 expected: " + a[i]);
        }
        std::string line = kind;
        for (size_t i = 3; i < a.size(); i++) line += " " + a[i];
        for (const std::string& l : lines) {
            auto w = split(l, ' ');
            bool same = w[0] == kind && (kind == "joystick" || kind == "toggle" || (w.size() > 1 && w[1] == a[3]));
            if (!same) out.push_back(l);
        }
        out.push_back(line);
    } else die(usage);
    std::string text;
    for (const std::string& l : out) text += l + "\n";
    makeDirs(dirName(path));
    if (!writeFile(path, text)) die("cannot write " + path);
    return 0;
}

}  // namespace apklayer
