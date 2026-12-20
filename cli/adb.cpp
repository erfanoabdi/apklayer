// `apklayer adb on|off|status`: a small adbd for one instance. It listens on 127.0.0.1 on an odd port of 5555..5585, where a host's adb server looks
// for emulators, so `adb devices` lists "emulator-<port-1>" (no `adb connect`) and Gradle / Android Studio see a device. The AUTH step accepts only
// ~/.android/adbkey.pub (adb_auth.cpp). Every stream of the adb protocol (OPEN/WRTE/OKAY/CLSE) is a forked child whose stdin and stdout are the
// stream (adb_services.cpp maps shell:, exec: and sync: onto the instance's own commands). Off by default; the setting file <root>/adb makes the
// hub start it again. docs/UI-AUTOMATION.md.
#include "adb.h"
#include "stack.h"

#include <arpa/inet.h>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <set>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

namespace apklayer {

namespace {
constexpr uint32_t kCnxn = 0x4e584e43, kOpen = 0x4e45504f, kOkay = 0x59414b4f, kClse = 0x45534c43, kWrte = 0x45545257, kAuth = 0x48545541;
constexpr uint32_t kVersion = 0x01000001, kMaxData = 64 * 1024;  // no checksums from version 0x01000001
constexpr int kFirstPort = 5555, kLastPort = 5585;

std::string settingFile(const Instance& inst) { return join(inst.root, "adb"); }
std::string pidFile(const Instance& inst) { return join(inst.stateDir, "adb.pid"); }
std::string portFile(const Instance& inst) { return join(inst.stateDir, "adb.port"); }

struct Header { uint32_t command, arg0, arg1, length, check, magic; };

bool readAll(int fd, void* buffer, size_t n) {
    for (char* p = static_cast<char*>(buffer); n > 0;) {
        ssize_t r = read(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}

bool writeAll(int fd, const void* buffer, size_t n) {
    for (const char* p = static_cast<const char*>(buffer); n > 0;) {
        ssize_t r = write(fd, p, n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        p += r;
        n -= r;
    }
    return true;
}

bool send(int sock, uint32_t command, uint32_t arg0, uint32_t arg1, const std::string& data = "") {
    Header h{command, arg0, arg1, uint32_t(data.size()), 0, command ^ 0xffffffffu};
    return writeAll(sock, &h, sizeof h) && writeAll(sock, data.data(), data.size());
}

bool receive(int sock, Header& h, std::string& data) {
    if (!readAll(sock, &h, sizeof h) || h.magic != (h.command ^ 0xffffffffu) || h.length > 1 << 20) return false;
    data.resize(h.length);
    return h.length == 0 || readAll(sock, data.data(), h.length);
}

struct Stream {
    uint32_t remote = 0;
    pid_t pid = -1;
    int in = -1, out = -1, pidfd = -1;
    bool waitAck = false, exited = false;
};

// One stream: a child of this process, its stdin and stdout the pipes of the stream.
bool startStream(const Layout& l, const Instance& inst, int sock, const std::string& service, Stream& s) {
    int toChild[2], fromChild[2];
    if (pipe2(toChild, O_CLOEXEC) != 0) return false;
    if (pipe2(fromChild, O_CLOEXEC) != 0) { close(toChild[0]); close(toChild[1]); return false; }
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        setpgid(0, 0);
        signal(SIGCHLD, SIG_DFL);
        dup2(toChild[0], 0);
        dup2(fromChild[1], 1);
        dup2(fromChild[1], 2);
        close(sock);
        fflush(nullptr);
        _exit(adbService(l, inst, service));
    }
    close(toChild[0]);
    close(fromChild[1]);
    s.pid = pid;
    s.in = toChild[1];
    s.out = fromChild[0];
    s.pidfd = pidfdOpen(pid);
    fcntl(s.out, F_SETFL, O_NONBLOCK);
    return true;
}

void endStream(Stream& s, bool kill) {
    if (kill && s.pid > 0 && !s.exited) ::kill(-s.pid, SIGTERM);
    for (int* fd : {&s.in, &s.out, &s.pidfd}) if (*fd >= 0) { close(*fd); *fd = -1; }
    if (s.pid > 0) waitpid(s.pid, nullptr, WNOHANG);
}

std::string banner(const Layout& l, const Instance& inst) {
    std::string name = "apklayer", model = "apklayer", device = "apklayer";
    for (const std::string& line : split(readFile(join(l.root, "bridge/native/apklayer.prop")).value_or("") + "\n" + readFile(join(inst.root, "overrides.prop")).value_or(""), '\n')) {
        if (line.rfind("ro.product.model=", 0) == 0) model = line.substr(17);
        if (line.rfind("ro.product.name=", 0) == 0) name = line.substr(16);
        if (line.rfind("ro.product.device=", 0) == 0) device = line.substr(18);
    }
    for (char& c : model) if (c == ' ') c = '_';
    // cmd: `adb install` streams through `cmd package install`. No shell_v2 (legacy shell: output without an exit status).
    return "device::ro.product.name=" + name + ";ro.product.model=" + model + ";ro.product.device=" + device + ";features=cmd";
}

bool handshake(int sock, const Layout& l, const Instance& inst) {
    Header h;
    std::string data;
    if (!receive(sock, h, data) || h.command != kCnxn) return false;
    for (int attempt = 0; attempt < 4; attempt++) {
        std::string token(20, '\0');
        int rnd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        bool got = rnd >= 0 && readAll(rnd, token.data(), 20);
        if (rnd >= 0) close(rnd);
        if (!got || !send(sock, kAuth, 1, 0, token) || !receive(sock, h, data) || h.command != kAuth) return false;
        if (h.arg0 == 2 && adbAuthorized(token, data)) return send(sock, kCnxn, kVersion, kMaxData, banner(l, inst) + '\0');
        if (h.arg0 != 2) return false;  // a public key to be accepted by the user: this device only knows adbkey.pub, it signs
    }
    return false;
}

void serveConnection(const Layout& l, const Instance& inst, int sock) {
    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (!handshake(sock, l, inst)) return;
    std::map<uint32_t, Stream> streams;  // by our id
    uint32_t nextId = 1;
    for (;;) {
        std::vector<pollfd> fds = {{sock, POLLIN, 0}};
        std::vector<uint32_t> owners = {0};
        for (auto& [id, s] : streams) {
            if (s.out >= 0 && !s.waitAck) { fds.push_back({s.out, POLLIN, 0}); owners.push_back(id); }
            if (s.pidfd >= 0) { fds.push_back({s.pidfd, POLLIN, 0}); owners.push_back(id); }
        }
        // an exited child's output is drained without waiting: a grandchild may keep the pipe open
        bool draining = false;
        for (auto& [id, s] : streams) draining |= s.exited && !s.waitAck;
        if (poll(fds.data(), fds.size(), draining ? 0 : -1) < 0 && errno != EINTR) return;
        std::set<uint32_t> finished;
        for (auto& [id, s] : streams) {
            if (s.exited && !s.waitAck) {
                char buf[kMaxData];
                ssize_t n = read(s.out, buf, sizeof buf);
                if (n > 0) { if (!send(sock, kWrte, id, s.remote, std::string(buf, n))) return; s.waitAck = true; }
                else if (n == 0 || errno != EINTR) finished.insert(id);  // EAGAIN after the exit: nothing more is coming
            }
        }
        for (size_t i = 1; i < fds.size(); i++) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            Stream& s = streams.at(owners[i]);
            if (fds[i].fd == s.pidfd) {
                int status;
                waitpid(s.pid, &status, WNOHANG);
                close(s.pidfd);
                s.pidfd = -1;
                s.exited = true;
            } else if (!s.waitAck) {
                char buf[kMaxData];
                ssize_t n = read(s.out, buf, sizeof buf);
                if (n > 0) { if (!send(sock, kWrte, owners[i], s.remote, std::string(buf, n))) return; s.waitAck = true; }
                else if (n == 0) finished.insert(owners[i]);
            }
        }
        for (uint32_t id : finished) {
            Stream& s = streams.at(id);
            if (!send(sock, kClse, id, s.remote)) return;
            endStream(s, true);
            streams.erase(id);
        }
        if (!(fds[0].revents & (POLLIN | POLLHUP | POLLERR))) continue;
        Header h;
        std::string data;
        if (!receive(sock, h, data)) break;
        if (h.command == kOpen) {
            Stream s;
            s.remote = h.arg0;
            std::string service = data.substr(0, data.find('\0'));
            if (!(service.rfind("shell:", 0) == 0 || service.rfind("exec:", 0) == 0 || service == "sync:") || !startStream(l, inst, sock, service, s)) {
                if (!send(sock, kClse, 0, h.arg0)) break;  // not served: the host closes the stream
                continue;
            }
            uint32_t id = nextId++;
            streams[id] = s;
            if (!send(sock, kOkay, id, s.remote)) break;
        } else if (h.command == kOkay || h.command == kWrte || h.command == kClse) {
            auto it = streams.find(h.arg1);
            if (it == streams.end() || it->second.remote != h.arg0) continue;
            Stream& s = it->second;
            if (h.command == kOkay) s.waitAck = false;
            else if (h.command == kWrte) {
                if (!send(sock, kOkay, h.arg1, h.arg0)) break;
                if (s.in >= 0 && !writeAll(s.in, data.data(), data.size())) { close(s.in); s.in = -1; }  // the service ended: the output still comes
            } else {
                send(sock, kClse, h.arg1, h.arg0);
                endStream(s, true);
                streams.erase(it);
            }
        }
    }
    for (auto& [id, s] : streams) endStream(s, true);
}

int listenOnOddPort(const Instance& inst) {
    int preferred = atoi(readFile(portFile(inst)).value_or("0").c_str());
    std::vector<int> ports;
    if (preferred >= kFirstPort && preferred <= kLastPort) ports.push_back(preferred);
    for (int p = kFirstPort; p <= kLastPort; p += 2) ports.push_back(p);
    for (int port : ports) {
        int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        int one = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);  // never beyond 127.0.0.1
        addr.sin_port = htons(port);
        if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 && listen(fd, 8) == 0) { writeFile(portFile(inst), std::to_string(port) + "\n"); return fd; }
        close(fd);
    }
    return -1;
}

bool running(const Instance& inst) {
    auto pid = readFile(pidFile(inst));
    return pid && alive(atoi(pid->c_str()));
}

// What the Android Emulator does: tell a running adb server where the device is (`host:emulator:<port>`); a server started later scans 5555..5585 itself.
void registerWithServer(int port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(atoi(getenvOr("ANDROID_ADB_SERVER_PORT", "5037").c_str()));
    std::string request = "host:emulator:" + std::to_string(port), line;
    char hex[8];
    snprintf(hex, sizeof hex, "%04zx", request.size());
    timeval tv{2, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0 && writeAll(fd, (hex + request).data(), request.size() + 4)) { char answer[4]; readAll(fd, answer, 4); }
    close(fd);
}

// The server: forks, the accept loop in the child. Returns the port, 0 when none was free.
int start(const Layout& l, const Instance& inst) {
    makeDirs(inst.stateDir);
    int fd = listenOnOddPort(inst);
    if (fd < 0) return 0;
    fflush(nullptr);
    pid_t pid = fork();
    if (pid < 0) { close(fd); return 0; }
    if (pid == 0) {
        setsid();
        prctl(PR_SET_PDEATHSIG, 0);
        int log = open(join(inst.stateDir, "adb.log").c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
        int null = open("/dev/null", O_RDONLY | O_CLOEXEC);
        dup2(null, 0);
        if (log >= 0) { dup2(log, 1); dup2(log, 2); }
        signal(SIGCHLD, SIG_IGN);  // the connections' processes need no wait
        signal(SIGPIPE, SIG_IGN);
        for (;;) {
            int sock = accept4(fd, nullptr, nullptr, SOCK_CLOEXEC);
            if (sock < 0) { if (errno == EINTR) continue; _exit(1); }
            if (fork() == 0) {
                prctl(PR_SET_PDEATHSIG, SIGTERM);
                signal(SIGCHLD, SIG_DFL);
                close(fd);
                serveConnection(l, inst, sock);
                _exit(0);
            }
            close(sock);
        }
    }
    close(fd);
    writeFile(pidFile(inst), std::to_string(pid) + "\n");
    int port = atoi(readFile(portFile(inst)).value_or("0").c_str());
    registerWithServer(port);
    return port;
}
}  // namespace

void adbStop(const Instance& inst) {
    if (auto pid = readFile(pidFile(inst))) terminate(atoi(pid->c_str()));
    unlink(pidFile(inst).c_str());
}

void adbStartIfOn(const Layout& l, const Instance& inst) {
    if (exists(settingFile(inst)) && !running(inst)) start(l, inst);
}

int adbCommand(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    std::string what = args.empty() ? "status" : args[0];
    if (what == "on") {
        if (!writeFile(settingFile(inst), "on\n")) die("cannot write " + settingFile(inst));
        int port = running(inst) ? atoi(readFile(portFile(inst)).value_or("0").c_str()) : start(l, inst);
        if (port == 0) die("no free adb port (127.0.0.1:5555..5585, odd)");
        if (running(inst)) registerWithServer(port);
        if (!exists(join(homeDir(), ".android/adbkey.pub")))
            fprintf(stderr, "apklayer: no ~/.android/adbkey.pub yet: `adb start-server` or `adb keygen ~/.android/adbkey` makes it; no key is accepted before\n");
        printf("apklayer: adb on for instance %s: emulator-%d (127.0.0.1:%d), key ~/.android/adbkey.pub only\n", inst.id.c_str(), port - 1, port);
        return 0;
    }
    if (what == "off") {
        unlink(settingFile(inst).c_str());
        adbStop(inst);
        printf("apklayer: adb off for instance %s\n", inst.id.c_str());
        return 0;
    }
    if (what == "serial-port") {  // for scripts: the port, nothing when off
        if (running(inst)) printf("%s", readFile(portFile(inst)).value_or("").c_str());
        return 0;
    }
    if (what != "status") die("adb on | off | status");
    if (running(inst)) printf("adb on: emulator-%d (127.0.0.1:%d)\n", atoi(readFile(portFile(inst)).value_or("1").c_str()) - 1, atoi(readFile(portFile(inst)).value_or("0").c_str()));
    else printf("adb %s\n", exists(settingFile(inst)) ? "set, starts with the instance's hub" : "off");
    return 0;
}

}  // namespace apklayer
