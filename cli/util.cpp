#include "util.h"
#include "unit.h"
#include "linux_compat.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <sched.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>

extern char** environ;

namespace apklayer {

bool dieNotifies;

void notifyDesktop(const std::string& title, const std::string& message) {
    Spawn s;
    s.argv = {"gdbus", "call", "--session", "--dest", "org.freedesktop.Notifications", "--object-path", "/org/freedesktop/Notifications", "--method",
              "org.freedesktop.Notifications.Notify", "apklayer", "0", "apklayer", title, message, "[]", "{}", "10000"};
    s.env = currentEnv();
    s.logFile = "/dev/null";  // gdbus prints the notification's id, into the output of a command the manager parses
    runAndWait(s);
}

void die(const std::string& message, int code) {
    std::cerr << "apklayer: " << message << std::endl;
    if (dieNotifies) {
        dieNotifies = false;
        notifyDesktop("The app could not be opened", message);
    }
    std::exit(code);
}

std::string join(const std::string& dir, const std::string& name) {
    if (dir.empty()) return name;
    return dir.back() == '/' ? dir + name : dir + "/" + name;
}

std::string homeDir() {
    if (const char* home = std::getenv("HOME")) return home;
    if (passwd* pw = getpwuid(getuid())) return pw->pw_dir;
    return "/";
}

std::string getenvOr(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}

bool exists(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0;
}

bool isDir(const std::string& path) {
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

bool isExecutable(const std::string& path) { return access(path.c_str(), X_OK) == 0 && !isDir(path); }

std::string realPath(const std::string& path) {
    char buffer[PATH_MAX];
    return realpath(path.c_str(), buffer) ? std::string(buffer) : path;
}

std::string dirName(const std::string& path) {
    size_t slash = path.find_last_of('/');
    if (slash == std::string::npos) return ".";
    return slash == 0 ? "/" : path.substr(0, slash);
}

std::string baseName(const std::string& path) {
    size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

void makeDirs(const std::string& path) {
    if (path.empty() || isDir(path)) return;
    makeDirs(dirName(path));
    if (mkdir(path.c_str(), 0777) != 0 && errno != EEXIST) die("cannot create " + path + ": " + std::strerror(errno));
}

void removeTree(const std::string& path) {
    struct stat st;
    if (lstat(path.c_str(), &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        for (const std::string& name : listDir(path)) removeTree(join(path, name));
        rmdir(path.c_str());
    } else {
        unlink(path.c_str());
    }
}

std::optional<std::string> readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return std::nullopt;
    std::ostringstream out;
    out << in.rdbuf();
    return out.str();
}

bool writeFile(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    return static_cast<bool>(out);
}

bool updateFile(const std::string& path, const std::string& content) {
    if (readFile(path) == content) return true;
    // beside the directory, not in it: a loader that reads every file of a directory (bionic_translation's cfg.d) never sees the temporary
    const std::string tmp = join(dirName(dirName(path)), "." + baseName(path) + ".tmp." + std::to_string(getpid()));
    if (writeFile(tmp, content) && rename(tmp.c_str(), path.c_str()) == 0) return true;
    unlink(tmp.c_str());
    return false;
}

std::vector<std::string> listDir(const std::string& path) {
    std::vector<std::string> names;
    if (DIR* dir = opendir(path.c_str())) {
        while (dirent* entry = readdir(dir)) {
            std::string name = entry->d_name;
            if (name != "." && name != "..") names.push_back(name);
        }
        closedir(dir);
    }
    return names;
}

std::vector<std::string> split(const std::string& text, char separator) {
    std::vector<std::string> parts;
    std::string item;
    std::istringstream in(text);
    while (std::getline(in, item, separator)) parts.push_back(item);
    return parts;
}

std::string trim(const std::string& text) {
    size_t begin = text.find_first_not_of(" \t\r\n"), end = text.find_last_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : text.substr(begin, end - begin + 1);
}

std::string property(const std::string& file, const std::string& key) {
    auto content = readFile(file);
    if (!content) return "";
    std::istringstream in(*content);
    std::string line, prefix = key + "=";
    while (std::getline(in, line)) {
        if (line.compare(0, prefix.size(), prefix) != 0) continue;
        // info.properties comes from java.util.Properties, which escapes (label "1010\! Klooni", \uXXXX); build.prop values carry no backslashes
        std::string value;
        for (size_t i = prefix.size(); i < line.size(); i++) {
            if (line[i] != '\\' || i + 1 == line.size()) { value += line[i]; continue; }
            char c = line[++i];
            std::string hex = c == 'u' ? line.substr(i + 1, 4) : "";
            if (hex.size() == 4 && hex.find_first_not_of("0123456789abcdefABCDEF") == std::string::npos) {
                unsigned cp = strtoul(hex.c_str(), nullptr, 16);
                i += 4;
                // a UTF-16 surrogate pair (\uD83D\uDE00: an emoji) is one code point
                if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < line.size() && line[i + 1] == '\\' && line[i + 2] == 'u') {
                    unsigned low = strtoul(line.substr(i + 3, 4).c_str(), nullptr, 16);
                    if (low >= 0xDC00 && low < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00); i += 6; }
                }
                if (cp >= 0x10000) {
                    value += static_cast<char>(0xF0 | cp >> 18); value += static_cast<char>(0x80 | (cp >> 12 & 0x3F));
                    value += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); value += static_cast<char>(0x80 | (cp & 0x3F));
                } else if (cp < 0x80) value += static_cast<char>(cp);
                else if (cp < 0x800) { value += static_cast<char>(0xC0 | cp >> 6); value += static_cast<char>(0x80 | (cp & 0x3F)); }
                else { value += static_cast<char>(0xE0 | cp >> 12); value += static_cast<char>(0x80 | (cp >> 6 & 0x3F)); value += static_cast<char>(0x80 | (cp & 0x3F)); }
            } else value += c == 't' ? '\t' : c == 'n' ? '\n' : c;
        }
        return value;
    }
    return "";
}

