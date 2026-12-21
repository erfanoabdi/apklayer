// `apklayer gamemode --add-to-steam <package>`: adds the app as a non-Steam game to Steam's binary shortcuts.vdf (what "Add a Non-Steam Game" writes).
// The file is a tree of typed keys: 0 = map, 1 = string, 2 = int32, 8 = end of map. It is backed up first and only appended to (an entry with the
// same Exe and LaunchOptions is not added twice); anything it does not understand is left alone and reported.
#include <climits>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <regex>
#include <unistd.h>

#include "flatpak.h"
#include "gamemode.h"
#include "util.h"

namespace apklayer {

static uint32_t crc32(const std::string& s) {
    uint32_t c = 0xffffffffu;
    for (unsigned char ch : s) {
        c ^= ch;
        for (int i = 0; i < 8; i++) c = c >> 1 ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void putStr(std::string& o, char type, const std::string& key, const std::string& value) { o += type; o += key; o += '\0'; o += value; o += '\0'; }
static void putInt(std::string& o, const std::string& key, uint32_t v) { o += '\2'; o += key; o += '\0'; o.append(reinterpret_cast<const char*>(&v), 4); }  // little endian hosts

// One shortcut as Steam writes it, under the index key.
std::string steamEntry(int index, const std::string& name, const std::string& exe, const std::string& options) {
    std::string quoted = "\"" + exe + "\"", e;
    e += '\0'; e += std::to_string(index); e += '\0';
    putInt(e, "appid", crc32(quoted + name) | 0x80000000u);
    putStr(e, '\1', "AppName", name);
    putStr(e, '\1', "Exe", quoted);
    putStr(e, '\1', "StartDir", "\"" + homeDir() + "\"");
    putStr(e, '\1', "icon", "");
    putStr(e, '\1', "ShortcutPath", "");
    putStr(e, '\1', "LaunchOptions", options);
    putInt(e, "IsHidden", 0);
    putInt(e, "AllowDesktopConfig", 1);
    putInt(e, "AllowOverlay", 1);
    putInt(e, "OpenVR", 0);
    putInt(e, "Devkit", 0);
    putStr(e, '\1', "DevkitGameID", "");
    putInt(e, "DevkitOverrideAppID", 0);
    putInt(e, "LastPlayTime", 0);
    putStr(e, '\1', "FlatpakAppID", "");
    e += '\0'; e += "tags"; e += '\0'; e += '\x08';
    e += '\x08';
    return e;
}

// The top level of the file: {shortcuts: {<index>: {...}}}. Fills the next free index, whether an entry has this Exe and LaunchOptions, and where
// the shortcuts map ends (the byte of its 8). False: not a file this parser knows.
static bool scan(const std::string& d, int& next, bool& dup, size_t& endAt, const std::string& exe, const std::string& options) {
    static const std::string head("\0shortcuts\0", 11);
    if (d.size() < head.size() + 2 || d.compare(0, head.size(), head) != 0 || d.compare(d.size() - 2, 2, "\x08\x08") != 0) return false;
    size_t i = head.size();
    next = 0; dup = false;
    auto cstr = [&](std::string& out) { size_t z = d.find('\0', i); if (z == std::string::npos) return false; out = d.substr(i, z - i); i = z + 1; return true; };
    while (i < d.size() && d[i] == '\0') {  // an entry: 0 <index> 0 {fields} 8
        i++;
        std::string index, key, value, entryExe, entryOptions;
        if (!cstr(index) || index.empty() || index.find_first_not_of("0123456789") != std::string::npos) return false;
        next = std::max(next, atoi(index.c_str()) + 1);
        for (;;) {
            if (i >= d.size()) return false;
            char type = d[i++];
            if (type == '\x08') break;
            if (!cstr(key)) return false;
            if (type == '\1') {
                if (!cstr(value)) return false;
                if (key == "Exe") entryExe = value;
                if (key == "LaunchOptions") entryOptions = value;
            } else if (type == '\2') {
                i += 4;
            } else if (type == '\0') {  // a nested map (tags): its entries are strings, up to its 8
                while (i < d.size() && d[i] != '\x08') { if (d[i] != '\1' || ++i >= d.size() || !cstr(key) || !cstr(value)) return false; }
                i++;
            } else {
                return false;
            }
        }
        if (entryExe == "\"" + exe + "\"" && entryOptions == options) dup = true;
    }
    if (i + 2 != d.size() || d[i] != '\x08') return false;  // the end of shortcuts, then of the root
    endAt = i;
    return true;
}

// The config directories of the Steam installs on this host (native, Flatpak), every user: <steam>/userdata/<id>/config.
static std::vector<std::string> steamConfigs(const std::string& override_) {
    std::vector<std::string> roots, out;
    if (!override_.empty()) roots = {override_};
    else {
        std::string data = hostXdg("XDG_DATA_HOME", ".local/share");
        roots = {join(homeDir(), ".steam/steam"), join(data, "Steam"), join(homeDir(), ".var/app/com.valvesoftware.Steam/.local/share/Steam")};
    }
    for (const std::string& r : roots)
        for (const std::string& u : listDir(join(r, "userdata")))
            if (u != "0" && u.find_first_not_of("0123456789") == std::string::npos) out.push_back(join(join(join(r, "userdata"), u), "config"));
    return out;
}

static bool steamRuns() {
    for (const std::string& p : listDir("/proc"))
        if (p.find_first_not_of("0123456789") == std::string::npos && readFile("/proc/" + p + "/comm").value_or("") == "steam\n") return true;
    return false;
}

int addToSteam(const std::string& package, const std::string& name, const std::string& steamDir) {
    if (!std::regex_match(package, std::regex("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z0-9_]+)+"))) { fprintf(stderr, "not a package name: %s\n", package.c_str()); return 2; }
    std::string exe, options;
    steamShortcutFields(package, exe, options);
    std::vector<std::string> configs = steamConfigs(steamDir);
    if (configs.empty()) { fprintf(stderr, "apklayer: no Steam user found (userdata/<id>/config): start Steam once and sign in, or name its directory with --steam-dir\n"); return 1; }
    if (steamDir.empty() && steamRuns()) fprintf(stderr, "apklayer: Steam is running and rewrites shortcuts.vdf when it exits: close it first (in Game Mode: Power, Switch to Desktop), or the shortcut may be lost\n");
    int rc = 0;
    for (const std::string& dir : configs) {
        std::string file = join(dir, "shortcuts.vdf"), data = readFile(file).value_or("");
        if (data.empty()) data = std::string("\0shortcuts\0\x08\x08", 13);  // none yet: an empty map
        int next; bool dup; size_t endAt;
        if (!scan(data, next, dup, endAt, exe, options)) { fprintf(stderr, "apklayer: %s is not a shortcuts file this version understands: not changed\n", file.c_str()); rc = 1; continue; }
        if (dup) { printf("already in %s\n", file.c_str()); continue; }
        if (exists(file)) {
            std::string backup = file + ".apklayer-" + std::to_string(time(nullptr));
            if (!writeFile(backup, data)) { fprintf(stderr, "apklayer: cannot write %s\n", backup.c_str()); rc = 1; continue; }
            printf("backup %s\n", backup.c_str());
        }
        makeDirs(dir);
        data.insert(endAt, steamEntry(next, name.empty() ? package : name, exe, options));
        if (!updateFile(file, data)) { fprintf(stderr, "apklayer: cannot write %s\n", file.c_str()); rc = 1; continue; }
        printf("added %s to %s (entry %d)\n", package.c_str(), file.c_str(), next);
    }
    return rc;
}

}  // namespace apklayer
