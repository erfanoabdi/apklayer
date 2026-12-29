// Small POSIX helpers shared by the apklayer tool: files, paths, processes, hashing. No dependencies beyond libc.
#pragma once

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace apklayer {

using Env = std::map<std::string, std::string>;

[[noreturn]] void die(const std::string& message, int code = 1);
void notifyDesktop(const std::string& title, const std::string& message);
extern bool dieNotifies;  // no terminal to read die()'s line (an .apk opened from the desktop): it is a notification too

std::string join(const std::string& dir, const std::string& name);
std::string homeDir();
std::string getenvOr(const char* name, const std::string& fallback);
bool exists(const std::string& path);
bool isDir(const std::string& path);
bool isExecutable(const std::string& path);
std::string realPath(const std::string& path);
std::string dirName(const std::string& path);
std::string baseName(const std::string& path);
void makeDirs(const std::string& path);
void removeTree(const std::string& path);
std::optional<std::string> readFile(const std::string& path);
bool writeFile(const std::string& path, const std::string& content);
// writes only when the content differs, through a temporary renamed into place (made in the parent of its directory): readers (other processes starting) never see it empty or half written
bool updateFile(const std::string& path, const std::string& content);
std::vector<std::string> listDir(const std::string& path);
std::vector<std::string> split(const std::string& text, char separator);
std::string trim(const std::string& text);

// key=value files (info.properties, the config file)
std::string property(const std::string& file, const std::string& key);

std::string sha256File(const std::string& path);
std::string sha256Text(const std::string& text);

struct Spawn {
    std::vector<std::string> argv;
    Env env;                       // the complete environment of the child
    std::string cwd;               // empty: inherit
    std::string logFile;           // stdout and stderr go here (appended); empty: inherit
    bool newSession = false;       // setsid(): the child leads its own process group
    bool detach = false;           // double fork: nobody waits for it
    bool dieWithParent = false;    // PR_SET_PDEATHSIG SIGTERM: a helper the caller waits on ends when the caller is killed
    std::string unit;              // non-empty: in a transient systemd user scope of its own, "<unit>-<pid>.scope" (cli/unit.h)
    bool displayPath = false;      // a process every frame passes (shell, binderd, SurfaceFlinger, composer, a launch's window sink): a short
                                   // scheduler slice (displaySliceUs), inherited by all its threads
    bool audioPath = false;        // a process every audio period passes (the audio HAL with the host backend, audioserver's mixer threads): a short
                                   // scheduler slice (audioSliceUs), inherited by all its threads
    bool blockSigpipe = false;     // an app JVM: SIGPIPE blocked in all its threads, as ART blocks it (Runtime::BlockSignals): a write to a closed pipe
                                   // fails with EPIPE and never runs an app's handler (HotSpot chains SIGPIPE to it: Unity's then faulted)
};

// The EEVDF slice of the display path's processes in microseconds (APKLAYER_DISPLAY_SLICE_US, default 100; 0: the kernel's default).
int displaySliceUs();
// The same for the audio path's processes (APKLAYER_AUDIO_SLICE_US, default 100; 0: the kernel's default).
int audioSliceUs();
// Starts a process; returns its pid. The caller owns waiting for it (not for a detached one: init reaps it).
int spawn(const Spawn& spec);
// Replaces this process by the command (no return): the launcher's pid is then the program's.
[[noreturn]] void execReplace(const Spawn& spec);
// Runs to completion; returns the exit status (128+signal when killed).
int runAndWait(const Spawn& spec);
// Runs and returns what it printed on stdout.
std::string runCapture(const Spawn& spec, int* status = nullptr);
// pidfd for a child: readable when it exits (no polling).
int pidfdOpen(int pid);

char** toEnvp(const Env& env, std::vector<std::string>& storage, std::vector<char*>& pointers);
Env currentEnv();

// APKLAYER_RUNTIME_DEBUG: "[apklayer] t=<CLOCK_MONOTONIC ms> <step>" on stderr (the start-up timeline; the JVM prints the same with -Dapklayer.perf=true)
void trace(const std::string& step);

}  // namespace apklayer