// ---- SHA-256 ----
namespace {
struct Sha256 {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint64_t length = 0;
    unsigned char block[64];
    size_t used = 0;
    static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
    void process(const unsigned char* p) {
        static const uint32_t k[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be,
            0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa,
            0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85,
            0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3,
            0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f,
            0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = uint32_t(p[i * 4]) << 24 | uint32_t(p[i * 4 + 1]) << 16 | uint32_t(p[i * 4 + 2]) << 8 | p[i * 4 + 3];
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3), s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
            uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void update(const unsigned char* data, size_t n) {
        length += n;
        while (n) {
            size_t take = std::min(n, sizeof block - used);
            std::memcpy(block + used, data, take);
            used += take; data += take; n -= take;
            if (used == sizeof block) { process(block); used = 0; }
        }
    }
    std::string finish() {
        uint64_t bits = length * 8;
        unsigned char pad = 0x80;
        update(&pad, 1);
        pad = 0;
        while (used != 56) update(&pad, 1);
        unsigned char tail[8];
        for (int i = 0; i < 8; i++) tail[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
        update(tail, 8);
        char hex[65];
        for (int i = 0; i < 8; i++) std::snprintf(hex + i * 8, 9, "%08x", h[i]);
        return hex;
    }
};
}  // namespace

std::string sha256File(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    Sha256 sha;
    char buffer[1 << 16];
    while (in.read(buffer, sizeof buffer) || in.gcount()) sha.update(reinterpret_cast<unsigned char*>(buffer), static_cast<size_t>(in.gcount()));
    return sha.finish();
}

std::string sha256Text(const std::string& text) {
    Sha256 sha;
    sha.update(reinterpret_cast<const unsigned char*>(text.data()), text.size());
    return sha.finish();
}

// ---- processes ----
Env currentEnv() {
    Env env;
    for (char** e = environ; e && *e; e++) {
        const char* eq = std::strchr(*e, '=');
        if (eq) env[std::string(*e, eq - *e)] = eq + 1;
    }
    return env;
}

char** toEnvp(const Env& env, std::vector<std::string>& storage, std::vector<char*>& pointers) {
    storage.clear();
    pointers.clear();
    for (const auto& [key, value] : env) storage.push_back(key + "=" + value);
    for (std::string& s : storage) pointers.push_back(s.data());
    pointers.push_back(nullptr);
    return pointers.data();
}

int displaySliceUs() {
    const char* v = std::getenv("APKLAYER_DISPLAY_SLICE_US");
    return v && *v ? std::atoi(v) : 100;
}

// Audio: audioserver's FastMixer wakes every 5 ms period (and its normal mixer every 20), the HAL's writer and PipeWire's data thread per cycle,
// each for a short burst; Android runs them SCHED_FIFO (a desktop user may not: the requests fail), so they get the display path's short slice.
int audioSliceUs() {
    const char* v = std::getenv("APKLAYER_AUDIO_SLICE_US");
    return v && *v ? std::atoi(v) : 100;
}

namespace {
// The display path's processes wake for every frame and run briefly (SurfaceFlinger's main thread ~0.2 ms, the shell's dispatch less), but at
// nice 0 a woken one waits out a busy thread's slice (EEVDF base slice, 2.8 ms on a 16-thread Ryzen) before it runs: with the cpus full
// (a game's job threads, shader or translation bursts) that is 1-5 ms per hop, enough to miss a vsync at 100 Hz. Android runs them SCHED_FIFO,
// which a desktop user may not have (SurfaceFlinger's own requests fail with EPERM). A short slice (sched_attr::sched_runtime for SCHED_OTHER,
// Linux 6.12+, no privilege; older kernels ignore it) lets the woken thread preempt at once; its share of the cpu stays that of nice 0.
// Set in the child before exec: kept over exec and inherited by every thread it starts. Best effort: the result is ignored (ENOSYS before 3.14,
// a seccomp filter), so a start never fails on it. The kernel clamps the slice to 0.1-100 ms. An inherited other policy (SCHED_BATCH/IDLE, a
// real-time one the user gave the CLI) is kept.
void shortSlice(int us) {
    if (sched_getscheduler(0) != SCHED_OTHER) return;
    struct {
        uint32_t size, policy;
        uint64_t flags;
        int32_t nice;
        uint32_t priority;
        uint64_t runtime, deadline, period;
    } a{};
    a.size = sizeof a;  // SCHED_ATTR_SIZE_VER0 (48)
    a.policy = SCHED_OTHER;
    errno = 0;
    int nice = getpriority(PRIO_PROCESS, 0);
    a.nice = errno ? 0 : nice;  // keep the inherited nice (sched_setattr sets it too)
    a.runtime = static_cast<uint64_t>(us) * 1000;
    (void)syscall(SYS_sched_setattr, 0, &a, 0);
}

[[noreturn]] void execChild(const Spawn& original) {
    Spawn spec = original;
    if (!spec.unit.empty()) scopeSpawn(spec, spec.unit);
    // a child gets the default signal mask: the stack daemon blocks SIGTERM/SIGHUP for its signalfd, and a service it restarts would inherit that
    // (then `stop` cannot end it: the daemon is SIGKILLed after 5 s and the service is left running)
    sigset_t none;
    sigemptyset(&none);
    if (spec.blockSigpipe) sigaddset(&none, SIGPIPE);
    sigprocmask(SIG_SETMASK, &none, nullptr);
    if (spec.newSession) setsid();
    if (spec.displayPath && displaySliceUs() > 0) shortSlice(displaySliceUs());
    else if (spec.audioPath && audioSliceUs() > 0) shortSlice(audioSliceUs());
    if (spec.dieWithParent) prctl(PR_SET_PDEATHSIG, SIGTERM);
    if (!spec.cwd.empty() && chdir(spec.cwd.c_str()) != 0) _exit(126);
    if (!spec.logFile.empty()) {
        int fd = open(spec.logFile.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);
        if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); }
    }
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) dup2(devnull, 0);
    // a detached daemon outlives its launcher and must not hold the launcher's stdout/stderr (`flatpak run x | cat` waited for the daemon)
    if (devnull >= 0 && spec.detach && spec.logFile.empty()) { dup2(devnull, 1); dup2(devnull, 2); }
    std::vector<std::string> storage;
    std::vector<char*> envp, argv;
    toEnvp(spec.env, storage, envp);
    std::vector<std::string> args = spec.argv;
    for (std::string& a : args) argv.push_back(a.data());
    argv.push_back(nullptr);
    execvpe(argv[0], argv.data(), envp.data());
    std::fprintf(stderr, "apklayer: cannot run %s: %s\n", argv[0], std::strerror(errno));
    _exit(127);
}
}  // namespace

