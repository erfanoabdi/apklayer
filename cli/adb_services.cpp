// What an adb client asks of a device, answered with the instance's own commands (shell:/exec: command lines, sync:). Runs in the forked child of one
// adb stream (cli/adb.cpp): stdin and stdout are the stream. No Android shell: a known command line becomes an `apklayer` command (install, run, stop,
// ui, screenshot, logs, prop, list), anything else is refused with "not supported" (exit 127). Device paths: /data/local/tmp is the instance's data
// dir, /sdcard and /storage/emulated/0 its emulated storage; any other path is not reachable. The table is in docs/UI-AUTOMATION.md.
#include "adb.h"
#include "logs.h"
#include "util.h"

#include <algorithm>
#include <cstring>
#include <cstdint>
#include <ctime>
#include <map>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace apklayer {

namespace {
using Args = std::vector<std::string>;

struct Ctx {
    const Layout& l;
    const Instance& inst;
    std::string cli() const { return l.cliBinary(); }
    std::string last() const { return trim(readFile(join(inst.stateDir, "adb.last")).value_or("")); }  // the package `am start` launched last: input, screencap, logcat act on it
    std::string sessions() const { return join(inst.stateDir, "adb-sessions"); }
};

// shell words (an unquoted ';' is one of its own): spaces, single and double quotes, backslash (what adb's escape_arg and a user's shell produce)
Args words(const std::string& text) {
    Args out;
    std::string cur;
    bool have = false;
    char quote = 0;
    for (size_t i = 0; i < text.size(); i++) {
        char c = text[i];
        if (quote) { if (c == quote) quote = 0; else if (c == '\\' && quote == '"' && i + 1 < text.size()) cur += text[++i]; else cur += c; }
        else if (c == '\'' || c == '"') { quote = c; have = true; }
        else if (c == '\\' && i + 1 < text.size()) { cur += text[++i]; have = true; }
        else if (c == ' ' || c == '\t' || c == '\n' || c == ';') { if (have) out.push_back(cur); cur.clear(); have = false; if (c == ';') out.push_back(";"); }  // ';' is a word of its own (the end of a command)
        else { cur += c; have = true; }
    }
    if (have) out.push_back(cur);
    return out;
}

// the host path of a device path, "" when the instance has none there
std::string hostPath(const Ctx& c, const std::string& device) {
    if (device.find("/../") != std::string::npos || device.size() > 4096) return "";
    static const std::pair<const char*, int> roots[] = {{"/data/local/tmp", 0}, {"/sdcard", 1}, {"/storage/emulated/0", 1}};
    for (auto [prefix, kind] : roots) {
        size_t n = strlen(prefix);
        if (device.compare(0, n, prefix) != 0 || (device.size() > n && device[n] != '/')) continue;
        std::string base = kind == 0 ? join(c.inst.dataDir, "local/tmp") : join(c.inst.storageDir, "emulated/0");
        makeDirs(base);
        return base + device.substr(n);
    }
    return "";
}

std::string readExactly(size_t n) {  // n bytes of stdin
    std::string data(n, '\0');
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(0, data.data() + got, n - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += r;
    }
    data.resize(got);
    return data;
}

void out(const std::string& text) { fwrite(text.data(), 1, text.size(), stdout); fflush(stdout); }

int fail(const std::string& what) { out("apklayer adb: not supported: " + what + "\n"); return 127; }

// `apklayer --instance <id> <args>`: the child's stdout is ours (stdout of the stream)
int cli(const Ctx& c, const Args& args, bool replace = false) {
    Spawn s;
    s.argv = {c.cli(), "--instance", c.inst.id};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = currentEnv();
    if (replace) { fflush(stdout); execReplace(s); }
    return runAndWait(s);
}

std::string capture(const Ctx& c, const Args& args, int* status = nullptr) {
    Spawn s;
    s.argv = {c.cli(), "--instance", c.inst.id};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = currentEnv();
    return runCapture(s, status);
}

int getprop(const Ctx& c, const Args& a) {
    std::map<std::string, std::string> props;
    for (const std::string& line : split(capture(c, {"prop", "list"}), '\n')) {
        Args f = split(line, '\t');
        if (f.size() >= 2) props[f[0]] = f[1];
    }
    utsname u{};
    uname(&u);
    bool arm = !strcmp(u.machine, "aarch64");
    // the tree's own Android (docs: SDK 37) and the machine's ABI, where the property files name none
    for (auto [k, v] : std::map<std::string, std::string>{{"ro.build.version.sdk", "37"}, {"ro.build.version.release", "17"}, {"ro.product.cpu.abi", arm ? "arm64-v8a" : "x86_64"},
                                                          {"ro.product.cpu.abilist", arm ? "arm64-v8a,armeabi-v7a,armeabi" : "x86_64,x86,arm64-v8a,armeabi-v7a,armeabi"}, {"ro.build.characteristics", "default"}, {"sys.boot_completed", "1"}})
        props.emplace(k, v);
    if (!a.empty()) { out(props.count(a[0]) ? props[a[0]] + "\n" : "\n"); return 0; }
    for (auto& [k, v] : props) out("[" + k + "]: [" + v + "]\n");
    return 0;
}

int installFiles(const Ctx& c, const Args& files, bool downgrade) {
    Args a = {"install"};
    if (downgrade) a.push_back("-d");
    a.insert(a.end(), files.begin(), files.end());
    int status = cli(c, a, false);
    out(status == 0 ? "Success\n" : "Failure [INSTALL_FAILED_INTERNAL_ERROR: apklayer install exit " + std::to_string(status) + "]\n");
    return status == 0 ? 0 : 1;
}

// `pm`, `cmd package`: what `adb install` and Gradle's installDebug run
int package(const Ctx& c, Args a) {
    if (a.empty()) return fail("pm");
    std::string verb = a[0];
    Args rest(a.begin() + 1, a.end());
    bool downgrade = false;
    long size = -1;
    Args plain;
    for (size_t i = 0; i < rest.size(); i++) {
        if (rest[i] == "-d") downgrade = true;
        else if (rest[i] == "-S" && i + 1 < rest.size()) size = atol(rest[++i].c_str());
        else if (!rest[i].empty() && rest[i][0] == '-' && rest[i].size() > 1) continue;  // -r -t -g --abi X ...: apklayer's install decides
        else plain.push_back(rest[i]);
    }
    if (verb == "list" && !plain.empty() && plain[0] == "packages") {
        bool user = std::find(rest.begin(), rest.end(), "-3") != rest.end(), system = std::find(rest.begin(), rest.end(), "-s") != rest.end();
        for (const std::string& line : split(capture(c, {"list", "--tsv"}), '\n')) {
            Args f = split(line, '\t');
            if (f.size() < 7 || (user && f[6] == "1") || (system && f[6] != "1")) continue;
            if (plain.size() > 1 && f[0].find(plain[1]) == std::string::npos) continue;
            out("package:" + f[0] + "\n");
        }
        return 0;
    }
    if (verb == "install" && size >= 0) {  // streamed: `cmd package install -S <bytes>` with the APK on stdin
        std::string file = join(c.inst.stateDir, "adb-stream-" + std::to_string(getpid()) + ".apk"), data = readExactly(size);
        if ((long)data.size() != size || !writeFile(file, data)) { out("Failure [INSTALL_FAILED_INVALID_APK: short stream]\n"); return 1; }
        int status = installFiles(c, {file}, downgrade);
        unlink(file.c_str());
        return status;
    }
    if (verb == "install" && !plain.empty()) {  // `pm install <path on the device>`
        Args files;
        for (const std::string& p : plain) files.push_back(hostPath(c, p));
        if (std::find(files.begin(), files.end(), "") != files.end()) { out("Failure [INSTALL_FAILED_INVALID_URI]\n"); return 1; }
        return installFiles(c, files, downgrade);
    }
    if (verb == "install-create") {  // split APKs: a session is a directory of the parts
        std::string id = std::to_string(getpid()) + std::to_string(time(nullptr) % 1000);
        makeDirs(join(c.sessions(), id));
        if (downgrade) writeFile(join(c.sessions(), id + "/.downgrade"), "");
        out("Success: created install session [" + id + "]\n");
        return 0;
    }
    if (verb == "install-write" && plain.size() >= 2 && plain[0].find_first_not_of("0123456789") == std::string::npos && size >= 0) {
        std::string name = baseName(plain[1]), data = readExactly(size);
        if (name.empty() || name[0] == '.' || (long)data.size() != size || !writeFile(join(c.sessions(), plain[0] + "/" + name), data)) { out("Failure\n"); return 1; }
        out("Success: streamed " + std::to_string(size) + " bytes\n");
        return 0;
    }
    if ((verb == "install-commit" || verb == "install-abandon") && plain.size() == 1 && plain[0].find_first_not_of("0123456789") == std::string::npos) {
        std::string dir = join(c.sessions(), plain[0]);
        if (verb == "install-abandon") { out("Success\n"); return 0; }
        Args files;
        for (const std::string& f : listDir(dir)) if (f[0] != '.') files.push_back(join(dir, f));
        std::sort(files.begin(), files.end());
        if (files.empty()) { out("Failure [no such session]\n"); return 1; }
        int status = installFiles(c, files, exists(join(dir, ".downgrade")));
        for (const std::string& f : listDir(dir)) unlink(join(dir, f).c_str());
        rmdir(dir.c_str());
        return status;
    }
    if (verb == "uninstall" && plain.size() == 1) { int s = cli(c, {"uninstall", plain[0]}, false); out(s == 0 ? "Success\n" : "Failure [DELETE_FAILED_INTERNAL_ERROR]\n"); return s == 0 ? 0 : 1; }
    if (verb == "clear" && plain.size() == 1) { int s = cli(c, {"clear-data", plain[0]}, false); out(s == 0 ? "Success\n" : "Failed\n"); return s == 0 ? 0 : 1; }
    return fail("pm " + verb);
}

int am(const Ctx& c, const Args& a) {
    if (a.empty()) return fail("am");
    if (a[0] == "force-stop" && a.size() == 2) return cli(c, {"stop", a[1]});
    if (a[0] == "start" || a[0] == "start-activity") {
        std::string component;
        for (size_t i = 1; i + 1 < a.size(); i++) if (a[i] == "-n") component = a[i + 1];
        std::string package = component.substr(0, component.find('/'));
        if (package.empty() || package.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._") != std::string::npos) return fail("am start without -n <package>/<activity>");
        out("Starting: Intent { cmp=" + component + " }\n");
        writeFile(join(c.inst.stateDir, "adb.last"), package + "\n");
        if (fork() == 0) {  // the launcher lives as long as the app: detached from this stream
            setsid();
            int null = open("/dev/null", O_RDWR);
            dup2(null, 0); dup2(null, 1); dup2(null, 2);
            cli(c, {"run", package});
            _exit(0);
        }
        return cli(c, {"ui", "wait", package, "timeout=60000"});  // until the app shows a window
    }
    return fail("am " + a[0] + (a[0] == "instrument" ? " (instrumentation is not done)" : ""));
}

int input(const Ctx& c, Args a) {
    std::string pkg = c.last();
    if (a.empty() || pkg.empty()) { out("apklayer adb: input acts on the app `am start` launched last; none yet\n"); return 1; }
    std::string verb = a[0];
    if (verb == "tap" && a.size() == 3) return cli(c, {"ui", "tap", pkg, a[1], a[2]});
    if (verb == "swipe" && a.size() >= 5) { Args u = {"ui", "swipe", pkg}; u.insert(u.end(), a.begin() + 1, a.end()); return cli(c, u); }
    if (verb == "text" && a.size() == 2) { std::string t = a[1]; for (size_t i; (i = t.find("%s")) != std::string::npos;) t.replace(i, 2, " "); return cli(c, {"ui", "text", pkg, t}); }
    if (verb == "keyevent" && a.size() == 2) return cli(c, {"ui", "key", pkg, a[1].rfind("KEYCODE_", 0) == 0 ? a[1].substr(8) : a[1]});
    return fail("input " + verb);
}

int screencap(const Ctx& c, const Args& a) {
    std::string pkg = c.last(), device;
    for (const std::string& x : a) if (x[0] != '-') device = x;
    if (pkg.empty()) { out("apklayer adb: screencap shows the app `am start` launched last; none yet\n"); return 1; }
    std::string file = device.empty() ? join(c.inst.stateDir, "adb-shot-" + std::to_string(getpid()) + ".png") : hostPath(c, device);
    if (file.empty()) return fail("screencap " + device);
    Spawn s;  // the tool's own first line ("LOADED ...") must not land in the picture
    s.argv = {c.cli(), "--instance", c.inst.id, "screenshot", pkg, file};
    s.env = currentEnv();
    s.logFile = "/dev/null";
    if (runAndWait(s) != 0) { out("apklayer adb: no window of " + pkg + "\n"); return 1; }
    if (device.empty()) {
        std::string png = readFile(file).value_or("");
        unlink(file.c_str());
        out(png);
    }
    return 0;
}

int logcat(const Ctx& c) {
    std::string pkg = c.last(), text = pkg.empty() ? "" : readFile(appLogPath(c.inst, pkg)).value_or("");
    if (text.empty()) text = readFile(join(c.inst.stateDir, "hub.log")).value_or("");
    if (text.size() > (4u << 20)) text = text.substr(text.size() - (4u << 20));  // shortcut: the file's tail, no follow mode; upgrade if a client needs `logcat` without -d
    out(text);
    return 0;
}

// ---- sync: (adb's file transfer) ----
uint32_t le(const char* p) { uint32_t v; memcpy(&v, p, 4); return v; }
void sendSync(const std::string& id, uint32_t n, const std::string& data = "") { out(id + std::string((const char*)&n, 4) + data); }

int sync(const Ctx& c) {
    for (;;) {
        std::string head = readExactly(8);
        if (head.size() < 8) return 0;
        std::string id = head.substr(0, 4);
        uint32_t len = le(head.data() + 4);
        if (id == "QUIT") return 0;
        if (len > 1024 * 1024) return 1;
        std::string arg = readExactly(len);
        if (id == "STAT") {
            struct stat st {};
            std::string path = hostPath(c, arg);
            uint32_t v[3] = {0, 0, 0};
            if (!path.empty() && stat(path.c_str(), &st) == 0) { v[0] = st.st_mode; v[1] = st.st_size; v[2] = st.st_mtime; }
            out("STAT" + std::string((const char*)v, 12));
        } else if (id == "LIST") {
            std::string path = hostPath(c, arg);
            for (const std::string& name : path.empty() ? Args{} : listDir(path)) {
                struct stat st {};
                if (stat(join(path, name).c_str(), &st) != 0) continue;
                uint32_t v[4] = {uint32_t(st.st_mode), uint32_t(st.st_size), uint32_t(st.st_mtime), uint32_t(name.size())};
                out("DENT" + std::string((const char*)v, 16) + name);
            }
            uint32_t z[4] = {};
            out("DONE" + std::string((const char*)z, 16));
        } else if (id == "RECV") {
            std::string path = hostPath(c, arg);
            int fd = path.empty() ? -1 : open(path.c_str(), O_RDONLY);
            if (fd < 0) { sendSync("FAIL", 12, "No such file"); continue; }
            char buf[64 * 1024];
            for (ssize_t n; (n = read(fd, buf, sizeof buf)) > 0;) sendSync("DATA", n, std::string(buf, n));
            close(fd);
            sendSync("DONE", 0);
        } else if (id == "SEND") {  // "<path>,<mode>", then DATA chunks, then DONE <mtime>
            std::string path = hostPath(c, arg.substr(0, arg.rfind(',')));
            int mode = atoi(arg.substr(arg.rfind(',') + 1).c_str()) & 0777;
            int fd = path.empty() ? -1 : open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode ? mode : 0644);
            bool failed = fd < 0;
            for (;;) {
                std::string h = readExactly(8);
                if (h.size() < 8) return 0;
                uint32_t n = le(h.data() + 4);
                if (h.compare(0, 4, "DONE") == 0) break;
                if (h.compare(0, 4, "DATA") != 0 || n > 1024 * 1024) return 1;
                std::string chunk = readExactly(n);
                if (!failed && write(fd, chunk.data(), chunk.size()) != (ssize_t)chunk.size()) failed = true;
            }
            if (fd >= 0) close(fd);
            if (failed) sendSync("FAIL", 12, "cannot write");
            else sendSync("OKAY", 0);
        } else return 1;
    }
}
int one(const Ctx& c, Args a) {
    if (!a.empty() && a[0] == "exec") a.erase(a.begin());  // `export ANDROID_LOG_TAGS=...; exec logcat` is what `adb logcat` sends
    if (a.empty()) return 0;
    Args rest(a.begin() + 1, a.end());
    const std::string& cmd = a[0];
    if (cmd == "export" || cmd == "true" || cmd == ":") return 0;
    if (cmd == "getprop") return getprop(c, rest);
    if (cmd == "pm") return package(c, rest);
    if (cmd == "cmd" && !rest.empty() && rest[0] == "package") return package(c, Args(rest.begin() + 1, rest.end()));
    if (cmd == "am") return am(c, rest);
    if (cmd == "input") return input(c, rest);
    if (cmd == "screencap") return screencap(c, rest);
    if (cmd == "logcat") return logcat(c);
    if (cmd == "echo") { std::string t; for (const std::string& w : rest) t += (t.empty() ? "" : " ") + w; out(t + "\n"); return 0; }
    if (cmd == "rm") {  // what `adb install` runs after a push install: files of the mapped directories
        int status = 0;
        for (const std::string& p : rest) if (p[0] != '-') { std::string h = hostPath(c, p); struct stat st {}; if (h.empty() || lstat(h.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || unlink(h.c_str()) != 0) status = 1; }
        return status;
    }
    return fail(cmd);
}
}  // namespace

int adbService(const Layout& l, const Instance& inst, const std::string& service) {
    Ctx c{l, inst};
    if (service == "sync:") return sync(c);
    Args a = words(service.substr(service.find(':') + 1)), segment;
    if (a.empty()) { out("apklayer adb: an interactive shell is not supported; give a command\n"); return 1; }
    int status = 0;
    a.push_back(";");
    for (const std::string& w : a) {
        if (w != ";") { segment.push_back(w); continue; }
        status = one(c, segment);
        segment.clear();
    }
    return status;
}

}  // namespace apklayer
