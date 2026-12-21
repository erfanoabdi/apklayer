// `apklayer ui <command> <package> [arguments...]`: the app's windows as uiautomator XML, finding nodes, taps, swipes, keys and text, for CI jobs
// and scripts. The hub's binder dump carries it (servicetool dump apklayer.instance ui <package> <command>...: an answer of any length, no tool
// of its own), the hub hands it to the app's window process (HubUi, HostUiAutomation). Coordinates are the app's pixels, the dump's bounds.
#include "ui.h"
#include "env.h"
#include "run.h"
#include "util.h"
#include <cstdio>

namespace apklayer {

namespace {

int usage() {
    fprintf(stderr,
            "usage: apklayer ui <command> <package> [arguments]\n"
            "  dump <package> [-o FILE]            the app's windows as uiautomator XML (bounds in app pixels)\n"
            "  find <package> SELECTOR...          every matching node: bounds, center, class, id, text\n"
            "  tap|longtap <package> X Y | SELECTOR...  a finger tap (long: 800 ms) at the point or the first match's center\n"
            "  swipe <package> X1 Y1 X2 Y2 [MS]    a finger drag (default 300 ms)\n"
            "  text <package> STRING              typed into the focused text field, as an input method commits it\n"
            "  key <package> CODE|NAME            a key press (BACK, ENTER, TAB, DPAD_DOWN, 66...)\n"
            "  back <package>                     the Back key\n"
            "  act <package> X Y NAME [ARGS]      an accessibility action on the view at X Y: select S E, insert POS TEXT, delete S E, settext TEXT, value N, reveal, focus, scrollf, scrollb\n"
            "  watch <package> [HASH]              the dump when it differs from the one with that hash (first line), at most 4 s, else \"unchanged\"\n"
            "  wait <package> [timeout=MS] [SELECTOR...]  until a node matches (default 10000 ms; no selector: until the app shows a window)\n"
            "  gone <package> [timeout=MS] SELECTOR...    until no node matches\n"
            "SELECTOR: KEY=VALUE terms that all hold: text= desc= (exact), text~= desc~= (contains, any case), text/= desc/= (regular expression),\n"
            "id= (pkg:id/name or name), class= (full or simple name), clickable= checked= enabled= selected= focused= scrollable= (true|false),\n"
            "index= (the n-th match, from 0, frontmost window first). Exit status 0 done, 1 failed (the reason on stderr).\n");
    return 2;
}

}  // namespace

int uiCommand(const Layout& l, const Instance& inst, std::vector<std::string> args) {
    if (args.size() < 2) return usage();
    std::string command = args[0], package = args[1], out;
    std::vector<std::string> rest(args.begin() + 2, args.end());
    if (command == "dump" && rest.size() == 2 && rest[0] == "-o") { out = rest[1]; rest.clear(); }
    static const char* known[] = {"dump", "find", "tap", "longtap", "swipe", "text", "key", "back", "wait", "gone", "act", "watch"};
    bool ok = false;
    for (const char* k : known) ok |= command == k;
    if (!ok || (command == "dump" && !rest.empty())) return usage();
    if (command == "wait") {
        if (waitHub(l, inst) != 0) { fprintf(stderr, "apklayer: the instance hub of %s did not start\n", inst.id.c_str()); return 1; }  // `run` may still start it
    } else if (package.find('#') == std::string::npos && windowLaunch(l, inst, package).empty()) {  // "pkg#process": a window process the hub started (Play services' sign-in screens, no `run` record): the hub's own lookup answers
        fprintf(stderr, "apklayer: %s shows no window in instance %s (apklayer run %s)\n", package.c_str(), inst.id.c_str(), package.c_str());
        return 1;
    }
    NativeEnv ne = nativeEnv(l, inst);
    Spawn call;
    call.argv = {l.btload(), l.androidLibs, "libapklayer_servicetool.so", "--main", "dump", "apklayer.instance", "ui", package, command};
    call.argv.insert(call.argv.end(), rest.begin(), rest.end());
    call.env = ne.env;
    int status = 0;
    std::string answer = runCapture(call, &status);
    // btload's own first line (it prints the library it loaded before the tool's output) is not part of the answer
    if (answer.rfind("LOADED ", 0) == 0) answer.erase(0, answer.find('\n') == std::string::npos ? answer.size() : answer.find('\n') + 1);
    // an answer's failure is its line "ERROR: <reason>" (HubUi, HostUiAutomation)
    size_t error = answer.rfind("ERROR: ", 0) == 0 ? 0 : answer.find("\nERROR: ");
    if (error != std::string::npos) {
        std::string reason = answer.substr(error == 0 ? 7 : error + 8);
        fprintf(stderr, "apklayer ui %s: %s%s", command.c_str(), reason.c_str(), reason.empty() || reason.back() != '\n' ? "\n" : "");
        return 1;
    }
    if (status != 0 || answer.empty()) {
        fprintf(stderr, "apklayer ui %s: no answer from the instance hub (status %d)\n", command.c_str(), status);
        return 1;
    }
    if (!out.empty()) {
        if (!writeFile(out, answer)) { fprintf(stderr, "apklayer: cannot write %s\n", out.c_str()); return 1; }
        return 0;
    }
    fwrite(answer.data(), 1, answer.size(), stdout);
    return 0;
}

}  // namespace apklayer
