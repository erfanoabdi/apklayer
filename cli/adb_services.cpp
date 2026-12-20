// What an adb client asks of a device, answered with the instance's own commands (shell:/exec: command lines, sync:). Runs in the forked child of one
// adb stream (cli/adb.cpp): stdin and stdout are the stream. No Android shell: a known command line becomes an `apklayer` command (install, run, stop,
// ui, screenshot, logs, prop, list), anything else is refused with "not supported" (exit 127). Device paths: /data/local/tmp is the instance's data
// dir, /sdcard and /storage/emulated/0 its emulated storage; any other path is not reachable. The table is in docs/UI-AUTOMATION.md.
#include "adb_internal.h"
#include "logs.h"

#include <algorithm>
#include <cstring>
#include <cstdint>
#include <ctime>
#include <map>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace apklayer::adbsvc {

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

std::string readExactly(size_t n) {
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
void err(const std::string& text) { fwrite(text.data(), 1, text.size(), stderr); fflush(stderr); }

int fail(const std::string& what) { err("apklayer adb: not supported: " + what + "\n"); return 127; }

int runningPid(const Ctx& c, const std::string& package) {  // the run.<launcher> records: JVM pid, display pid, process name
    for (const std::string& f : listDir(c.inst.stateDir)) {
        if (f.rfind("run.", 0) != 0) continue;
        std::vector<std::string> l = split(readFile(join(c.inst.stateDir, f)).value_or(""), '\n');
        int pid = l.empty() ? 0 : atoi(l[0].c_str());
        if (pid > 0 && alive(pid) && readFile("/proc/" + std::to_string(pid) + "/cmdline").value_or("").find("-Dapklayer.package=" + package) != std::string::npos) return pid;
    }
    return 0;
}

// `apklayer --instance <id> <args>`: the child's stdout is ours (stdout of the stream)
int cli(const Ctx& c, const Args& args, bool replace) {
    Spawn s;
    s.argv = {c.cli(), "--instance", c.inst.id};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = currentEnv();
    if (replace) { fflush(stdout); execReplace(s); }
    return runAndWait(s);
}

std::string capture(const Ctx& c, const Args& args, int* status) {
    Spawn s;
    s.argv = {c.cli(), "--instance", c.inst.id};
    s.argv.insert(s.argv.end(), args.begin(), args.end());
    s.env = currentEnv();
    return runCapture(s, status);
}

namespace {
int installFiles(const Ctx& c, const Args& files, bool downgrade) {
    Args a = {"install"};
    if (downgrade) a.push_back("-d");
    a.insert(a.end(), files.begin(), files.end());
    // the converter's runtime chatter is not for adb install, which reads the answer's first word: it goes to a file
    Spawn sp;
    sp.argv = {c.cli(), "--instance", c.inst.id};
    sp.argv.insert(sp.argv.end(), a.begin(), a.end());
    sp.env = currentEnv();
    sp.logFile = join(c.inst.stateDir, "adb-install-" + std::to_string(getpid()) + ".log");
    int status = runAndWait(sp);
    std::string text = trim(readFile(sp.logFile).value_or(""));
    unlink(sp.logFile.c_str());
    std::string last = text.substr(text.rfind('\n') == std::string::npos ? 0 : text.rfind('\n') + 1);
    out(status == 0 ? "Success\n" : "Failure [INSTALL_FAILED_INTERNAL_ERROR: apklayer install exit " + std::to_string(status) + ": " + last + "]\n");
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
            if (getenv("APKLAYER_ADB_JDWP") == nullptr || strcmp(getenv("APKLAYER_ADB_JDWP"), "0") != 0)  // a debugger can attach (adb jdwp, jdwp:<pid>)
                setenv("APKLAYER_JOPTS", (std::string(getenv("APKLAYER_JOPTS") ? getenv("APKLAYER_JOPTS") : "") + " " + jdwpOption()).c_str(), 1);
            cli(c, {"run", package});
            _exit(0);
        }
        return cli(c, {"ui", "wait", package, "timeout=60000"});  // until the app shows a window
    }
    if (a[0] == "instrument") return instrument(c, Args(a.begin() + 1, a.end()));
    return fail("am " + a[0]);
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
    if (cmd == "exit") return rest.empty() ? 0 : atoi(rest[0].c_str());
    if (cmd == "false") return 1;
    if (cmd == "getprop") return getprop(c, rest);
    if (cmd == "pm") return package(c, rest);
    if (cmd == "cmd" && !rest.empty() && rest[0] == "settings") return settings(c, Args(rest.begin() + 1, rest.end()));
    if (cmd == "cmd" && !rest.empty() && rest[0] == "package") return package(c, Args(rest.begin() + 1, rest.end()));
    if (cmd == "am") return am(c, rest);
    if (cmd == "input") return input(c, rest);
    if (cmd == "screencap") return screencap(c, rest);
    if (cmd == "logcat") return logcat(c, rest);
    if (cmd == "dumpsys") return dumpsys(c, rest);
    if (cmd == "settings") return settings(c, rest);
    if (cmd == "wm") return wm(c, rest);
    if (cmd == "echo") { std::string t; for (const std::string& w : rest) t += (t.empty() ? "" : " ") + w; out(t + "\n"); return 0; }
    if (cmd == "rm") {  // what `adb install` runs after a push install: files of the mapped directories
        int status = 0;
        for (const std::string& p : rest) if (p[0] != '-') { std::string h = hostPath(c, p); struct stat st {}; if (h.empty() || lstat(h.c_str(), &st) != 0 || !S_ISREG(st.st_mode) || unlink(h.c_str()) != 0) status = 1; }
        return status;
    }
    return fail(cmd);
}

// one command line: words, `;` ends a command; the last status
int runLine(const Ctx& c, const std::string& line) {
    Args a = words(line), segment;
    int status = 0;
    a.push_back(";");
    for (const std::string& w : a) {
        if (w != ";") { segment.push_back(w); continue; }
        status = one(c, segment);
        segment.clear();
    }
    return status;
}

// no command: a small shell over the same table (a pty gives the echo and line editing: the prompt only there)
int interactive(const Ctx& c) {
    bool tty = isatty(0);
    int status = 0;
    char buf[8192];
    for (;;) {
        if (tty) out("apklayer:/ $ ");
        if (!fgets(buf, sizeof buf, stdin)) return status;
        std::string line = trim(buf);
        if (line == "exit" || line.rfind("exit ", 0) == 0) return line.size() > 5 ? atoi(line.c_str() + 5) : status;
        if (line == "logout") return status;
        status = runLine(c, line);
    }
}
}  // namespace

int adbService(const Layout& l, const Instance& inst, const std::string& service) {
    Ctx c{l, inst};
    if (service == "sync:") return sync(c);
    if (isRelayService(service)) return relay(c, service);
    std::string text = service.substr(service.find(':') + 1);
    return trim(text).empty() ? interactive(c) : runLine(c, text);
}

}  // namespace apklayer::adbsvc

namespace apklayer {
int adbService(const Layout& l, const Instance& inst, const std::string& service) { return adbsvc::adbService(l, inst, service); }
}  // namespace apklayer
