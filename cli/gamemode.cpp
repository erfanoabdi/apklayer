// `apklayer gamemode`: SteamOS Game Mode (gamescope, one fullscreen window, controller only). `gamemode <package>` is `run` with the
// window forced fullscreen (the shell reads APKLAYER_GAMEMODE, bridge/shell/window.c); `gamemode --steam-shortcut <package>` prints the
// fields of Steam's "Add a Non-Steam Game"; without arguments it opens the manager (gamescope makes it fullscreen: pick an app by controller).
#include "gamemode.h"

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <sys/socket.h>
#include <sys/un.h>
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

// Steam's Target and Launch Options for `apklayer gamemode <package>` (the Flatpak's: `flatpak` and `run --command=apklayer <id> gamemode <package>`).
void steamShortcutFields(const std::string& package, std::string& target, std::string& options) {
    std::string cli = hostCli(selfPath());
    target = cli;
    options.clear();
    size_t sp = cli.find(' ');
    if (sp != std::string::npos) target = cli.substr(0, sp), options = cli.substr(sp + 1) + " ";
    options += "gamemode " + package;
}

// Prints the Target and Launch Options of Steam's shortcut, and the .desktop Exec line, for `apklayer gamemode <package>`.
int steamShortcut(const std::string& package) {
    if (!std::regex_match(package, std::regex("[A-Za-z][A-Za-z0-9_]*(\\.[A-Za-z0-9_]+)+"))) { fprintf(stderr, "not a package name: %s\n", package.c_str()); return 2; }
    std::string target, options;
    steamShortcutFields(package, target, options);
    printf("Target:\t%s\nLaunch Options:\t%s\nExec:\t%s %s\n", target.c_str(), options.c_str(), target.c_str(), options.c_str());
    return 0;
}

// Tells the shell (also one that started before this launch) whether windows are fullscreen from now on: `gamemode` on, a plain `run` off.
static void shellMessage(const std::string& path, uint32_t type, uint32_t value) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", path.c_str());
    uint32_t msg[3] = {type, 4, value};
    if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) (void)!write(fd, msg, sizeof msg);
    if (fd >= 0) close(fd);
}

void shellGameMode(const std::string& path, bool on) { shellMessage(path, 22 /* MSG_GAMEMODE, bridge/shell/shell.h */, on); }
void shellPrepare(const std::string& path, uint32_t what) { shellMessage(path, 23 /* MSG_PREPARE, bridge/shell/shell.h */, what); }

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
