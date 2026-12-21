// `am instrument [-w] [-r] [-e KEY VALUE]... <test package>/<runner>`: the target package (the test package's <instrumentation android:targetPackage>, recorded
// at install as info.properties "instrumentation") is stopped, then started as a JVM with the runner loaded into it instead of its launcher
// (runtime: HostInstrumentation). The runner's sendStatus/finish write what Android's `am` prints into a file (-Dapklayer.instrumentout), which this
// stream copies to the client as it grows, until the INSTRUMENTATION_CODE line (or the JVM ends: Android's "Process crashed.").
#include "adb_internal.h"
#include "apps.h"

#include <cstring>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

namespace apklayer::adbsvc {

int instrument(const Ctx& c, const Args& a) {
    bool wait = false, raw = false;
    std::string component, argsText;
    for (size_t i = 0; i < a.size(); i++) {
        const std::string& x = a[i];
        if (x == "-w") wait = true;
        else if (x == "-r") raw = true;
        else if ((x == "-e" || x == "--es" || x == "--ei" || x == "--ez" || x == "--el" || x == "--ef" || x == "--ed") && i + 2 < a.size()) { argsText += a[i + 1] + "\t" + a[i + 2] + "\n"; i += 2; }
        else if ((x == "-p" || x == "--user" || x == "-f" || x == "--abi") && i + 1 < a.size()) i++;
        else if (!x.empty() && x[0] == '-') continue;  // --no-window-animation, --no-hidden-api-checks, -m, -i ...
        else component = x;
    }
    size_t slash = component.find('/');
    if (slash == std::string::npos) { err("INSTRUMENTATION_FAILED: " + component + "\n"); return 1; }
    std::string test = component.substr(0, slash), runner = component.substr(slash + 1);
    std::string dir = appDir(c.l, test), info = join(dir, "info.properties");
    if (!exists(info)) { err("INSTRUMENTATION_FAILED: " + component + "\n"); out("INSTRUMENTATION_STATUS: Error=Unable to find instrumentation info for: ComponentInfo{" + component + "}\nINSTRUMENTATION_STATUS_CODE: -1\n"); return 1; }
    if (runner.rfind('.', 0) == 0) runner = test + runner;
    std::string target;  // "<runner class>;<target package>" per instrumentation
    for (const std::string& pair : split(property(info, "instrumentation"), ',')) {
        Args f = split(pair, ';');
        if (f.size() == 2 && (f[0] == runner || f[0] == component.substr(slash + 1))) target = f[1];
    }
    if (target.empty()) target = test.size() > 5 && test.compare(test.size() - 5, 5, ".test") == 0 ? test.substr(0, test.size() - 5) : test;
    std::string id = std::to_string(getpid()), argsFile = join(c.inst.stateDir, "adb-instr-" + id + ".args"), outFile = join(c.inst.stateDir, "adb-instr-" + id + ".out");
    writeFile(argsFile, argsText);
    writeFile(outFile, "");
    capture(c, {"stop", target});  // as `am instrument` does: the target's process starts again with the instrumentation
    pid_t launcher = fork();
    if (launcher == 0) {
        setsid();
        int null = open("/dev/null", O_RDWR);
        dup2(null, 0); dup2(null, 1); dup2(null, 2);
        std::string opts = std::string(getenv("APKLAYER_JOPTS") ? getenv("APKLAYER_JOPTS") : "") + " " + jdwpOption() + " -Dapklayer.instrument=" + test + "/" + runner +
                           " -Dapklayer.instrumentargs=" + argsFile + " -Dapklayer.instrumentout=" + outFile + " -Dapklayer.instrumentraw=" + (raw ? "true" : "false");
        setenv("APKLAYER_JOPTS", opts.c_str(), 1);
        cli(c, {"run", target});
        _exit(0);
    }
    if (!wait) return 0;
    size_t offset = 0;
    bool done = false;
    for (int idle = 0; !done; idle++) {
        std::string text = readFile(outFile).value_or("");
        if (text.size() > offset) { out(text.substr(offset)); offset = text.size(); idle = 0; }
        if (exists(outFile + ".done")) {  // the runner finished: what it wrote last is read once more
            std::string rest = readFile(outFile).value_or("");
            if (rest.size() > offset) out(rest.substr(offset));
            done = true;
            break;
        }
        int status;
        if (waitpid(launcher, &status, WNOHANG) == launcher) {  // the JVM ended without the runner finishing
            std::string more = readFile(outFile).value_or("");
            if (more.size() > offset) { out(more.substr(offset)); offset = more.size(); }
            if (!exists(outFile + ".done")) out("INSTRUMENTATION_RESULT: shortMsg=Process crashed.\nINSTRUMENTATION_CODE: 0\n");
            break;
        }
        usleep(100 * 1000);
    }
    capture(c, {"stop", target});
    kill(launcher, SIGTERM);
    unlink((outFile + ".done").c_str());
    unlink(argsFile.c_str());
    unlink(outFile.c_str());
    return 0;
}

}  // namespace apklayer::adbsvc
