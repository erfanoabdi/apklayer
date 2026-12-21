#include "nested.h"

#include "stack.h"

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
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
std::string nestedSocket(const Layout& l) { return join(nestedDir(l), "wl"); }
std::string requested() { return getenvOr("APKLAYER_BACKEND", "auto"); }

// weston's X11 backend: one X window, the shell's windows inside it (it offers no server-side decorations, the shell draws its own). shortcut: only
// weston (cage is one fullscreen app, labwc has no x11 backend of its own); upgrade with the native X11 backend (docs/X11.md)
std::vector<std::string> compositorCommand() {
    // APKLAYER_NESTED_RENDERER=gl|pixman: pixman has no dmabuf, the shell copies frames through wl_shm (bridge/shell/dmabuf_shm.c): for an X server without DRI3
    std::string renderer = getenvOr("APKLAYER_NESTED_RENDERER", "");
    for (const char* dir : {"/usr/bin", "/usr/local/bin"})
        if (isExecutable(join(dir, "weston"))) {
            std::vector<std::string> argv = {join(dir, "weston"), "--backend=x11", "--socket=wl", "--width=1280", "--height=800", "--idle-time=0", "--no-config"};
            if (renderer == "gl" || renderer == "pixman") argv.push_back("--renderer=" + renderer);
            return argv;
        }
    return {};
}

bool startNested(const Layout& l) {
    std::string sock = nestedSocket(l);
    if (listening(sock)) return true;
    std::vector<std::string> argv = compositorCommand();
    if (argv.empty()) { fprintf(stderr, "apklayer: no Wayland compositor and no X11 backend: install weston for a nested compositor (docs/X11.md)\n"); return false; }
    makeDirs(nestedDir(l));
    chmod(nestedDir(l).c_str(), 0700);
    unlink(sock.c_str());
    Spawn s;
    s.argv = argv;
    s.env = currentEnv();
    s.env["XDG_RUNTIME_DIR"] = nestedDir(l);  // weston makes its socket there
    s.env["APKLAYER_INSTANCE"] = "nested";    // terminate() only ends processes marked as apklayer's
    for (const char* k : {"WAYLAND_DISPLAY", "LD_PRELOAD"}) s.env.erase(k);
    s.logFile = join(nestedDir(l), "compositor.log");
    s.newSession = true;
    fprintf(stderr, "apklayer: no Wayland compositor: nested %s on X11 DISPLAY %s\n", argv[0].c_str(), getenvOr("DISPLAY", "unset").c_str());
    int pid = spawn(s);  // not waited for: it is init's when this command ends
    writeFile(join(nestedDir(l), "pid"), std::to_string(pid) + "\n");
    // the shell cannot start before its compositor listens (bounded, 10 s)
    for (int i = 0; i < 200 && !listening(sock); i++) usleep(50000);
    // the socket exists before the shell module registered xdg_wm_base: a shell connecting then fails "missing Wayland globals" (seen on a fast GL start, 2026-12-21)
    for (int i = 0; i < 200; i++) {
        auto log = readFile(s.logFile);
        if (log && log->find("weston-desktop-shell'") != std::string::npos) break;
        usleep(50000);
    }
    if (!listening(sock)) { fprintf(stderr, "apklayer: the nested compositor did not start; log: %s\n", s.logFile.c_str()); return false; }
    return true;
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
    setenv("APKLAYER_XCLIP", "1", 0);  // APKLAYER_XCLIP=0 turns it off;  // the shell bridges the X CLIPBOARD (bridge/shell/xclip.c): weston's x11 backend does not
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
