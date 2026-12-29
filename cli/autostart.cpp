#include "autostart.h"
#include "unit.h"
#include "stack.h"

#include <cstdio>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

namespace apklayer {

namespace {
// The user's systemd manager reads units from its own XDG_CONFIG_HOME, not this shell's (a private one, as the tests set, would hide the unit);
// systemctl --user enable resolves the same paths on the client side, so it runs with the manager's value too.
Env managerEnv() {
    Env env = currentEnv();
    env.erase("XDG_CONFIG_HOME");
    Spawn s;
    s.argv = {"systemctl", "--user", "show-environment"};
    s.env = env;
    int status = 0;
    for (const std::string& line : split(runCapture(s, &status), '\n'))
        if (line.rfind("XDG_CONFIG_HOME=", 0) == 0) env["XDG_CONFIG_HOME"] = line.substr(16);
    return env;
}
std::string unitDir() {
    Env env = managerEnv();
    return join(env.count("XDG_CONFIG_HOME") ? env["XDG_CONFIG_HOME"] : join(homeDir(), ".config"), "systemd/user");
}
std::string unitName(const std::string& id) { return "apklayer-instance@" + id + ".service"; }

// A user unit per instance (a template: %i is the instance id): `apklayer hub` runs the instance's stack and hub in the foreground for as long as the
// hub lives; the hub never exits when idle while the marker file exists (HubDirectory.alwaysOn). A stop by `apklayer stop` or systemd (SIGTERM, exit
// 143) is a success, a crash restarts it.
std::string unitText(const Layout& l) {
    std::string cli = l.cliBinary();
    return "[Unit]\n"
           "Description=apklayer instance %i: Android services and hub, always on (background push, alarms, jobs)\n"
           "\n"
           "[Service]\n"
           "Type=simple\n"
           "ExecStart=" + cli + " --instance %i hub\n"
           "ExecStopPost=" + cli + " --instance %i stop\n"
           "SuccessExitStatus=143\n"
           "Restart=on-failure\n"
           "RestartSec=5\n"
           "TimeoutStopSec=15\n"
           "\n"
           "[Install]\n"
           "WantedBy=default.target\n";
}

int systemctl(std::vector<std::string> args) {
    Spawn s;
    s.argv = {"systemctl", "--user"};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = managerEnv();
    return runAndWait(s);
}
}  // namespace

bool autostartOn(const Instance& inst) { return exists(join(inst.stateDir, "autostart")); }

void stopAutostartUnit(const Instance& inst) {
    // returns once the unit is down, its ExecStopPost stop included: that one, still running, ended the stack of the launch that followed
    // `apklayer stop` (an app with no window, Phone 22). Not from inside the unit: it would wait for itself
    if (autostartOn(inst) && currentUnit() != unitName(inst.id)) systemctl({"stop", unitName(inst.id)});
}

bool startAutostartUnit(const Instance& inst) {
    if (!autostartOn(inst)) return false;
    int lock = open(join(inst.stateDir, "hub.lock").c_str(), O_RDWR | O_CLOEXEC);
    bool down = lock < 0 || flock(lock, LOCK_EX | LOCK_NB) == 0;  // free: no hub (`apklayer stop` ended the unit too)
    if (lock >= 0) close(lock);
    // without it the hub would run outside the unit until the next login: not restarted after a crash
    return down && systemctl({"start", unitName(inst.id)}) == 0;
}

void refreshAutostart(const Layout& l) {
    // a unit of an earlier install whose CLI is gone (the deb replaced by the click) is written again, as refreshDesktops does for launchers;
    // read where the manager usually has it (no systemctl call on every launch), written where it really has it
    std::string exec = property(join(getenvOr("XDG_CONFIG_HOME", join(homeDir(), ".config")), "systemd/user/apklayer-instance@.service"), "ExecStart");
    if (exec.empty() || exists(exec.substr(0, exec.find(' ')))) return;
    if (!writeFile(join(unitDir(), "apklayer-instance@.service"), unitText(l))) return;
    systemctl({"daemon-reload"});
    fprintf(stderr, "apklayer: the always-on unit named a CLI that is gone; it names %s now\n", l.cliBinary().c_str());
}

int autostartCommand(const Layout& l, const std::vector<std::string>& args) {
    const std::string id = args[0], state = args.size() > 1 ? args[1] : "";
    bool now = !(args.size() > 2 && args[2] == "--no-start");
    if (id.empty() || id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != std::string::npos)
        die("not an instance name: " + id + " (letters, digits, - and _)");
    Instance inst = Instance::open(l, id);
    std::string marker = join(inst.stateDir, "autostart");
    if (state.empty()) { puts(autostartOn(inst) ? "on" : "off"); return 0; }
    if (state != "on" && state != "off") die("instance autostart <id> [on|off]");
    if (state == "on") {
        unlink(join(inst.stateDir, "idle-stop").c_str());  // the two contradict each other
        makeDirs(unitDir());
        if (!writeFile(join(unitDir(), "apklayer-instance@.service"), unitText(l))) die("cannot write " + join(unitDir(), "apklayer-instance@.service"));
        writeFile(marker, "1\n");
        if (systemctl({"daemon-reload"}) != 0) fprintf(stderr, "apklayer: systemctl --user daemon-reload failed: the unit is written, starting it at login needs a systemd user session\n");
        else if (systemctl(now ? std::vector<std::string>{"enable", "--now", unitName(id)} : std::vector<std::string>{"enable", unitName(id)}) != 0) fprintf(stderr, "apklayer: could not enable %s\n", unitName(id).c_str());
        printf("apklayer: instance %s is always on: it starts at login and its hub stays up (unit %s)\n", id.c_str(), unitName(id).c_str());
        return 0;
    }
    unlink(marker.c_str());
    systemctl({"disable", unitName(id)});  // the running hub ends when idle (without --now: apps running in it keep running)
    printf("apklayer: instance %s is no longer always on (its hub ends when idle)\n", id.c_str());
    return 0;
}

// `instance idle-stop <id> [on|off]`: the hub stops the whole instance once no app is open (HubDirectory reads the marker).
int idleStopCommand(const Layout& l, const std::vector<std::string>& args) {
    const std::string id = args[0], state = args.size() > 1 ? args[1] : "";
    Instance inst = Instance::open(l, id);
    std::string marker = join(inst.stateDir, "idle-stop");
    if (state.empty()) { puts(exists(marker) ? "on" : "off"); return 0; }
    if (state != "on" && state != "off") die("instance idle-stop <id> [on|off]");
    if (state == "off") { unlink(marker.c_str()); return 0; }
    if (autostartOn(inst)) autostartCommand(l, {id, "off"});
    writeFile(marker, "1\n");
    printf("apklayer: instance %s stops when no app is open: no notifications, alarms or background work until you open one again\n", id.c_str());
    return 0;
}

void retireUtInstance(const Layout& l) {
    const std::string old = join(l.stateHome, "apklayer/ut");
    if (exists(join(old, "autostart"))) {
        unlink(join(old, "autostart").c_str());
        systemctl({"disable", unitName("ut")});  // without --now: this process may be that unit's
        autostartCommand(l, {"default", "on", "--no-start"});
    }
    if (currentUnit().rfind("apklayer-instance@", 0) == 0 || !exists(join(old, "stack.pid"))) return;
    stopStack(l, Instance::open(l, "ut"));  // ends what runs, else only removes the stale pid file
}

}  // namespace apklayer
