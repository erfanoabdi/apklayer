#include "nested.h"

#include "stack.h"

#include <algorithm>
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

bool listening(const std::string& path) {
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
// 12to11 takes libwayland's first free name, weston is told "wl": whichever answers says which one runs
std::string x11Socket(const Layout& l) { return join(nestedDir(l), "wayland-0"); }
std::string westonSocket(const Layout& l) { return join(nestedDir(l), "wl"); }
std::string nestedSocket(const Layout& l) { return listening(x11Socket(l)) ? x11Socket(l) : westonSocket(l); }
int xftDpi();
int windowScale();
std::string requested() { return getenvOr("APKLAYER_BACKEND", "auto"); }

// In order of preference: 12to11 makes each Wayland window a real X window under the desktop's window manager (packaged only in the AUR: found on
// PATH); weston puts them all inside one X window. APKLAYER_NESTED=12to11|weston picks one (docs/X11.md).
std::vector<std::vector<std::string>> compositorCommands(const std::string& own) {
    std::vector<std::vector<std::string>> found;
    std::string want = getenvOr("APKLAYER_NESTED", "");
    // APKLAYER_NESTED_RENDERER=gl|pixman: pixman has no dmabuf, the shell copies frames through wl_shm (bridge/shell/dmabuf_shm.c): for an X server without DRI3
    std::string renderer = getenvOr("APKLAYER_NESTED_RENDERER", "");
    for (std::string name : {"12to11", "weston"}) {
        if (!want.empty() && want != name) continue;
        std::stringstream path(own + ":" + getenvOr("PATH", "/usr/local/bin:/usr/bin"));  // beside the CLI first: a desktop launcher has the session's PATH only
        for (std::string dir; std::getline(path, dir, ':');) {
            if (dir.empty() || !isExecutable(join(dir, name))) continue;
            std::vector<std::string> argv = {join(dir, name)};
            if (name == "weston") {
                // the output follows the desktop's whole window scale (Xft DPI, 192 = 200 %), else the app is drawn at 100 % in a small box; the X window is
                // physical pixels, so the logical size stays 1280x800 at 100 % and 1100x720 above (fits a 3072x1920 screen at 200 %)
                int scale = windowScale();
                argv.insert(argv.end(), {"--backend=x11", "--socket=wl", "--width=" + std::to_string((scale > 1 ? 1100 : 1280) * scale),
                                         "--height=" + std::to_string((scale > 1 ? 720 : 800) * scale), "--scale=" + std::to_string(scale), "--idle-time=0", "--no-config"});
                if (renderer == "gl" || renderer == "pixman") argv.push_back("--renderer=" + renderer);
            }
            found.push_back(argv);
            break;
        }
    }
    return found;
}

// Starts one compositor and waits until a client can connect (bounded, 10 s; less when it exits).
bool launch(const Layout& l, const std::vector<std::string>& argv) {
    bool weston = baseName(argv[0]) == "weston";
    std::string sock = weston ? westonSocket(l) : x11Socket(l);
    unlink(sock.c_str());
    Spawn s;
    s.argv = argv;
    s.env = currentEnv();
    s.env["XDG_RUNTIME_DIR"] = nestedDir(l);  // the compositor makes its socket there
    s.env["APKLAYER_INSTANCE"] = "nested";    // terminate() only ends processes marked as apklayer's
    // 12to11 runs `dbus-update-activation-environment --systemd GDK_BACKEND=x11 ...` at start: keep it off the desktop's session bus
    if (!weston) s.env["DBUS_SESSION_BUS_ADDRESS"] = "disabled:";
    // patches/12to11: window and task bar icons come from the app's desktop entry, apklayer-<package>.desktop
    if (!weston) s.env["DESKTOP_FILE_PREFIX"] = "apklayer-";
    for (const char* k : {"WAYLAND_DISPLAY", "LD_PRELOAD"}) s.env.erase(k);
    s.logFile = join(nestedDir(l), "compositor.log");
    s.newSession = true;
    fprintf(stderr, "apklayer: no Wayland compositor: nested %s on X11 DISPLAY %s\n", argv[0].c_str(), getenvOr("DISPLAY", "unset").c_str());
    int pid = spawn(s);  // not waited for: it is init's when this command ends
    writeFile(join(nestedDir(l), "pid"), std::to_string(pid) + "\n");
    // 12to11 serves clients only after it made all its globals: the socket is enough. weston's socket exists before the shell module registered
    // xdg_wm_base: a shell connecting then fails "missing Wayland globals" (seen on a fast GL start, 2026-12-21)
    for (int i = 0; i < 200; i++) {
        if (waitpid(pid, nullptr, WNOHANG) == pid) return false;
        if (listening(sock)) {
            auto log = weston ? readFile(s.logFile) : std::nullopt;
            if (!weston || (log && log->find("weston-desktop-shell'") != std::string::npos)) return true;
        }
        usleep(50000);
    }
    return listening(sock);
}

// The desktop's DPI as KDE on X11 publishes it (xsettingsd.conf "Xft/DPI <dpi * 1024>"), 0 when unknown: 144 at 150 %.
int xftDpi() {
    std::stringstream conf(readFile(join(getenvOr("HOME", ""), ".config/xsettingsd/xsettingsd.conf")).value_or(""));
    for (std::string line; std::getline(conf, line);)
        if (line.rfind("Xft/DPI ", 0) == 0) return atoi(line.c_str() + 8) / 1024;
    return 0;
}

// The desktop's whole window scale: XSETTINGS Gdk/WindowScalingFactor (KDE X11), else Xft DPI / 96 rounded; 1 when unknown.
int windowScale() {
    std::stringstream conf(readFile(join(getenvOr("HOME", ""), ".config/xsettingsd/xsettingsd.conf")).value_or(""));
    for (std::string line; std::getline(conf, line);)
        if (line.rfind("Gdk/WindowScalingFactor ", 0) == 0) return std::max(1, atoi(line.c_str() + 24));
    return std::max(1, (xftDpi() + 48) / 96);
}

bool startNested(const Layout& l) {
    if (listening(nestedSocket(l))) return true;
    auto compositors = compositorCommands(l.cliBinary().substr(0, l.cliBinary().rfind('/')));
    if (compositors.empty()) { fprintf(stderr, "apklayer: no Wayland compositor and no X11 backend: install weston for a nested compositor (docs/X11.md)\n"); return false; }
    makeDirs(nestedDir(l));
    chmod(nestedDir(l).c_str(), 0700);
    for (const auto& argv : compositors)
        if (launch(l, argv)) return true;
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
    // weston's x11 backend bridges no clipboard: the shell does (bridge/shell/xclip.c, APKLAYER_XCLIP=0 turns it off). 12to11 bridges its own.
    if (nestedSocket(l) == westonSocket(l)) setenv("APKLAYER_XCLIP", "1", 0);
    else if (int dpi = xftDpi()) setenv("APKLAYER_XFT_DPI", std::to_string(dpi).c_str(), 0);
    return chosen = "nested";
}

int nestedPid(const Layout& l) {
    auto pid = readFile(join(nestedDir(l), "pid"));
    return pid ? atoi(pid->c_str()) : 0;
}

std::string displayBackendInfo(const Layout& l) {
    std::string b = displayBackend(l);
    std::string sock = b == "nested" ? nestedSocket(l) : waylandSocket(l);
    return b + (b == "none" ? " (no compositor socket, no DISPLAY)" : " (" + sock + ")") + (b == "nested" ? ", on X11 DISPLAY " + getenvOr("DISPLAY", "") : "") +
           ", APKLAYER_BACKEND=" + requested();
}

}  // namespace apklayer
