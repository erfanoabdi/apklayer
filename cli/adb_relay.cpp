// Streams that are a socket: what `adb forward` opens on the device (`tcp:<port>`, `localabstract:<name>`, `localfilesystem:<path>`, `jdwp:<pid>`) and the
// lists `adb jdwp` / `adb track-jdwp` read. The device shares this machine's loopback: `tcp:<port>` is 127.0.0.1:<port> here. A debuggable launch
// (`am start`, `am instrument`) runs its JVM with the JDWP agent on a free loopback port (jdwpOption), which it prints into the app's log; `jdwp:<pid>` relays
// to it.
#include "adb_internal.h"
#include "logs.h"

#include <arpa/inet.h>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace apklayer::adbsvc {

const char* jdwpOption() { return "-agentlib:jdwp=transport=dt_socket,server=y,suspend=n,address=127.0.0.1:0"; }

bool isRelayService(const std::string& s) {
    for (const char* p : {"tcp:", "localabstract:", "localfilesystem:", "local:", "jdwp:"})
        if (s.rfind(p, 0) == 0) return true;
    return s == "jdwp" || s == "track-jdwp";
}

namespace {
// (pid, port) of every running launch whose JVM printed its JDWP port into the app's log
std::vector<std::pair<int, int>> launches(const Ctx& c) {
    std::vector<std::pair<int, int>> found;
    for (const std::string& f : listDir(c.inst.stateDir)) {
        if (f.rfind("run.", 0) != 0) continue;
        Args l = split(readFile(join(c.inst.stateDir, f)).value_or(""), '\n');
        int pid = l.empty() ? 0 : atoi(l[0].c_str());
        if (pid <= 0 || !alive(pid) || l.size() < 3 || l[2].empty()) continue;
        std::string log = readFile(appLogPath(c.inst, l[2])).value_or("");
        static const std::string key = "Listening for transport dt_socket at address: ";
        size_t at = log.rfind(key);
        if (at != std::string::npos) found.push_back({pid, atoi(log.c_str() + at + key.size())});
    }
    return found;
}

int connectTo(const std::string& service) {
    std::string kind = service.substr(0, service.find(':')), arg = service.substr(service.find(':') + 1);
    int fd;
    if (kind == "tcp") {
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = htons(atoi(arg.c_str()));
        fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) { close(fd); return -1; }
        return fd;
    }
    sockaddr_un u{};
    u.sun_family = AF_UNIX;
    bool abstract = kind == "localabstract";
    if (arg.size() + 2 > sizeof u.sun_path) return -1;
    memcpy(u.sun_path + (abstract ? 1 : 0), arg.data(), arg.size());
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&u), offsetof(sockaddr_un, sun_path) + arg.size() + (abstract ? 1 : 1)) != 0) { close(fd); return -1; }
    return fd;
}
}  // namespace

int jdwpPort(const Ctx& c, int pid) {
    for (auto [p, port] : launches(c)) if (p == pid) return port;
    return 0;
}

std::vector<int> jdwpPids(const Ctx& c) {
    std::vector<int> pids;
    for (auto [p, port] : launches(c)) pids.push_back(p);
    return pids;
}

int relay(const Ctx& c, const std::string& service) {
    if (service == "jdwp") {
        for (int pid : jdwpPids(c)) out(std::to_string(pid) + "\n");
        return 0;
    }
    if (service == "track-jdwp") {  // a hex length and the pids, now and at every change
        std::string last = "\x01";
        for (;;) {
            std::string list;
            for (int pid : jdwpPids(c)) list += std::to_string(pid) + "\n";
            if (list != last) { char n[8]; snprintf(n, sizeof n, "%04zx", list.size()); out(n + list); last = list; }
            usleep(500 * 1000);
        }
    }
    std::string target = service;
    if (service.rfind("jdwp:", 0) == 0) {
        int port = jdwpPort(c, atoi(service.c_str() + 5));
        if (port == 0) { err("no JDWP in that process\n"); return 1; }
        target = "tcp:" + std::to_string(port);
    }
    int sock = connectTo(target);
    if (sock < 0) { err("cannot connect to " + target + "\n"); return 1; }
    bool stdinOpen = true;
    for (;;) {
        pollfd fds[2] = {{sock, POLLIN, 0}, {stdinOpen ? 0 : -1, POLLIN, 0}};
        if (poll(fds, 2, -1) < 0 && errno != EINTR) return 1;
        char buf[65536];
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            ssize_t n = read(sock, buf, sizeof buf);
            if (n <= 0) return 0;
            for (ssize_t done = 0; done < n;) { ssize_t w = write(1, buf + done, n - done); if (w <= 0) return 0; done += w; }
        }
        if (stdinOpen && (fds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t n = read(0, buf, sizeof buf);
            if (n <= 0) { stdinOpen = false; shutdown(sock, SHUT_WR); continue; }
            for (ssize_t done = 0; done < n;) { ssize_t w = write(sock, buf + done, n - done); if (w <= 0) return 0; done += w; }
        }
    }
}

}  // namespace apklayer::adbsvc