void execReplace(const Spawn& spec) { execChild(spec); }

int spawn(const Spawn& spec) {
    if (spec.detach) {
        int report[2];  // the middle process tells the detached pid before it exits
        if (pipe2(report, O_CLOEXEC) != 0) die("pipe failed");
        pid_t first = fork();
        if (first < 0) die("fork failed");
        if (first == 0) {
            pid_t second = fork();
            if (second != 0) { (void)!write(report[1], &second, sizeof second); _exit(0); }
            Spawn detached = spec;
            detached.newSession = true;
            execChild(detached);
        }
        close(report[1]);
        waitpid(first, nullptr, 0);
        pid_t pid = 0;
        if (read(report[0], &pid, sizeof pid) != sizeof pid || pid < 0) pid = 0;
        close(report[0]);
        return pid;
    }
    pid_t pid = fork();
    if (pid < 0) die("fork failed");
    if (pid == 0) execChild(spec);
    return pid;
}

int runAndWait(const Spawn& spec) {
    int pid = spawn(spec), status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

std::string runCapture(const Spawn& spec, int* statusOut) {
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) die("pipe failed");
    pid_t pid = fork();
    if (pid < 0) die("fork failed");
    if (pid == 0) {
        dup2(fds[1], 1);
        execChild(spec);
    }
    close(fds[1]);
    std::string out;
    char buffer[4096];
    for (ssize_t n; (n = read(fds[0], buffer, sizeof buffer)) != 0;) {
        if (n < 0) { if (errno == EINTR) continue; break; }
        out.append(buffer, static_cast<size_t>(n));
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (statusOut) *statusOut = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
    return out;
}

int pidfdOpen(int pid) { return static_cast<int>(syscall(SYS_pidfd_open, pid, 0)); }

void trace(const std::string& step) {
    static const bool on = getenv("APKLAYER_RUNTIME_DEBUG") != nullptr;
    if (!on) return;
    timespec ts {};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    fprintf(stderr, "[apklayer] t=%lld %s\n", (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000, step.c_str());
}

}  // namespace apklayer
