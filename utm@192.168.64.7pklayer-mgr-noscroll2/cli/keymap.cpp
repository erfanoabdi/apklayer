#include "keymap.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#include "util.h"

namespace apklayer {

namespace {

const char* const kUsage =
    "keymap <package> list | clear | unset <key> | set tap|hold <key> x y | set swipe <key> x1 y1 x2 y2 [ms] | set joystick <up> <down> <left> <right> cx cy radius\n"
    "       | set look mouse|pad-r cx cy radius [sens] | set stick pad-l|pad-r cx cy radius | set macro <key> x y ms [x y ms ...] | set pinch <key> cx cy r0 r1 [ms]\n"
    "       | set toggle <key> | set auto on|off | profile list|use <name>|new <name> | export <file|-> | import <file>\n"
    "       | template <name> [--force]   (a gamepad profile into the active profile)   or: keymap template list";

// a number in lo..hi (a position outside the area is a typo)
void number(const std::string& s, double lo, double hi) {
    char* end = nullptr;
    double v = strtod(s.c_str(), &end);
    if (s.empty() || *end || v < lo || v > hi) die("expected a number " + std::to_string(lo).substr(0, 4) + ".." + std::to_string(hi).substr(0, 5) + ": " + s);
}

// checks the arguments after `set <kind>`: how many, and which are positions, radii, sensitivities, milliseconds
void validate(const std::string& kind, const std::vector<std::string>& v) {
    size_t n = v.size();
    auto pos = [&](size_t i) { number(v[i], 0, 1); };
    auto rad = [&](size_t i) { number(v[i], 0, 0.5); };
    auto ms = [&](size_t i) { number(v[i], 0, 60000); };
    if ((kind == "tap" || kind == "hold") && n == 3) { pos(1); pos(2); }
    else if (kind == "swipe" && (n == 5 || n == 6)) { for (size_t i = 1; i < 5; i++) pos(i); if (n == 6) ms(5); }
    else if (kind == "joystick" && n == 7) { pos(4); pos(5); rad(6); }
    else if (kind == "look" && (n == 4 || n == 5) && (v[0] == "mouse" || v[0] == "pad-r")) { pos(1); pos(2); rad(3); if (n == 5) number(v[4], 0.01, 100); }
    else if (kind == "stick" && n == 4 && (v[0] == "pad-l" || v[0] == "pad-r")) { pos(1); pos(2); rad(3); }
    else if (kind == "macro" && n >= 4 && (n - 1) % 3 == 0 && (n - 1) / 3 <= 8) { for (size_t i = 1; i < n; i += 3) { pos(i); pos(i + 1); ms(i + 2); } }
    else if (kind == "pinch" && (n == 5 || n == 6)) { pos(1); pos(2); rad(3); rad(4); if (n == 6) ms(5); }
    else if (kind == "toggle" && n == 1) {}
    else if (kind == "auto" && n == 1 && (v[0] == "on" || v[0] == "off")) {}
    else die(std::string(kUsage));
}

}  // namespace

// A line is `tap|hold <key> x y`, `swipe <key> x1 y1 x2 y2 [ms]`, `joystick <up> <down> <left> <right> cx cy radius`, `look mouse|pad-r cx cy radius [sens]`,
// `stick pad-l|pad-r cx cy radius`, `macro <key> x y ms ...`, `pinch <key> cx cy r0 r1 [ms]` or `toggle <key>`; x, y are 0..1 of the app's area.
// set replaces the line of the same kind and key (a joystick, a toggle: the one there is). The active profile's file is the one read and written.
int keymapCommand(const std::vector<std::string>& a) {
    const std::string usage = std::string(kUsage);
    if (a.size() == 2 && a[0] == "template" && a[1] == "list") { for (const std::string& n : keymapTemplateNames()) printf("%s\n", n.c_str()); return 0; }
    if (a.size() >= 3 && a[0] == "template") return keymapCommand({a[1], "template", a[2], a.size() > 3 ? a[3] : ""});  // apklayer keymap template <package> <name>
    if (a.size() < 2) die(usage);
    if (a[0].find_first_of("/ @") != std::string::npos) die("not a package name: " + a[0]);
    std::string dir = join(getenvOr("XDG_CONFIG_HOME", join(homeDir(), ".config")), "apklayer/keymap");
    std::string profileFile = join(dir, a[0] + ".profile");
    std::string profile = trim(readFile(profileFile).value_or(""));
    if (profile == "default") profile.clear();
    auto confOf = [&](const std::string& name) { return join(dir, a[0] + (name.empty() ? "" : "@" + name) + ".conf"); };
    auto validName = [](const std::string& s) { return !s.empty() && s != "default" && s.size() < 40 && std::all_of(s.begin(), s.end(), [](char c) { return isalnum((unsigned char)c) || c == '_' || c == '-'; }); };
    if (a[1] == "profile") {
        makeDirs(dir);
        if (a.size() == 3 && a[2] == "list") {
            printf("default%s\n", profile.empty() ? " *" : "");
            std::string pre = a[0] + "@";
            std::vector<std::string> names;
            for (const std::string& f : listDir(dir)) if (f.compare(0, pre.size(), pre) == 0 && f.size() > pre.size() + 5 && f.substr(f.size() - 5) == ".conf") names.push_back(f.substr(pre.size(), f.size() - pre.size() - 5));
            std::sort(names.begin(), names.end());
            for (const std::string& n : names) printf("%s%s\n", n.c_str(), n == profile ? " *" : "");
            return 0;
        }
        if (a.size() == 4 && (a[2] == "use" || a[2] == "new") && (a[3] == "default" || validName(a[3]))) {
            std::string conf = confOf(a[3] == "default" ? "" : a[3]);
            if (a[2] == "new") { if (exists(conf)) die("profile exists: " + a[3]); writeFile(conf, ""); }
            else if (a[3] != "default" && !exists(conf)) die("no such profile: " + a[3]);
            return writeFile(profileFile, a[3] + "\n") ? 0 : (die("cannot write " + profileFile), 1);
        }
        die(usage);
    }
    std::string path = confOf(profile);
    if (a[1] == "template" && (a.size() == 3 || (a.size() == 4 && (a[3] == "--force" || a[3].empty())))) {
        const char* t = keymapTemplate(a[2]);
        if (!t) die("no such template: " + a[2] + " (apklayer keymap template list)");
        if (a.size() == 3 || a[3].empty()) { if (!trim(readFile(path).value_or("")).empty()) die("the profile has bindings already (--force replaces them, or `profile new <name>` first): " + path); }
        makeDirs(dirName(path));
        return writeFile(path, t) ? 0 : (die("cannot write " + path), 1);
    }
    std::vector<std::string> lines;
    for (const std::string& raw : split(readFile(path).value_or(""), '\n')) if (!trim(raw).empty()) lines.push_back(trim(raw));
    if (a[1] == "list" && a.size() == 2) { for (const std::string& l : lines) printf("%s\n", l.c_str()); return 0; }
    if (a[1] == "clear" && a.size() == 2) { std::remove(path.c_str()); return 0; }
    if (a[1] == "export" && a.size() == 3) {
        std::string text;
        for (const std::string& l : lines) text += l + "\n";
        if (a[2] == "-") { fputs(text.c_str(), stdout); return 0; }
        return writeFile(a[2], text) ? 0 : (die("cannot write " + a[2]), 1);
    }
    std::vector<std::string> out;
    if (a[1] == "import" && a.size() == 3) {  // a file of lines, each checked as `set` would
        auto in = readFile(a[2]);
        if (!in) die("cannot read " + a[2]);
        for (const std::string& raw : split(*in, '\n')) {
            std::string l = trim(raw);
            if (l.empty() || l[0] == '#') continue;
            std::vector<std::string> w;
            for (const std::string& t : split(l, ' ')) if (!t.empty()) w.push_back(t);
            if (w.size() < 2) die("not a keymap line: " + l);
            if (w[0] != "joystick") for (size_t i = 1; i < w.size(); i++) if (w[i].size() > 1 && w[i][0] == '-') die("not a keymap line: " + l);
            validate(w[0], std::vector<std::string>(w.begin() + 1, w.end()));
            out.push_back(l);
        }
    } else if (a[1] == "unset" && a.size() == 3) {
        for (const std::string& l : lines) if (split(l, ' ').size() < 2 || split(l, ' ')[1] != a[2]) out.push_back(l);
    } else if (a[1] == "set" && a.size() >= 4) {
        const std::string& kind = a[2];
        validate(kind, std::vector<std::string>(a.begin() + 3, a.end()));
        std::string line = kind;
        for (size_t i = 3; i < a.size(); i++) line += " " + a[i];
        for (const std::string& l : lines) {
            auto w = split(l, ' ');
            bool same = w[0] == kind && (kind == "joystick" || kind == "toggle" || kind == "auto" || (w.size() > 1 && w[1] == a[3]));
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
