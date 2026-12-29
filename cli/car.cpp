#include "manage.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

namespace apklayer {

// `apklayer car on|off|status | driving on|off | density <100..200> | night on|off|auto | launcher [category]` (docs/CAR.md): car mode is the
// instance's settings (car, driving, car-density, night), which the hub applies (HubHostSettings), so everything here is a settings call or a listing.
// `car usb on [--udc NAME] [--take] [--password-stdin] | off | status`: the wired Android Auto transport (docs/ANDROID-AUTO.md "Wired"):
// bridge/aoa/apklayer-aoa as root, its socket the instance's hub connects to (HubUsbAccessory). Root by whatever this session has: already root,
// sudo without a password, sudo with the password on stdin (the manager's own dialog where there is no pkexec: Ubuntu Touch), sudo in a terminal,
// else pkexec, whose dialog the desktop draws (data/org.apklayer.car-usb.policy.in). `off` asks the daemon itself: no password.
static int aoaSocket(const std::string& path) {
    sockaddr_un a{};
    a.sun_family = AF_UNIX;
    if (path.size() >= sizeof a.sun_path) return -1;
    memcpy(a.sun_path, path.c_str(), path.size() + 1);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) == 0) return fd;
    if (fd >= 0) close(fd);
    return -1;
}

static bool aoaOn(const std::string& sock) {
    int fd = aoaSocket(sock);
    if (fd >= 0) close(fd);
    return fd >= 0;
}

static int carUsb(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    std::string sock = join(l.runtimeHome, "apklayer-aoa-" + inst.id + ".sock"), log = join(inst.root, "aoa.log");
    const std::string usage = "car usb on [--udc NAME] [--take] [--password-stdin] | off | status";
    if (args.empty()) die(usage);
    if (args[0] == "status") { printf("car-usb\t%s\n", aoaOn(sock) ? "on" : "off"); return 0; }
    if (args[0] == "off" && args.size() == 1) {
        int fd = aoaSocket(sock);
        if (fd < 0) return 0;
        bool sent = write(fd, "quit\n", 5) == 5;
        close(fd);
        for (int i = 0; sent && i < 100 && exists(sock); i++) usleep(50000);  // the daemon binds the port's other gadget back at exit
        if (!sent || exists(sock)) die("car usb did not turn off: " + log);
        return 0;
    }
    if (args[0] != "on") die(usage);
    if (aoaOn(sock)) { printf("car usb is on\n"); return 0; }
    bool passwordStdin = false;
    std::vector<std::string> daemon = {realPath(join(l.native, "bin/apklayer-aoa")), "--socket", sock, "--owner",
                                       geteuid() == 0 ? getenvOr("SUDO_UID", "0") : std::to_string(getuid())};
    for (size_t i = 1; i < args.size(); i++) {
        if (args[i] == "--take") daemon.push_back("--take");
        else if (args[i] == "--udc" && i + 1 < args.size()) daemon.insert(daemon.end(), {"--udc", args[++i]});
        else if (args[i] == "--password-stdin") passwordStdin = true;
        else die(usage);
    }
    // sudo ends as soon as its shell has put the daemon in the background; pkexec becomes the daemon
    const std::vector<std::string> background = {"sh", "-c", "setsid \"$0\" \"$@\" </dev/null &"};
    std::vector<std::string> argv;
    bool pkexec = false;
    if (geteuid() == 0) argv = background;
    else if (system("sudo -n true >/dev/null 2>&1") == 0) argv = {"sudo", "-n"};
    else if (passwordStdin && system("command -v devel-su >/dev/null 2>&1") == 0) argv = {"devel-su"};  // Sailfish OS: no sudo, no polkit dialog
    else if (passwordStdin) argv = {"sudo", "-S", "-p", ""};
    else if (isatty(0)) {
        if (system("sudo -v") != 0) die("car usb needs root (sudo)");
        argv = {"sudo", "-n"};
    } else if (system("command -v pkexec >/dev/null 2>&1") == 0) { argv = {"pkexec"}; pkexec = true; }
    else die("car usb needs root: run `apklayer car usb on --take` in a terminal");
    if (!pkexec && geteuid() != 0) argv.insert(argv.end(), background.begin(), background.end());
    argv.insert(argv.end(), daemon.begin(), daemon.end());
    unlink(sock.c_str());
    unlink(log.c_str());  // an earlier `sudo apklayer` left a root-owned one the next plain run cannot write
    int out = open(log.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (out < 0) die("cannot write " + log);
    pid_t pid = fork();
    if (pid < 0) die("fork");
    if (pid == 0) {
        if (pkexec) setsid();  // the daemon outlives this command and its terminal
        dup2(out, 1);
        dup2(out, 2);
        std::vector<char*> c;
        for (const std::string& a : argv) c.push_back(const_cast<char*>(a.c_str()));
        c.push_back(nullptr);
        execvp(c[0], c.data());
        _exit(127);
    }
    close(out);
    // the socket appears once the daemon has the port: a refusal (password, port held, no controller) is this command's error. pkexec waits for the
    // person's password as long as it takes; after sudo has ended the daemon gets 5 s
    bool ended = false;
    int status = 0;
    for (int after = 0; after < 50;) {
        if (aoaOn(sock)) return 0;
        if (!ended && waitpid(pid, &status, WNOHANG) == pid) ended = true;
        if (ended && (pkexec || !WIFEXITED(status) || WEXITSTATUS(status) != 0)) break;
        if (ended) after++;
        usleep(100000);
    }
    fprintf(stderr, "%s", readFile(log).value_or("").c_str());
    fprintf(stderr, "apklayer: car usb did not turn on\n");
    return 1;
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
