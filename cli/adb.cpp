// `apklayer adb on|off|status`: a small adbd for one instance. It listens on 127.0.0.1 on an odd port of 5555..5585, where a host's adb server looks
// for emulators, so `adb devices` lists "emulator-<port-1>" (no `adb connect`) and Gradle / Android Studio see a device. The AUTH step accepts only
// ~/.android/adbkey.pub (adb_auth.cpp). Every stream of the adb protocol (OPEN/WRTE/OKAY/CLSE) is a forked child whose stdin and stdout are the
// stream (adb_services.cpp maps shell:, exec: and sync: onto the instance's own commands). Off by default; the setting file <root>/adb makes the
// hub start it again. docs/UI-AUTOMATION.md.
#include "adb_internal.h"
#include "stack.h"

#include <arpa/inet.h>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pty.h>
#include <sys/ioctl.h>
#include <set>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>

namespace apklayer {

using adbsvc::isRelayService;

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
        if (r < 0 && errno == EAGAIN) { pollfd w = {fd, POLLOUT, 0}; poll(&w, 1, -1); continue; }  // a pty master is non-blocking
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

constexpr char kIdStdin = 0, kIdStdout = 1, kIdStderr = 2, kIdExit = 3, kIdCloseStdin = 4;  // shell_v2's packet ids (the other direction: window size 5)

struct Stream {
    uint32_t remote = 0;
    pid_t pid = -1;
    int in = -1, out = -1, err = -1, pidfd = -1;
    bool waitAck = false, exited = false, v2 = false, pty = false, closing = false;
    int status = 0;
    std::string inbuf;  // shell_v2: the host's packets, whole ones are taken
};

// "shell,v2,raw,TERM=x:cmd" -> its options; the service the child gets is plain "shell:cmd" (the child's stdin/stdout carry the stream either way)
std::string plainService(const std::string& service, bool& v2, bool& pty) {
    size_t colon = service.find(':');
    std::string head = service.substr(0, colon);
    v2 = pty = false;
    if (head.rfind("shell,", 0) != 0 && head.rfind("exec,", 0) != 0) return service;
    for (const std::string& o : split(head, ',')) { v2 |= o == "v2"; pty |= o == "pty"; }
    return head.substr(0, head.find(',')) + service.substr(colon);
}

// One stream: a child of this process, its stdin and stdout the pipes of the stream (a shell_v2 stream: stderr a pipe of its own; a pty: one terminal).
bool startStream(const Layout& l, const Instance& inst, int sock, const std::string& rawService, Stream& s) {
    std::string service = plainService(rawService, s.v2, s.pty);
    int toChild[2] = {-1, -1}, fromChild[2] = {-1, -1}, errPipe[2] = {-1, -1}, master = -1, slave = -1;
    if (s.pty) { if (openpty(&master, &slave, nullptr, nullptr, nullptr) != 0) return false; fcntl(master, F_SETFD, FD_CLOEXEC); fcntl(slave, F_SETFD, FD_CLOEXEC); }
    else {
        if (pipe2(toChild, O_CLOEXEC) != 0) return false;
        if (pipe2(fromChild, O_CLOEXEC) != 0) { close(toChild[0]); close(toChild[1]); return false; }
        if (s.v2 && pipe2(errPipe, O_CLOEXEC) != 0) { close(toChild[0]); close(toChild[1]); close(fromChild[0]); close(fromChild[1]); return false; }
    }
    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (s.pty) { setsid(); ioctl(slave, TIOCSCTTY, 0); } else setpgid(0, 0);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        dup2(s.pty ? slave : toChild[0], 0);
        dup2(s.pty ? slave : fromChild[1], 1);
        dup2(s.pty ? slave : s.v2 ? errPipe[1] : fromChild[1], 2);
        close(sock);
        fflush(nullptr);
        _exit(adbService(l, inst, service));
    }
    s.pid = pid;
    if (s.pty) { close(slave); s.in = master; s.out = dup(master); }
    else {
        close(toChild[0]);
        close(fromChild[1]);
        s.in = toChild[1];
        s.out = fromChild[0];
        if (s.v2) { close(errPipe[1]); s.err = errPipe[0]; fcntl(s.err, F_SETFL, O_NONBLOCK); }
    }
    s.pidfd = pidfdOpen(pid);
    fcntl(s.out, F_SETFL, O_NONBLOCK);
    return true;
}

