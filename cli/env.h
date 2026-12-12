// The environment of every process that runs Android's own libraries (services, app JVMs, helpers).
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "layout.h"

namespace apklayer {

struct NativeEnv {
    Env env;           // complete environment for a child
    std::string java;  // the arm64 JVM
};

// The JVM command line up to (not including) the app's own options: java, tuning flags, jvm.args, runtime properties. Also sets ANDROID_ROOT & co in env.
std::vector<std::string> hostJvmArgs(const Layout& layout, const Instance& instance, NativeEnv& env);

NativeEnv nativeEnv(const Layout& layout, const Instance& instance);

// The JVM apps run on: APKLAYER_NATIVE_JAVA, else the system's JDK 25, else `java` from PATH.
std::string findJava(const Layout& layout);
std::string patchMajor(const Layout& layout);  // the JDK major jdk-patch was cut from, "" without the record

// A probe's cached answer (until the next login: the file lives in $XDG_RUNTIME_DIR), dropped once the CLI is newer than it: a package update may
// change what the probe finds. nullopt: no file, or a stale one.
std::optional<std::string> freshCache(const std::string& path);

// A property of the machine's own Android (a Halium device's, through /usr/bin/getprop); "" when there is none.
std::string deviceProperty(const std::string& key);

// The environment for one of the machine's own programs (the device's getprop): this one without what loads apklayer's libraries (the stack's
// LD_PRELOAD and LD_LIBRARY_PATH; on Sailfish OS they need a newer glibc than the system's programs have).
Env hostToolEnv();

}  // namespace apklayer
