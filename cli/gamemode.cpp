// `apklayer gamemode`: SteamOS Game Mode (gamescope, one fullscreen window, controller only). `gamemode <package>` is `run` with the
// window forced fullscreen (the shell reads APKLAYER_GAMEMODE, bridge/shell/window.c); `gamemode --steam-shortcut <package>` prints the
// fields of Steam's "Add a Non-Steam Game"; without arguments it opens the manager (gamescope makes it fullscreen: pick an app by controller).
#include "gamemode.h"

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <unistd.h>

#include "flatpak.h"

namespace apklayer {

// The installed prefix's bin/apklayer when this is the runtime copy <prefix>/lib/apklayer/cli/apklayer, else the binary itself.
static std::string selfPath() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return "apklayer";
    std::string p(buf, n);
    const std::string tail = "/lib/apklayer/cli/apklayer";
    size_t at = p.rfind(tail);
    if (at != std::string::npos && at + tail.size() == p.size()) {
        std::string bin = p.substr(0, at) + "/bin/apklayer";
        if (access(bin.c_str(), X_OK) == 0) return bin;
    }
    return p;
}

// Prints the Target and Launch Options of Steam's shortcut, and the .desktop Exec line, for `apklayer gamemode <package>`.
int steamShortcut(const std::string& package) {
    if (!std::regex_match(package, std::regex("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z0-9_]+)+"))) { fprintf(stderr, "not a package name: %s\n", package.c_str()); return 2; }
    std::string cli = hostCli(selfPath()), target = cli, options;
    size_t sp = cli.find(' ');
    if (sp != std::string::npos) target = cli.substr(0, sp), options = cli.substr(sp + 1) + " ";
    options += "gamemode " + package;
    printf("Target:\t%s\nLaunch Options:\t%s\nExec:\t%s gamemode %s\n", target.c_str(), options.c_str(), cli.c_str(), package.c_str());
    return 0;
}

// The manager is the Flatpak's command, `apklayer-manager` beside the CLI otherwise.
int gamemodeManager() {
    setenv("APKLAYER_GAMEMODE", "1", 1);
    std::string mgr = "apklayer-manager";
    if (!inFlatpak()) {
        std::string self = selfPath();
        std::string beside = self.substr(0, self.rfind('/') + 1) + mgr;
        if (access(beside.c_str(), X_OK) == 0) mgr = beside;
    }
    execlp(mgr.c_str(), mgr.c_str(), (char*)nullptr);
    perror("apklayer-manager");
    return 1;
}

}  // namespace apklayer