void endStream(Stream& s, bool kill) {
    if (kill && s.pid > 0 && !s.exited) ::kill(-s.pid, SIGTERM);
    for (int* fd : {&s.in, &s.out, &s.err, &s.pidfd}) if (*fd >= 0) { close(*fd); *fd = -1; }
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
    // cmd: `adb install` streams through `cmd package install`; shell_v2: exit status and a stderr of its own (no abb_exec: install stays on cmd)
    return "device::ro.product.name=" + name + ";ro.product.model=" + model + ";ro.product.device=" + device + ";features=cmd,shell_v2";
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

std::string packet(char id, const std::string& data) {
    uint32_t n = data.size();
    return std::string(1, id) + std::string(reinterpret_cast<const char*>(&n), 4) + data;
}

// `adb reverse`: the device listens (here: 127.0.0.1, the machine's own loopback) and each connection is opened as a stream to the host's service
struct Reverse { std::string local, remote; int fd; };

std::string okay(const std::string& more = "") { return "OKAY" + more; }
std::string failure(const std::string& why) { char n[8]; snprintf(n, sizeof n, "%04zx", why.size()); return "FAIL" + std::string(n) + why; }
std::string lengthPrefixed(const std::string& t) { char n[8]; snprintf(n, sizeof n, "%04zx", t.size()); return n + t; }

std::string reverseRequest(const std::string& request, std::map<int, Reverse>& rules) {
    if (request == "list-forward") {
        std::string text;
        for (auto& [fd, r] : rules) text += "(reverse) " + r.local + " " + r.remote + "\n";
        return lengthPrefixed(text);  // adb reverse --list reads a protocol string (adb_query): no status first
    }
    if (request == "killforward-all") { for (auto& [fd, r] : rules) close(fd); rules.clear(); return okay(); }
    if (request.rfind("killforward:", 0) == 0) {
        for (auto it = rules.begin(); it != rules.end(); ++it)
            if (it->second.local == request.substr(12)) { close(it->first); rules.erase(it); return okay(); }
        return failure("listener '" + request.substr(12) + "' not found");
    }
    if (request.rfind("forward:", 0) != 0) return failure("unknown reverse service");
    std::string spec = request.substr(8);
    bool norebind = spec.rfind("norebind:", 0) == 0;
    if (norebind) spec = spec.substr(9);
    size_t semi = spec.find(';');
    if (semi == std::string::npos || spec.rfind("tcp:", 0) != 0 || spec.compare(semi + 1, 4, "tcp:") != 0) return failure("only tcp:<device port>;tcp:<host port> is served");
    std::string local = spec.substr(0, semi), remote = spec.substr(semi + 1);
    int port = atoi(local.c_str() + 4);
    // the "device" and the host share one loopback: the same port would connect the listener to itself
    if (port != 0 && local == remote) return failure("the device shares the host's loopback: use two different ports");
    for (auto it = rules.begin(); it != rules.end(); ++it)
        if (it->second.local == local) { if (norebind) return failure("cannot rebind existing socket"); close(it->first); rules.erase(it); break; }
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    socklen_t len = sizeof addr;
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) != 0 || listen(fd, 8) != 0 || getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) { close(fd); return failure("cannot bind " + local); }
    rules[fd] = {port == 0 ? "tcp:" + std::to_string(ntohs(addr.sin_port)) : local, remote, fd};
    return okay(port == 0 ? lengthPrefixed(std::to_string(ntohs(addr.sin_port))) : "");
}

