#include "halium.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <poll.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>

#include "binder.h"
#include "run.h"
#include "stack.h"
#include "unit.h"

namespace apklayer {

bool isHalium() {
    return haliumLayout(isDir("/android/system"), exists("/dev/binderfs/binder-control"), exists("/dev/binder"), isDir("/vendor/lib64"));
}

bool hasUtData(const std::string& dataHome) {
    const std::string ut = join(dataHome, "apklayer/ut");
    return isHalium() && (isDir(join(ut, "data")) || isDir(join(ut, "storage")));
}

std::string instanceRoot(const std::string& dataHome, const std::string& id) {
    if (id != "default") return join(dataHome, "apklayer/" + id);
    return join(dataHome, hasUtData(dataHome) ? "apklayer/ut" : "apklayer/0");
}

void haliumEnvDefaults(Env& env, const Layout& layout) {
    if (!isHalium() || env.count("PULSE_SERVER")) return;
    std::string socket = join(layout.runtimeHome, "pulse/native");
    if (exists(socket)) env["PULSE_SERVER"] = "unix:" + socket;
}

// Lomiri runs the program again only once it holds no card of the app, so an earlier drawer launch (one with its own shell) that still runs then
// was just closed and is ending, which took 2.4 s on haydn. Handed over to it, the new launch exited and both were gone (2026-12-22).
static bool closedLaunchEnded(const Layout& l, const std::string& launcher) {
    if (!exists(join(l.runtimeHome, "apklayer/shell-" + launcher + ".sock"))) return false;  // started otherwise (hub, terminal): Lomiri has no card of it
    int fd = pidfdOpen(atoi(launcher.c_str()));
    if (fd < 0) return false;
    pollfd p{fd, POLLIN, 0};
    int n;
    while ((n = poll(&p, 1, 10000)) < 0 && errno == EINTR) {}
    close(fd);
    return n > 0;
}

void startLomiriAppShell(const Layout& l, const std::string& id, const std::string& package) {
    if (getenvOr("APP_ID", "").empty() || !getenvOr("APKLAYER_APP_SHELL", "").empty() || currentUnit().rfind("lomiri-app-launch--", 0) != 0) return;
    Instance inst = Instance::open(l, id);
    // a running app: `run` hands the launch to it (cli/run.cpp relaunch), a new shell would only idle
    if (std::string running = package.empty() ? "" : windowLaunch(l, inst, package); !running.empty() && !closedLaunchEnded(l, running)) return;
    std::string socket = join(l.runtimeHome, "apklayer/shell-" + std::to_string(getpid()) + ".sock");  // the pid stays through enterOwnUnit
    makeDirs(dirName(socket));
    Spawn shell;
    shell.env = nativeEnv(l, inst).env;  // with APP_ID: Lomiri's app (the launch's unit: this process's, not yet its own scope)
    shell.env["APKLAYER_SHELL"] = socket;
    shell.logFile = join(inst.logs(), "shell-" + std::to_string(getpid()) + ".log");
    shell.dieWithParent = true;  // the app's card goes when its launch ends (Back, swipe-close, crash)
    int pid = 0;
    if (!startShell(l, shell, &pid)) return;
    setenv("APKLAYER_APP_SHELL", socket.c_str(), 1);  // cli/run.cpp: the launch's window sink and JVM use it
    if (!package.empty()) {  // the hub's dialogs about this app belong on this shell, over its window (HubInstallDialog.connect)
        std::string link = join(l.runtimeHome, "apklayer/app-" + package + ".sock");
        unlink(link.c_str());
        if (symlink(socket.c_str(), link.c_str()) != 0) perror("apklayer: cannot link the app's shell");
    }
    setenv("APKLAYER_APP_SHELL_PID", std::to_string(pid).c_str(), 1);  // keepLomiriAppShellRunning, after enterOwnUnit's re-exec
}

void keepLomiriAppShellRunning() {
    const int pid = atoi(getenvOr("APKLAYER_APP_SHELL_PID", "").c_str());
    unsetenv("APKLAYER_APP_SHELL_PID");
    if (pid <= 0) return;
    // The shell stays in the launch's unit (Lomiri's card is its window), so Lomiri SIGSTOPs it with the app. It does not resume an app it
    // stopped while still starting (screen off during a launch): the splash stayed for good and the card took no close (2026-12-22).
    std::thread([pid] {
        siginfo_t si{};
        while (waitid(P_PID, pid, &si, WSTOPPED) == 0 || errno == EINTR) {  // ECHILD: the shell ended and was reaped
            if (si.si_pid == pid) kill(pid, SIGCONT);
            si = {};
        }
    }).detach();
}

}  // namespace apklayer
