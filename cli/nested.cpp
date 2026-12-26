#include "nested.h"

#include "stack.h"

#include <algorithm>
#include <fstream>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace apklayer {

namespace {
std::string waylandSocket(const Layout& l) {
    std::string name = getenvOr("WAYLAND_DISPLAY", "");
    if (name.empty()) name = "wayland-0";
    return name[0] == '/' ? name : join(l.runtimeHome, name);
}

// The kernel's table first, without a connection: Lomiri takes new ones in turn, about 0.6 s each, and the window shell's waited behind every
// process's probe (haydn, 2026-12-22). Not listed (another network namespace: a Flatpak), a connection still tells.
bool listed(const std::string& path) {
    std::ifstream table("/proc/net/unix");
    for (std::string line; std::getline(table, line);) {
        std::istringstream fields(line);
        std::string num, refs, protocol, flags, type, state, inode, name;
        if (fields >> num >> refs >> protocol >> flags >> type >> state >> inode >> name && name == path && (strtoul(flags.c_str(), nullptr, 16) & 0x10000)) return true;  // __SO_ACCEPTCON
    }
    return false;
}

bool listening(const std::string& path) {
    if (listed(path)) return true;
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return false;
    path.copy(a.sun_path, sizeof a.sun_path - 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    bool ok = connect(fd, (sockaddr*)&a, sizeof a) == 0;
    close(fd);
    return ok;
}

std::string nestedDir(const Layout& l) { return join(l.runtimeHome, "apklayer-nested"); }
std::string nestedSocket(const Layout& l) { return join(nestedDir(l), "wayland-0"); }  // 12to11 takes libwayland's first free name
int xftDpi();
std::string requested() { return getenvOr("APKLAYER_BACKEND", "auto"); }

// 12to11 makes each Wayland window a real X window under the desktop's window manager (packaged only in the AUR: found on PATH). "": not installed.
std::string findCompositor(const Layout& l) {
    std::string own = l.cliBinary().substr(0, l.cliBinary().rfind('/'));
    std::stringstream path(own + ":" + getenvOr("PATH", "/usr/local/bin:/usr/bin"));  // beside the CLI first: a desktop launcher has the session's PATH only
    for (std::string dir; std::getline(path, dir, ':');)
        if (!dir.empty() && isExecutable(join(dir, "12to11"))) return join(dir, "12to11");
    return "";
}

// Starts it and waits until a client can connect (bounded, 10 s; less when it exits).
bool launch(const Layout& l, const std::string& binary) {
    std::string sock = nestedSocket(l);
    unlink(sock.c_str());
    Spawn s;
    s.argv = {binary};
    s.env = currentEnv();
    s.env["XDG_RUNTIME_DIR"] = nestedDir(l);  // the compositor makes its socket there
    s.env["APKLAYER_INSTANCE"] = "nested";    // terminate() only ends processes marked as apklayer's
    // 12to11 runs `dbus-update-activation-environment --systemd GDK_BACKEND=x11 ...` at start: keep it off the desktop's session bus
    s.env["DBUS_SESSION_BUS_ADDRESS"] = "disabled:";
    // patches/12to11: window and task bar icons come from the app's desktop entry, apklayer-<package>.desktop
    s.env["DESKTOP_FILE_PREFIX"] = "apklayer-";
    for (const char* k : {"WAYLAND_DISPLAY", "LD_PRELOAD"}) s.env.erase(k);
    s.logFile = join(nestedDir(l), "compositor.log");
    s.newSession = true;
    fprintf(stderr, "apklayer: no Wayland compositor: nested %s on X11 DISPLAY %s\n", binary.c_str(), getenvOr("DISPLAY", "unset").c_str());
    int pid = spawn(s);  // not waited for: it is init's when this command ends
    writeFile(join(nestedDir(l), "pid"), std::to_string(pid) + "\n");
    // 12to11 serves clients only after it made all its globals: the socket is enough
    for (int i = 0; i < 200; i++) {
        if (waitpid(pid, nullptr, WNOHANG) == pid) return false;
        if (listening(sock)) return true;
        usleep(50000);
    }
    return listening(sock);
}

// The desktop's DPI as KDE on X11 publishes it in xsettingsd.conf, 0 when unknown: 144 at 150 %. "Xft/DPI <dpi * 1024>", or (Plasma 5.27) only
// "Gdk/UnscaledDPI <dpi * 1024 per window scale>" beside "Gdk/WindowScalingFactor <n>".
int xftDpi() {
    std::stringstream conf(readFile(join(getenvOr("HOME", ""), ".config/xsettingsd/xsettingsd.conf")).value_or(""));
    int dpi = 0, unscaled = 0, scale = 1;
    for (std::string line; std::getline(conf, line);) {
        if (line.rfind("Xft/DPI ", 0) == 0) dpi = atoi(line.c_str() + 8);
        else if (line.rfind("Gdk/UnscaledDPI ", 0) == 0) unscaled = atoi(line.c_str() + 16);
        else if (line.rfind("Gdk/WindowScalingFactor ", 0) == 0) scale = atoi(line.c_str() + 24);
    }
    return (dpi ? dpi : unscaled * scale) / 1024;
}

bool startNested(const Layout& l) {
    if (listening(nestedSocket(l))) return true;
    std::string binary = findCompositor(l);
    if (binary.empty()) return false;  // displayError says it, where a window is wanted
    makeDirs(nestedDir(l));
    chmod(nestedDir(l).c_str(), 0700);
    if (launch(l, binary)) return true;
    fprintf(stderr, "apklayer: the nested compositor did not start; log: %s\n", join(nestedDir(l), "compositor.log").c_str());
    return false;
}
}  // namespace

std::string displayBackend(const Layout& l) {
    static std::string chosen;
    if (!chosen.empty()) return chosen;
    std::string want = requested();
    bool wayland = want != "nested" && listening(waylandSocket(l));
    bool x = !getenvOr("DISPLAY", "").empty();
    // "x11" is the nested route until the shell has an X11 windowing backend of its own (docs/X11.md)
    if (wayland || want == "wayland" || !x) return chosen = listening(waylandSocket(l)) ? "wayland" : "none";
    if (!startNested(l)) return chosen = "none";
    setenv("WAYLAND_DISPLAY", nestedSocket(l).c_str(), 1);
    if (int dpi = xftDpi()) setenv("APKLAYER_XFT_DPI", std::to_string(dpi).c_str(), 0);
    return chosen = "nested";
}

std::string displayError(const Layout& l) {
    if (getenv("GAMESCOPE_WAYLAND_DISPLAY") || requested() == "wayland" || getenvOr("DISPLAY", "").empty() || displayBackend(l) != "none" || !findCompositor(l).empty()) return "";
    return "windows on X11 need 12to11: install it from the AUR, or build it with apklayer's patches/12to11 (docs/X11.md)";
}

int nestedPid(const Layout& l) {
    auto pid = readFile(join(nestedDir(l), "pid"));
    return pid ? atoi(pid->c_str()) : 0;
}

std::string displayBackendInfo(const Layout& l) {
    std::string b = displayBackend(l);
    std::string sock = b == "nested" ? nestedSocket(l) : waylandSocket(l);
    if (std::string error = displayError(l); !error.empty()) return b + " (" + error + "), APKLAYER_BACKEND=" + requested();
    return b + (b == "none" ? " (no compositor socket, no DISPLAY)" : " (" + sock + ")") + (b == "nested" ? ", on X11 DISPLAY " + getenvOr("DISPLAY", "") : "") +
           ", APKLAYER_BACKEND=" + requested();
}

}  // namespace apklayer
