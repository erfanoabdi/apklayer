// What the adb endpoint's files share (cli/adb.cpp the protocol, adb_services.cpp the shell commands, adb_system.cpp getprop/logcat/dumpsys/settings/wm,
// adb_relay.cpp tcp:/localabstract:/jdwp: streams, adb_instrument.cpp `am instrument`). Everything here runs in the forked child of one adb stream:
// stdin and stdout are the stream (stderr too, or a pipe of its own in a shell_v2 stream).
#pragma once

#include "adb.h"
#include "stack.h"
#include "util.h"

#include <string>
#include <vector>

namespace apklayer::adbsvc {

using Args = std::vector<std::string>;

struct Ctx {
    const Layout& l;
    const Instance& inst;
    std::string cli() const { return l.cliBinary(); }
    std::string last() const { return trim(readFile(join(inst.stateDir, "adb.last")).value_or("")); }  // the package `am start` launched last: input, screencap, logcat act on it
    std::string sessions() const { return join(inst.stateDir, "adb-sessions"); }
};

void out(const std::string& text);  // stdout of the stream
void err(const std::string& text);  // its stderr (the same bytes as stdout in a legacy shell stream)
int fail(const std::string& what);  // "not supported" on stderr, exit 127
int cli(const Ctx& c, const Args& args, bool replace = false);  // `apklayer --instance <id> <args>`; the child's stdout is the stream
std::string capture(const Ctx& c, const Args& args, int* status = nullptr);
std::string hostPath(const Ctx& c, const std::string& device);  // "" when the instance has none there
std::string readExactly(size_t n);  // n bytes of stdin
Args words(const std::string& text);
// a running window JVM of the package: its pid and the instance's log of it (0: none)
int runningPid(const Ctx& c, const std::string& package);

// adb_system.cpp
int getprop(const Ctx& c, const Args& a);
int logcat(const Ctx& c, const Args& a);
int dumpsys(const Ctx& c, const Args& a);
int settings(const Ctx& c, const Args& a);
int wm(const Ctx& c, const Args& a);

// adb_relay.cpp: a stream that is a socket: `tcp:<port>`, `localabstract:<name>`, `localfilesystem:<path>`, `jdwp:<pid>` (the JVM's debug port), and
// the lists `jdwp` (the pids now) and `track-jdwp` (the pids, again at every change)
bool isRelayService(const std::string& service);
int relay(const Ctx& c, const std::string& service);
// the JDWP port of a launch's JVM (-agentlib:jdwp ... address=127.0.0.1:0 printed it into the app's log), 0: none
int jdwpPort(const Ctx& c, int pid);
std::vector<int> jdwpPids(const Ctx& c);
// the JVM options an `am start` of a debuggable launch adds (APKLAYER_JOPTS)
const char* jdwpOption();

// adb_instrument.cpp: `am instrument [-w] [-r] [-e KEY VALUE]... <test package>/<runner>`
int instrument(const Ctx& c, const Args& a);

}  // namespace apklayer::adbsvc
