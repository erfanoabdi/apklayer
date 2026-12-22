#include "manage.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <ctime>
#include <unistd.h>

namespace apklayer {

// `apklayer car on|off|status | driving on|off | density <100..200> | night on|off|auto | launcher [category]` (docs/CAR.md): car mode is the
// instance's settings (car, driving, car-density, night), which the hub applies (HubHostSettings), so everything here is a settings call or a listing.
// `car usb on [--udc NAME] [--take] | off | status`: the wired Android Auto transport (docs/ANDROID-AUTO.md "Wired"): bridge/aoa/apklayer-aoa as root (sudo -n; in a
// terminal it asks for the password first), its socket the instance's hub connects to (HubUsbAccessory).
static int carUsb(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    std::string sock = join(l.runtimeHome, "apklayer-aoa-" + inst.id + ".sock"), pidfile = sock + ".pid", log = join(inst.root, "aoa.log");
    const std::string usage = "car usb on [--udc NAME] [--take] | off | status";
    auto pid = [&]() -> int { int p = atoi(readFile(pidfile).value_or("0").c_str()); return p > 0 && (kill(p, 0) == 0 || errno == EPERM) ? p : 0; };
    std::string sudo = geteuid() == 0 ? "" : "sudo -n ";
    if (args.empty()) die(usage);
    if (args[0] == "status") { printf("car-usb\t%s\n", pid() ? "on" : "off"); return 0; }
    // a phone user's sudo asks for a password: take it here, in the terminal (the daemon below starts in the background and cannot ask)
    auto auth = [&] { if (!sudo.empty() && isatty(0) && system("sudo -n true 2>/dev/null") != 0 && system("sudo -v") != 0) die("car usb needs root (sudo)"); };
    if (args[0] == "off" && args.size() == 1) {
        if (!pid()) return 0;
        auth();
        return system((sudo + "kill " + std::to_string(pid()) + " && rm -f " + pidfile).c_str()) == 0 ? 0 : 1;  // the daemon binds the port's other gadget back at exit
    }
    if (args[0] != "on") die(usage);
    if (pid()) { printf("car usb is on\n"); return 0; }
    std::string extra;
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i] == "--take") extra += " --take";
        else if (args[i] == "--udc" && i + 1 < args.size()) extra += " --udc " + args[++i];
        else die(usage);
    }
    auth();
    unlink(sock.c_str());
    unlink(log.c_str());  // an earlier `sudo apklayer` left a root-owned one the next plain run cannot write
    std::string daemon = join(l.native, "bin/apklayer-aoa");
    // root's shell writes its own pid, then becomes the daemon (exec); setsid keeps it past this command
    std::string cmd = sudo + "setsid sh -c 'echo $$ > " + pidfile + "; exec " + daemon + " --socket " + sock + " --owner " + (geteuid() == 0 ? getenvOr("SUDO_UID", "0") : std::to_string(getuid())) + extra + "' >" + log + " 2>&1 </dev/null & "
                      // the daemon's socket appears once it has the port: a refusal (port held, no UDC) is this command's error, not only the log's
                      "for i in $(seq 50); do [ -S " + sock + " ] && exit 0; sleep 0.1; done; cat " + log + " >&2; exit 1";
    return system(cmd.c_str()) == 0 ? 0 : 1;
}

int carCommand(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    auto set = [&](const std::string& key, const std::string& value) { return settingsCommand(l, inst, {"set", key, value}); };
    const std::string usage = "car on|off|status | usb on|off|status | driving on|off | density <100..200> | night on|off|auto | launcher [car|maps|music|messaging]";
    if (args.empty()) die(usage);
    const std::string& what = args[0];
    auto onOff = [&](size_t i) -> std::string {
        if (args.size() != i + 1 || (args[i] != "on" && args[i] != "off")) die(usage);
        return args[i] == "on" ? "yes" : "no";
    };
    if (what == "usb") return carUsb(l, inst, std::vector<std::string>(args.begin() + 1, args.end()));
    if (what == "on" || what == "off") { if (args.size() != 1) die(usage); return set("car", what == "on" ? "yes" : "no"); }
    if (what == "driving") return set("driving", onOff(1));
    if (what == "density" && args.size() == 2) return set("car-density", args[1]);
    if (what == "night" && args.size() == 2 && args[1] == "auto") {  // by the local time, now (shortcut: no timer; run again, or from cron, at dusk and dawn)
        time_t t = time(nullptr);
        struct tm tm;
        localtime_r(&t, &tm);
        return set("night", tm.tm_hour >= 19 || tm.tm_hour < 6 ? "yes" : "no");
    }
    if (what == "night") return set("night", onOff(1));
    if (what == "status") {
        std::string car = "no", driving = "no", density = "125";
        for (const std::string& line : split(readFile(join(inst.root, "settings")).value_or(""), '\n')) {
            size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            std::string k = line.substr(0, eq), v = line.substr(eq + 1);
            if (k == "car") car = v; else if (k == "driving") driving = v; else if (k == "car-density") density = v;
        }
        printf("car\t%s\ndriving\t%s\ncar-density\t%s\n", car.c_str(), driving.c_str(), density.c_str());
        return 0;
    }
    if (what == "launcher" && args.size() <= 2) {  // package, label, categories: the apps a car's launcher shows (carCategories in info.properties, written at install)
        for (const std::string& app : listDir(l.appsDir)) {
            std::string f = join(join(l.appsDir, app), "info.properties");
            if (!exists(f)) continue;
            std::string cats = property(f, "carCategories");
            std::vector<std::string> list = split(cats, ';');
            if (cats.empty() || (args.size() == 2 && std::find(list.begin(), list.end(), args[1]) == list.end())) continue;
            printf("%s\t%s\t%s\n", property(f, "package").c_str(), property(f, "label").c_str(), cats.c_str());
        }
        return 0;
    }
    die(usage);
    return 1;
}

}  // namespace apklayer