void serveConnection(const Layout& l, const Instance& inst, int sock) {
    int one = 1;
    setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    if (!handshake(sock, l, inst)) return;
    std::map<uint32_t, Stream> streams;  // by our id
    std::map<int, Reverse> reverse;      // by listening socket
    uint32_t nextId = 1;
    for (;;) {
        std::vector<pollfd> fds = {{sock, POLLIN, 0}};
        std::vector<uint32_t> owners = {0};
        for (auto& [fd, r] : reverse) { fds.push_back({fd, POLLIN, 0}); owners.push_back(0); }
        size_t streamsFrom = fds.size();
        for (auto& [id, s] : streams) {
            if (s.out >= 0 && !s.waitAck) { fds.push_back({s.out, POLLIN, 0}); owners.push_back(id); }
            if (s.err >= 0 && !s.waitAck) { fds.push_back({s.err, POLLIN, 0}); owners.push_back(id); }
            if (s.pidfd >= 0) { fds.push_back({s.pidfd, POLLIN, 0}); owners.push_back(id); }
        }
        // an exited child's output is drained without waiting: a grandchild may keep the pipe open
        bool draining = false;
        for (auto& [id, s] : streams) draining |= s.exited && !s.waitAck;
        if (poll(fds.data(), fds.size(), draining ? 0 : -1) < 0 && errno != EINTR) return;
        std::set<uint32_t> finished;
        // data of a stream goes to the host: raw, or in shell_v2 a packet (stdout 1, stderr 2)
        auto forward = [&](uint32_t id, Stream& s, int* fd, char kind) {  // true: something was sent (or the end of this fd noted)
            char buf[kMaxData - 5];
            ssize_t n = read(*fd, buf, sizeof buf);
            if (n > 0) { if (!send(sock, kWrte, id, s.remote, s.v2 ? packet(kind, std::string(buf, n)) : std::string(buf, n))) return -1; s.waitAck = true; return 1; }
            if (n < 0 && errno == EINTR) return 0;
            if (n < 0 && errno == EAGAIN && !s.exited) return 0;
            *fd = -1;  // end of file, EIO of a pty whose child is gone, or nothing more after the exit
            return 2;
        };
        for (auto& [id, s] : streams) {
            if (!s.exited || s.waitAck) continue;
            int sent = 0;
            for (int* fd : {&s.out, &s.err}) {
                if (*fd < 0) continue;
                int r = forward(id, s, fd, fd == &s.out ? kIdStdout : kIdStderr);
                if (r < 0) return;
                if (r == 1) { sent = 1; break; }
            }
            if (sent) continue;
            if (s.v2 && !s.closing) {  // everything delivered: the exit status, then the close once the host took it
                if (!send(sock, kWrte, id, s.remote, packet(kIdExit, std::string(1, char(s.status))))) return;
                s.waitAck = s.closing = true;
            } else finished.insert(id);
        }
        for (size_t i = 1; i < fds.size(); i++) {
            if (!(fds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            if (i < streamsFrom) {  // a reverse listener: the connection is a stream opened towards the host
                int conn = accept4(fds[i].fd, nullptr, nullptr, SOCK_CLOEXEC);
                if (conn < 0) continue;
                Stream s;
                s.in = dup(conn);
                s.out = conn;
                s.waitAck = true;  // until the host's OKAY of the OPEN
                fcntl(conn, F_SETFL, O_NONBLOCK);
                uint32_t id = nextId++;
                streams[id] = s;
                if (!send(sock, kOpen, id, 0, reverse.at(fds[i].fd).remote + '\0')) return;
                continue;
            }
            auto found = streams.find(owners[i]);
            if (found == streams.end() || finished.count(owners[i])) continue;
            Stream& s = found->second;
            if (fds[i].fd == s.pidfd) {
                int status = 0;
                waitpid(s.pid, &status, WNOHANG);
                s.status = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
                close(s.pidfd);
                s.pidfd = -1;
                s.exited = true;
            } else if (!s.waitAck && (fds[i].fd == s.out || fds[i].fd == s.err)) {
                int* fd = fds[i].fd == s.out ? &s.out : &s.err;
                int r = forward(owners[i], s, fd, fd == &s.out ? kIdStdout : kIdStderr);
                if (r < 0) return;
                if (r == 2 && !s.v2 && !s.pty) finished.insert(owners[i]);  // a legacy stream ends with its output
                else if (r == 2 && s.pid < 0) finished.insert(owners[i]);   // a socket stream too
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
            if (service.rfind("reverse:", 0) == 0) {  // answered here: the listeners belong to this connection
                uint32_t id = nextId++;
                if (!send(sock, kOkay, id, s.remote) || !send(sock, kWrte, id, s.remote, reverseRequest(service.substr(8), reverse)) || !send(sock, kClse, id, s.remote)) break;
                continue;
            }
            bool served = service.rfind("shell:", 0) == 0 || service.rfind("exec:", 0) == 0 || service.rfind("shell,", 0) == 0 || service == "sync:" || isRelayService(service);
            if (!served || !startStream(l, inst, sock, service, s)) {
                if (!send(sock, kClse, 0, h.arg0)) break;  // not served: the host closes the stream
                continue;
            }
            uint32_t id = nextId++;
            streams[id] = s;
            if (!send(sock, kOkay, id, s.remote)) break;
        } else if (h.command == kOkay || h.command == kWrte || h.command == kClse) {
            auto it = streams.find(h.arg1);
            if (it == streams.end()) continue;
            Stream& s = it->second;
            if (s.remote == 0 && h.command == kOkay) s.remote = h.arg0;  // the host's id of a stream we opened
            if (s.remote != h.arg0 && h.arg0 != 0) continue;
            if (h.command == kOkay) s.waitAck = false;
            else if (h.command == kWrte) {
                if (!send(sock, kOkay, h.arg1, h.arg0)) break;
                if (!s.v2) { if (s.in >= 0 && !writeAll(s.in, data.data(), data.size())) { close(s.in); s.in = -1; } }  // the service ended: the output still comes
                else {
                    s.inbuf += data;
                    while (s.inbuf.size() >= 5) {
                        uint32_t n;
                        memcpy(&n, s.inbuf.data() + 1, 4);
                        if (s.inbuf.size() < 5 + n) break;
                        char id = s.inbuf[0];
                        if (id == kIdStdin && s.in >= 0 && !writeAll(s.in, s.inbuf.data() + 5, n)) { close(s.in); s.in = -1; }
                        else if (id == kIdCloseStdin && s.in >= 0) {
                            if (s.pty) writeAll(s.in, "\x04", 1);  // end of file for a terminal
                            else { close(s.in); s.in = -1; }
                        }
                        s.inbuf.erase(0, 5 + n);
                    }
                }
            } else {
                send(sock, kClse, h.arg1, h.arg0);
                endStream(s, true);
                streams.erase(it);
            }
        }
    }
    for (auto& [id, s] : streams) endStream(s, true);
    for (auto& [fd, r] : reverse) close(fd);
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
