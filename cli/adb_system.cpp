// The adb shell's system commands over the instance's real state: getprop (the property store), logcat (the app's log file, followed), dumpsys (the
// services' own dump(): what dumpsys is, through servicetool), settings (the hub's Settings provider: HubAdb), wm (the shell's display).
#include "adb_internal.h"
#include "apps.h"
#include "env.h"
#include "logs.h"
#include "run.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <unistd.h>

namespace apklayer::adbsvc {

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

// logcat: the app `am start` launched last (else the hub's log). -d / -t N print what is there and end; -c ends; else the file is followed until the stream closes.
int logcat(const Ctx& c, const Args& a) {
    bool dump = false;
    long lines = 0;
    for (size_t i = 0; i < a.size(); i++) {
        if (a[i] == "-c" || a[i] == "-g" || a[i] == "-S") return 0;
        if (a[i] == "-d") dump = true;
        else if ((a[i] == "-t" || a[i] == "-T") && i + 1 < a.size()) { dump = dump || a[i] == "-t"; lines = atol(a[++i].c_str()); }
        else if ((a[i] == "-b" || a[i] == "-v" || a[i] == "-f" || a[i] == "-n" || a[i] == "-r") && i + 1 < a.size()) i++;
    }
    std::string pkg = c.last(), path = pkg.empty() ? "" : appLogPath(c.inst, pkg);
    if (path.empty() || !exists(path)) path = join(c.inst.stateDir, "hub.log");
    std::string text = readFile(path).value_or("");
    off_t offset = (off_t)text.size();
    size_t at = text.size() > (4u << 20) ? text.size() - (4u << 20) : 0;  // shortcut: the file's last 4 MB
    text = text.substr(at);
    if (lines > 0) {
        size_t cut = text.size();
        for (long n = 0; n <= lines && cut > 0; n++) cut = text.rfind('\n', cut - 1) == std::string::npos ? 0 : text.rfind('\n', cut - 1);
        if (cut > 0) text = text.substr(cut + 1);
    }
    out(text);
    if (dump) return 0;
    for (;;) {  // follow: what the file gained (a new launch's log is a new file: the stream reopens it)
        struct stat st {};
        if (stat(path.c_str(), &st) == 0) {
            if (st.st_size < offset) offset = 0;
            if (st.st_size > offset) {
                std::string all = readFile(path).value_or("");
                if ((off_t)all.size() > offset) { out(all.substr(offset)); offset = all.size(); }
            }
        }
        usleep(200 * 1000);
    }
}

namespace {
// `servicetool <args>` in the instance's environment: the answer (btload's own first line removed) and the status
std::string servicetool(const Ctx& c, const Args& args, int* status) {
    NativeEnv ne = nativeEnv(c.l, c.inst);
    Spawn call;
    call.argv = {"/bin/sh", "-c", "exec \"$@\" 2>/dev/null", "sh", c.l.btload(), c.l.androidLibs, "libapklayer_servicetool.so", "--main"};  // the runtime's own stderr lines are not the answer
    call.argv.insert(call.argv.end(), args.begin(), args.end());
    call.env = ne.env;
    std::string answer = runCapture(call, status);
    std::string kept;  // btload's "LOADED ..." line and the runtime's "[log N] ..." lines are not the answer
    for (const std::string& line : split(answer, '\n'))
        if (line.rfind("LOADED ", 0) != 0 && line.rfind("[log ", 0) != 0 && !(line.empty() && kept.empty())) kept += line + "\n";
    while (kept.size() > 1 && kept.compare(kept.size() - 2, 2, "\n\n") == 0) kept.pop_back();
    return kept;
}
}  // namespace

int dumpsys(const Ctx& c, const Args& a) {
    int status = 0;
    if (a.empty() || a[0] == "-l") {
        std::string list = servicetool(c, {"list"}, &status);
        out("Currently running services:\n");
        for (const std::string& line : split(list, '\n')) if (!line.empty()) out("  " + line + "\n");
        return 0;
    }
    std::string name = a[0], pkg = c.last();
    if (name == "package" && a.size() >= 2) {
        std::string dir = appDir(c.l, a[1]), info = join(dir, "info.properties");
        if (!exists(info)) { out("Unable to find package: " + a[1] + "\n"); return 0; }
        out("Packages:\n  Package [" + a[1] + "] (" + a[1] + "):\n    userId=" + property(info, "uid") + "\n    versionCode=" + property(info, "versionCode") + " targetSdk=" +
            property(info, "targetSdk") + "\n    versionName=" + property(info, "versionName") + "\n    codePath=" + dir + "\n");
        return 0;
    }
    if (name == "window" || name == "activity") {  // the running window JVM of the package `am start` launched last
        std::string component = pkg.empty() ? "" : pkg + "/" + property(join(appDir(c.l, pkg), "info.properties"), "launcher");
        bool up = !pkg.empty() && runningPid(c, pkg) > 0;
        if (name == "window") out("WINDOW MANAGER WINDOWS (dumpsys window windows)\n  mCurrentFocus=" + (up ? "Window{apklayer u0 " + component + "}" : std::string("null")) + "\n  mFocusedApp=" + (up ? "ActivityRecord{apklayer u0 " + component + " t1}" : std::string("null")) + "\n");
        else out("ACTIVITY MANAGER ACTIVITIES (dumpsys activity activities)\n  mResumedActivity: " + (up ? "ActivityRecord{apklayer u0 " + component + " t1}" : std::string("null")) + "\n");
        return 0;
    }
    std::string check = servicetool(c, {"check", name}, &status);
    if (status != 0) { out("Can't find service: " + name + "\n"); return 0; }
    Args dump = {"dump", name};
    dump.insert(dump.end(), a.begin() + 1, a.end());
    out(servicetool(c, dump, &status));
    return 0;
}

// settings get|put|delete|list <global|secure|system> ...: the hub answers (HubAdb), whose Settings provider the apps' Settings.* read
int settings(const Ctx& c, const Args& a) {
    if (a.empty()) return fail("settings");
    int status = 0;
    waitHub(c.l, c.inst);  // the hub answers
    Args call = {"dump", "apklayer.instance", "settings"};
    call.insert(call.end(), a.begin(), a.end());
    std::string answer = servicetool(c, call, &status);
    if (answer.rfind("ERROR: ", 0) == 0) { err(answer.substr(7)); return 1; }
    out(answer);
    return 0;
}

int wm(const Ctx& c, const Args& a) {
    int width = 0, height = 0, density = 0;
    Spawn q;
    q.argv = {c.l.shellBinary(), "--display-info"};
    q.env = currentEnv();
    std::string info = runCapture(q, nullptr);
    sscanf(info.c_str(), "density %d", &density);
    if (size_t at = info.find("output "); at != std::string::npos) sscanf(info.c_str() + at, "output %dx%d", &width, &height);
    if (width <= 0) { width = 1920; height = 1080; }
    if (density <= 0) density = 160;
    if (a.empty() || a[0] == "size") { out("Physical size: " + std::to_string(width) + "x" + std::to_string(height) + "\n"); return 0; }
    if (a[0] == "density") { out("Physical density: " + std::to_string(density) + "\n"); return 0; }
    return fail("wm " + a[0]);
}

}  // namespace apklayer::adbsvc
