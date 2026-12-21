// Where things are: the install root, the staged native runtime, per-user data, and the per-instance state and runtime directories.
#pragma once

#include <string>

#include "util.h"

namespace apklayer {

struct Layout {
    std::string root;         // contains bridge/, tools/, aosp/, runtime/ (the repo, or the installed share directory)
    std::string build;        // Meson build directory: shell, converter, host HAL libraries
    std::string native;       // the staged native runtime (native-runtime.jar, aosp/, android-root/, bin/btload...)
    std::string androidLibs;  // the device build's libraries
    std::string angle;        // ANGLE (angle/host, angle/vendor): <build> installed, else the install prefix's lib dir (meson install)
    std::string bionic;       // bionic_translation's build directory
    std::string deps;         // pinned Java dependencies
    std::string dataHome;     // ~/.local/share
    std::string appsDir;      // <dataHome>/apklayer/apps/<package>: code, converted classes, info.properties
    std::string stateHome;    // ~/.local/state
    std::string runtimeHome;  // $XDG_RUNTIME_DIR
    std::string runtimeVersion;  // installed: the Android runtime bundle this package needs (<root>/versions); empty in a source tree
    std::string arm32;        // the 32-bit app process's runtime (tools/armhf/build.sh): armhf JVM, native dir, arm32 Android libraries
    std::string java;         // the JVM of this layout's app processes; empty: findJava's choice

    static Layout detect(bool setUp = true);  // setUp false: leave the bundle's setup to the caller (`apklayer setup` repairs a broken one)
    bool hasArm32() const { return isExecutable(join(arm32, "bin/java")); }  // armeabi-v7a apps can run (nativeRoute arm32)
    bool hasArm32Bridge() const { return exists(join(native, "arm32-bridge/libapklayer_arm32.so")); }  // armeabi-v7a apps in the 64-bit JVM (nativeRoute bridge-arm: docs/ARM32.md)
    Layout arm32Layout() const;  // this layout with the 32-bit runtime's JVM, native dir and libraries (an arm32 app's JVM)

    bool setUpBundle(bool fatal = true) const;  // false (when not fatal): the setup script failed
    void requireRuntime() const;  // installed: dies with what to do while the runtime bundle is missing
    std::string btload() const { return join(native, "bin/btload"); }
    std::string hostClasses() const { return join(native, "aosp/host-classes.jar"); }
    std::string frameworkDir() const { return join(native, "aosp/android-all"); }
    std::string dex2jvmJar() const { return join(build, "runtime/dex2jvm/dex2jvm.jar"); }
    std::string shellBinary() const { return join(build, "bridge/shell/apklayer-shell"); }
    std::string shellSocket() const { return join(runtimeHome, "apklayer/shell.sock"); }
    std::string cliBinary() const;  // this tool, for the Java side (-Dapklayer.cli); APKLAYER_CLI overrides it (a wrapped package: cli/layout.cpp)
};

struct Instance {
    std::string id;
    std::string stateDir;    // logs, pid and ready markers, locks: on disk, never in tmpfs
    std::string runtimeDir;  // properties store and sockets of this instance
    std::string storageDir;  // <dataHome>/apklayer/<n>/storage: the instance's /storage; its sdcard is emulated/0 below (n = 0 for "default")
    std::string dataDir;     // <dataHome>/apklayer/<n>/data: the instance's Android /data (keystore2's database...), never the shared native root
    std::string root;        // <dataHome>/apklayer/<n>: storage, data, app data, accounts.json, input-methods of the instance
    std::string appData(const std::string& package) const { return root + "/app-data/" + package; }  // an app's own files in this instance (-Dapklayer.data)
    static Instance open(const Layout& layout, const std::string& id);
    std::string propOverrides() const { return join(root, "overrides.prop"); }  // Android properties of this instance (`apklayer prop`), loaded at its stack's start
    std::string logs() const { return stateDir; }
    std::string pidFile() const { return join(stateDir, "stack.pid"); }
    std::string tmpDir() const { return join(stateDir, "tmp"); }  // java.io.tmpdir of the instance's JVMs
};

}  // namespace apklayer
