// An instance's Android services (servicemanager, HALs, SurfaceFlinger, media, audio) as host processes, supervised by a daemon.
#pragma once

#include "env.h"

namespace apklayer {

// The device ABIs are those of this machine's CPU: apps run the code of that ABI (install extracts lib/<kAbi>, ro.product.cpu.abilist*).
// kBridgeAbi: the ABI of apps that have no library of kAbi and run through a native bridge, when it is staged (kBridgeLib among the Android libraries).
#if defined(__x86_64__)
inline constexpr const char* kAbi = "x86_64";
inline constexpr const char* kAbi32 = "";
inline constexpr const char* kBridgeAbi = "arm64-v8a";
inline constexpr const char* kBridgeIsa = "arm64";
inline constexpr const char* kBridgeLib = "libberberis_arm64.so";
#else
inline constexpr const char* kAbi = "arm64-v8a";
inline constexpr const char* kAbi32 = "armeabi-v7a,armeabi";
inline constexpr const char* kBridgeAbi = "";
inline constexpr const char* kBridgeIsa = "";
inline constexpr const char* kBridgeLib = "";
#endif

// Makes sure the instance's stack is up and ready (starts the daemon on demand). Returns false with a message on failure.
// loaded: returns once its property store is complete and its services are starting (apklayer.stack.loaded): a cold start's JVM boots beside
// them and is let through to its first binder call after awaitStackReady (cli/run.cpp, Main.awaitStack).
bool ensureStack(const Layout& layout, const Instance& instance, bool loaded = false);
// The services are up (apklayer.stack.ready=1); awaitStackReady blocks until they are (false, with a message, when the stack ended first).
bool stackReady(const Layout& layout, const NativeEnv& env);
bool awaitStackReady(const Layout& layout, const Instance& instance, const NativeEnv& env);
// The daemon body (`apklayer stack-daemon <id>`): starts the services, signals readiness, ends as soon as one exits.
// With `tool` (a staged library and its arguments) the daemon also runs that tool, as the test harness does: it ends when the tool does.
int runStackDaemon(const Layout& layout, const Instance& instance, const std::vector<std::string>& tool = {});
// Runs one staged library (btload ... --main args) in the instance's environment, in the foreground.
int execTool(const Layout& layout, const Instance& instance, const std::vector<std::string>& args);
// Stops the instance's stack (its daemon stops its own services) and ends every process of the instance, also those started meanwhile (cli/stop.cpp).
void stopStack(const Layout& layout, const Instance& instance);
// The pid of the session's window shell (0: none), and its end unless another instance's stack still runs (the shell serves them all).
int shellPid(const Layout& layout);
void endShellUnlessShared(const Layout& layout, const std::string& leaving);
// The instance's property store (Android's readiness mechanism): set a property, or block until it has a value (false if deathPidfd became readable first).
void setProperty(const Layout& layout, const NativeEnv& env, const char* name, const char* value);
bool waitForProperty(const Layout& layout, const NativeEnv& env, const char* name, const char* value, int deathPidfd);
bool alive(int pid);
// SIGTERM, then SIGKILL after 5 s; returns once the process is gone (only a process whose command line names apklayer: a recycled pid is not ours).
void terminate(int pid);
// Starts the session's window shell when none listens on its socket; false (and the reason printed) when it does not listen within a few seconds.
bool ensureShell(const Layout& layout, const Instance& instance, const NativeEnv& env);
// Starts a window shell (spec: its environment, log, unit; APKLAYER_SHELL its socket) and returns once it listens; false (reason printed) otherwise.
bool startShell(const Layout& layout, Spawn spec, int* shellPid = nullptr);

}  // namespace apklayer
