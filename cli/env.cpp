#include "env.h"

#include "apps.h"
#include "gapps.h"
#include "gpu_loaders.h"
#include "gpus.h"
#include "binder.h"
#include "cds.h"
#include "halium.h"
#include "nested.h"
#include "providers.h"
#include "sandbox.h"
#include "vkprobe.h"

#include <algorithm>
#include <ctime>
#include <glob.h>
#include <sys/stat.h>
#include <unistd.h>

namespace apklayer {

namespace {
std::vector<std::string> frameworkJars(const Layout& l) {
    std::vector<std::string> jars;
    for (const std::string& name : listDir(l.frameworkDir()))
        if (name.size() > 4 && name.substr(name.size() - 4) == ".jar") jars.push_back(name);
    return jars;
}
}  // namespace

std::string staleInstrumented(const Layout& l) {
    const time_t now = time(nullptr);
    for (const std::string& jar : frameworkJars(l)) {
        struct stat made{};
        if (stat(join(l.native, "aosp/android-all-instrumented/" + jar).c_str(), &made) != 0) continue;
        for (const std::string& input : {join(l.frameworkDir(), jar), join(l.native, "native-runtime.jar"), join(l.native, "aosp/Robolectric_all.jar")}) {
            struct stat st{};
            // one dated in the future (a clock set back since) would stay newer however often it is instrumented
            if (stat(input.c_str(), &st) == 0 && st.st_mtime > made.st_mtime && st.st_mtime <= now) return input;
        }
    }
    return "";
}

namespace {
// The framework jars as the build instrumented them (runtime/android-all-instrumented) (apklayer.tools.PreInstrument: the sandbox loader's own instrumentation, done once) while each is
// at least as new as what it was made from; else the plain jars, which the sandbox loader instruments class by class on every start.
std::string frameworkDependencyDir(const Layout& l) {
    std::string dir = join(l.native, "aosp/android-all-instrumented");
    std::vector<std::string> jars = frameworkJars(l);
    for (const std::string& jar : jars)
        if (!exists(join(dir, jar))) return l.frameworkDir();
    return jars.empty() || !staleInstrumented(l).empty() ? l.frameworkDir() : dir;
}

// A probe's cached answer (until the next login) is dropped once the CLI is newer than it: a package update may change what the probe finds.
std::optional<std::string> freshCache(const std::string& path) {
    struct stat cached{}, self{};
    if (stat(path.c_str(), &cached) == 0 && stat("/proc/self/exe", &self) == 0 && cached.st_mtime < self.st_mtime) return std::nullopt;
    return readFile(path);
}

// Android apps ask for the GLES level a device gives (3.2; Off The Road 2 needs 3.1). A host driver that stops lower (virgl: ES 3.0) makes
// eglCreateContext fail with EGL_BAD_MATCH; the driver's own version override then claims the Android level: what the driver truly lacks
// (compute shaders...) fails when used, as on a device without it. Probed once per session; APKLAYER_GLES_OVERRIDE=off disables it.
std::string hostGles(const Layout& layout, const Env& env) {
    std::string cache = join(layout.runtimeHome, "apklayer-host-gles");
    if (auto cached = freshCache(cache); cached && !trim(*cached).empty()) return trim(*cached);
    if (!exists("/usr/bin/eglinfo")) return "";  // mesa-utils is only recommended (a Halium phone has none, and its GLES is the device's)
    Spawn probe;
    probe.argv = {"sh", "-c", "exec eglinfo -p gbm 2>/dev/null"};  // a card it may not open makes Mesa print errors (amdgpu beside Intel)
    probe.env = env;
    int status = 0;
    std::string out = runCapture(probe, &status);
    const std::string key = "OpenGL ES profile version: OpenGL ES ";
    size_t at = out.find(key);
    if (at == std::string::npos) return "";
    size_t end = out.find_first_of(" \n", at + key.size());
    std::string version = out.substr(at + key.size(), end - at - key.size());
    // android.hardware.opengles.aep (HostSystemConfig): Mesa lists the pack when the driver covers its 20 extensions (the override below cannot fake it).
    // shortcut: eglinfo's own device with several GPUs
    if (out.find("GL_ANDROID_extension_pack_es31a") != std::string::npos) version += " aep";
    writeFile(cache, version + "\n");
    if (version.rfind("2.", 0) == 0 || version == "3.0")
        fprintf(stderr, "apklayer: the host GLES is %s; apps get a 3.2 claim (APKLAYER_GLES_OVERRIDE=off to disable)\n", version.c_str());
    return version;
}

// Android 17's EGL loader looks for ANGLE as /system/lib{,64}/lib*_angle.so. The package's own set is chosen per process, by APKLAYER_ANGLE_LIBS (the path
// layer, bridge/native/paths.c, and NativeLoader read it) and the linker's search path, never by links in the runtime: several builds share one runtime,
// and a test build's links dangled there once its folder was gone. *packaged: that set's directory, "" where the runtime's own copies serve (an arm64
// package or a build without ANGLE). Returns the linker's search path, "" with *reason when neither has every library.
std::string angleLibraryPath(const Layout& layout, std::string* packaged, std::string* reason) {
    static const char* libs[] = {"libEGL_angle.so", "libGLESv1_CM_angle.so", "libGLESv2_angle.so"};
#if defined(__aarch64__)
    static const char* abis[] = {"lib64"};  // no 32-bit guests on arm64
#else
    static const char* abis[] = {"lib64", "lib"};
#endif
    auto complete = [&](const std::string& root, const std::string& below) {  // exists follows links: another build's dangling one is no library
        std::string path;
        for (const char* abi : abis) {
            const std::string dir = join(root, abi + below);
            for (const char* name : libs) if (!exists(join(dir, name))) return std::string();
            path += (path.empty() ? "" : ":") + dir;
        }
        return path;
    };
    const std::string vendor = join(layout.angle, "angle/vendor");
    std::string path = complete(vendor, "/egl");
    *packaged = path.empty() ? "" : vendor;
    if (path.empty()) path = complete(join(layout.native, "android-root/system"), "");
    if (path.empty()) *reason = "missing packaged ANGLE library under " + vendor;
    return path;
}

// Vulkan presentation (VK_ANDROID_native_buffer in aosp/hals/graphics/vulkan/Driver.cpp) where the host has a GPU device that imports dma-bufs:
// its API version as "major.minor", "" without one. CPU devices are no game target. *venus: the best device is Mesa's Venus (virtio-gpu Vulkan on the VMs):
// it presents only through buffers it allocated itself (Driver.cpp), so the compositor and the buffer transfers stay on the native EGL.
// shortcut: any such device counts, not only the instance's GPU (APKLAYER_GPU); the driver still checks the extensions on its own device.
std::string hostVulkan(const Layout& layout, const Env& env, bool* venus) {
    *venus = false;
    std::string cache = join(layout.runtimeHome, "apklayer-host-vulkan2");  // not the old name: its readers know no venus flag (and skipped Venus)
    // Loader overrides can change which drivers are visible for this launch.
    const char* driverOverrides[] = {"VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES",
                                     "VK_LOADER_DRIVERS_SELECT", "VK_LOADER_DRIVERS_DISABLE"};
    bool cacheable = std::none_of(std::begin(driverOverrides), std::end(driverOverrides), [&](const char* name) { return env.count(name); });
    if (cacheable)
        if (auto cached = freshCache(cache); cached && !trim(*cached).empty()) {
            std::string version = trim(*cached);
            const std::string tag = " venus";  // the cache keeps the flag after the version
            if (version.size() > tag.size() && version.compare(version.size() - tag.size(), tag.size(), tag) == 0) *venus = true, version.resize(version.size() - tag.size());
            return version == "-" ? "" : version;
        }
    Spawn probe;
    if (!exists("/usr/bin/vulkaninfo")) {  // vulkan-tools is only recommended (a Halium phone has none): ask the loader itself, in a child (a hybris libvulkan loads half of libhybris)
        probe.argv = {realPath("/proc/self/exe"), "vulkan-probe"};
        probe.env = hostToolEnv();  // not the stack's LD_PRELOAD and library path: hybris's libvulkan loads the vendor driver through its own linker
        int st = 0;
        std::string version = trim(runCapture(probe, &st));
        if (cacheable) writeFile(cache, (st == 0 && !version.empty() ? version : "-") + "\n");
        const std::string tag = " venus";  // the probe names Venus like the cache does
        if (version.size() > tag.size() && version.compare(version.size() - tag.size(), tag.size(), tag) == 0) *venus = true, version.resize(version.size() - tag.size());
        return st == 0 ? version : "";
    }
    probe.argv = {"sh", "-c", "exec vulkaninfo --summary 2>/dev/null"};
    probe.env = env;
    int status = 0;
    std::string out = runCapture(probe, &status), version;
    unsigned best = 0;
    std::string label;  // "GPU0": the best device's block
    for (size_t at = out.find("\nGPU"); at != std::string::npos;) {  // the "GPU0:", "GPU1:" ... blocks
        size_t next = out.find("\nGPU", at + 4);
        std::string gpu = out.substr(at, next == std::string::npos ? std::string::npos : next - at);
        at = next;
        auto field = [&](const std::string& key) {
            size_t at = gpu.find(key + " ");
            if (at == std::string::npos) return std::string();
            size_t eq = gpu.find("= ", at), end = gpu.find('\n', eq);
            return eq == std::string::npos ? std::string() : trim(gpu.substr(eq + 2, end - eq - 2));
        };
        std::string api = field("apiVersion"), type = field("deviceType"), driver = field("driverID");
        unsigned major = 0, minor = 0;
        if (sscanf(api.c_str(), "%u.%u", &major, &minor) != 2 || type.empty() || type == "PHYSICAL_DEVICE_TYPE_CPU") continue;
        if ((major << 16 | minor) > best) best = major << 16 | minor, version = std::to_string(major) + "." + std::to_string(minor), label = gpu.substr(1, gpu.find(':') - 1), *venus = driver == "DRIVER_ID_MESA_VENUS";
    }
    if (!version.empty()) {  // hardware level 1: the features of CTS's VulkanFeaturesTest.determineHardwareLevel, all set on the best device ("<major>.<minor> 1")
        probe.argv = {"sh", "-c", "exec vulkaninfo --text 2>/dev/null"};
        std::string text = runCapture(probe, &status);
        size_t at = text.find("\n" + label + ":\n"), next = text.find("\nGPU", at + 1);
        std::string gpu = at == std::string::npos ? "" : text.substr(at, next == std::string::npos ? std::string::npos : next - at);
        bool level1 = !gpu.empty();
        for (const char* f : {"textureCompressionETC2", "fullDrawIndexUint32", "imageCubeArray", "independentBlend", "geometryShader", "tessellationShader",
                              "sampleRateShading", "textureCompressionASTC_LDR", "fragmentStoresAndAtomics", "shaderImageGatherExtended",
                              "shaderUniformBufferArrayDynamicIndexing", "shaderSampledImageArrayDynamicIndexing"}) {
            size_t k = gpu.find(std::string("\n\t") + f + " ");
            level1 = level1 && k != std::string::npos && gpu.compare(gpu.find('=', k), 6, "= true") == 0;
        }
        if (level1) version += " 1";
    }
    if (cacheable) writeFile(cache, (version.empty() ? "-" : version) + (*venus ? " venus" : "") + "\n");
    return version;
}


}  // namespace

// The classes of jdk-patch are the build JDK's own, rewritten: another major's libjvm dies at VM init ("Invalid layout of well-known class
// java.lang.Class"). JdkPatch records the major (apklayer-jdk); "" for a runtime without the record.
std::string patchMajor(const Layout& l) { return trim(readFile(join(l.native, "jdk-patch/apklayer-jdk")).value_or("")); }

std::string findJava(const Layout& l) {
    if (!l.java.empty()) return l.java;  // the 32-bit runtime's (Layout::arm32Layout)
    std::string wanted = getenvOr("APKLAYER_NATIVE_JAVA", "");
    if (!wanted.empty() && isExecutable(wanted)) return wanted;
    // a package with its own JDK image (the click: Ubuntu Touch's rootfs has no Java for it)
    std::string own = join(l.build, "native/jdk/bin/java");
    if (!l.runtimeVersion.empty() && isExecutable(own)) return own;
    glob_t found{};
    std::string result = "java";
    // JDK 25 (the AOT cache replaces the CDS archive, cdsArgs; tools/release/jdk-image.sh builds its image without jmods), any architecture's
    // package name (arm64, amd64) (temurin-25-jdk: Adoptium's RPM path, also the Sailfish OS package's: rpm/temurin-25-jdk.spec). 21 stays in the list only as the
    // safety net of a runtime a user built on 21 (the matching below picks it); no package of ours is built for it. Arch names the directory
    // without the architecture (jdk25-openjdk: /usr/lib/jvm/java-25-openjdk) and its default java is a newer JDK
    if ((glob("/usr/lib/jvm/java-25-openjdk*/bin/java", 0, nullptr, &found) == 0 ||
         glob("/usr/lib/jvm/temurin-25-jdk*/bin/java", GLOB_APPEND, nullptr, &found) == 0 ||
         glob("/usr/lib/jvm/java-21-openjdk*/bin/java", GLOB_APPEND, nullptr, &found) == 0 ||
         glob("/usr/lib/jvm/temurin-21-jdk*/bin/java", GLOB_APPEND, nullptr, &found) == 0) && found.gl_pathc > 0) result = found.gl_pathv[0];
    // apklayer patch (docs/PATCHES.md): the JDK of the major jdk-patch was built from, when the machine has it (a runtime built on another JDK, a
    // user's own build)
    std::string major = patchMajor(l);
    for (size_t i = 0; !major.empty() && i < found.gl_pathc; i++) {
        std::string rel = readFile(join(dirName(dirName(realPath(found.gl_pathv[i]))), "release")).value_or("");
        size_t ver = rel.find("JAVA_VERSION=\"");
        if (ver != std::string::npos && std::to_string(atoi(rel.c_str() + ver + 14)) == major) { result = found.gl_pathv[i]; break; }
    }
    globfree(&found);
    return result;
}

Env hostToolEnv() {
    Env env = currentEnv();
    env.erase("LD_PRELOAD");
    env.erase("LD_LIBRARY_PATH");
    dropGpuLoaderLimit(env);
    return env;
}

// A property of the machine's own Android (a Halium device): libhybris's getprop reads its live property area; "" when there is none
std::string deviceProperty(const std::string& key) {
    if (!exists("/usr/bin/getprop")) return "";
    Spawn get;
    get.argv = {"/usr/bin/getprop", key};
    get.env = hostToolEnv();
    int status = 0;
    std::string value = trim(runCapture(get, &status));
    return status == 0 ? value : "";
}

namespace {
// dir first in a search path, once: a launch from inside the instance (the hub's) already has it there, and its spare key must equal a desktop launch's
// dir first in the search path, once: the same result for an environment that went through here before (a launch's and the spare's, which the
// hub started, must be equal: the spare key)
std::string prepend(const std::string& dir, const std::string& path) {
    std::string result = dir;
    for (const std::string& entry : split(path, ':')) if (entry != dir) result += ":" + entry;
    return result;
}
}  // namespace

// Android's Vulkan loader dlopens the bare vulkan.<ro.hardware.vulkan>.so (libvndksupport without a sphal namespace); bionic_translation's search then
// misses it and glibc's dlopen fails (vkEnumeratePhysicalDevices: 0 devices on a Halium device). Mapped to the absolute path in the vendor's hw
// directory, it loads in the vendor namespace like EGL's driver.
static std::string vulkanDriverLines(const std::string& lib) {
    std::string lines;
    for (const char* key : {"ro.hardware.vulkan", "ro.board.platform"}) {
        std::string name = "vulkan." + deviceProperty(key) + ".so", path = "/vendor/" + lib + "/hw/" + name;
        if (name.size() > 10 && exists(path)) lines += name + " " + path + "\n";
    }
    // a gralloc 5 vendor's stable-C mapper (mapper.<name>.so), which libui loads by its bare name the same way
    for (const std::string& f : listDir("/proc/self/root/vendor/" + lib + "/hw"))
        if (f.rfind("mapper.", 0) == 0 && f.size() > 10 && f.compare(f.size() - 3, 3, ".so") == 0) lines += f + " /vendor/" + lib + "/hw/" + f + "\n";
    return lines;
}

// A Halium device's graphics (providers.toml: graphics = device, docs/HALIUM.md): its vendor libraries load in bionic_translation's
// vendor namespace (0039) with the VNDK of the vendor's Android version, and Android's own libEGL/libGLES (the device's driver from
// /vendor/lib64/egl) replace apklayer's host-EGL ones: a cfg.d in the instance's directory, first in XDG_DATA_DIRS.
static void deviceGraphicsEnv(const Instance& instance, Env& env, const std::string& lib) {
    // lib: lib64, or lib for the 32-bit app process (its vendor libraries are the device's 32-bit ones)
    // the vendor's VNDK (ro.vndk.version: the Volla X23's system is API 32, its vendor 31, and both apexes exist); else the newest apex
    std::string vndk, version = deviceProperty("ro.vndk.version");
    if (!version.empty() && isDir("/apex/com.android.vndk.v" + version + "/" + lib)) vndk = "/apex/com.android.vndk.v" + version + "/" + lib;
    else
        for (const std::string& f : listDir("/apex"))
            if (f.rfind("com.android.vndk.v", 0) == 0 && isDir(join("/apex", f + "/" + lib))) vndk = join("/apex", f + "/" + lib);
    // shortcut: the vendor libraries' few system dependencies outside the VNDK (libprocessgroup, libcgrouprc) come from the
    // device's /system; a generated list of them per vendor version when another device needs more
    std::string extra = join(instance.root, lib == "lib64" ? "device-graphics/vendor-system" : "device-graphics/vendor-system32");  // the instance root: the runtime directory is made anew per stack
    makeDirs(extra);
    for (const char* so : {"libprocessgroup.so", "libcgrouprc.so"})
        if (exists(join("/system/" + lib, so)) && !exists(join(extra, so)) && symlink(join("/system/" + lib, so).c_str(), join(extra, so).c_str()) != 0)
            fprintf(stderr, "apklayer: cannot link %s into %s\n", so, extra.c_str());
    if (!env.count("BIONIC_VENDOR_LD_LIBRARY_PATH") || lib != "lib64")
        env["BIONIC_VENDOR_LD_LIBRARY_PATH"] = "/vendor/" + lib + ":/vendor/" + lib + "/egl:/vendor/" + lib + "/hw" + (vndk.empty() ? "" : ":" + vndk) + ":" + extra;
    // the vendor's libraries use apklayer's libhidlbase (bionic_translation 0041): one hwbinder state and service lookup per process, through
    // host_hals.conf; the vendor's Android 12 copy waits for a hwservicemanager.ready that never comes (it knows no .disabled)
    if (!env.count("BIONIC_VENDOR_SHARED_LIBS")) env["BIONIC_VENDOR_SHARED_LIBS"] = "libhidlbase.so";
    std::string share = join(instance.root, "device-graphics/share");
    makeDirs(join(share, "bionic_translation/cfg.d"));
    updateFile(join(share, "bionic_translation/cfg.d/device-graphics.cfg"),
              "# graphics = device: Android's own EGL loader and GLES (the device's driver), not apklayer's host EGL\n"
              "libEGL.so libEGL.so\nlibGLESv1_CM.so libGLESv1_CM.so\nlibGLESv2.so libGLESv2.so\nlibGLESv3.so libGLESv3.so\n" + vulkanDriverLines(lib));
    env["XDG_DATA_DIRS"] = prepend(share, env["XDG_DATA_DIRS"]);
}

// frame generation is on in the settings, for every app or for some (cli/run.cpp reads which)
static bool framegenOn(const Instance& instance) {
    for (const std::string& line : split(readFile(join(instance.root, "settings")).value_or(""), '\n')) {
        size_t eq = line.find('=');
        if (eq != std::string::npos && (line.compare(0, eq, "framegen") == 0 || line.compare(0, 9, "framegen.") == 0) && line.substr(eq + 1) != "off" && eq + 1 < line.size()) return true;
    }
    return false;
}

NativeEnv nativeEnv(const Layout& layout, const Instance& instance) {
    layout.requireRuntime();
    NativeEnv result;
    Env& env = result.env;
    env = currentEnv();
    dropGpuLoaderLimit(env);  // a launch from inside the instance: the probes below see every driver
    // the desktop's Qt session variables (the shell's, the portal's) mean nothing to Android's processes and showed in the guest's exec environment (identity matrix)
    for (auto it = env.begin(); it != env.end();) it = it->first.rfind("QT_", 0) == 0 ? env.erase(it) : std::next(it);
    const std::string& n = layout.native;
    const std::string& l = layout.androidLibs;
    env["XDG_RUNTIME_DIR"] = layout.runtimeHome;
    displayBackend(layout);  // an X11 desktop: starts the nested compositor and sets WAYLAND_DISPLAY (cli/nested.cpp)
    if (const char* wd = getenv("WAYLAND_DISPLAY")) env["WAYLAND_DISPLAY"] = wd;
    if (!env.count("WAYLAND_DISPLAY")) env["WAYLAND_DISPLAY"] = "wayland-0";
    haliumEnvDefaults(env, layout);
    // NVIDIA's GL shader cache: the default (~/.cache/nvidia/GLCache, 128 MB, shared with every program) was nearly full with apklayer's alone, so
    // shaders were compiled again; apklayer's own, 1 GB, not trimmed by the driver. The user's own setting wins; a sandboxed app keeps its view's cache
    if (!env.count("__GL_SHADER_DISK_CACHE_PATH") && !sandboxOn()) {
        std::string glCache = join(getenvOr("XDG_CACHE_HOME", join(homeDir(), ".cache")), "apklayer/nvidia");
        makeDirs(glCache);
        env["__GL_SHADER_DISK_CACHE_PATH"] = glCache;
        if (!env.count("__GL_SHADER_DISK_CACHE_SIZE")) env["__GL_SHADER_DISK_CACHE_SIZE"] = "1073741824";
        if (!env.count("__GL_SHADER_DISK_CACHE_SKIP_CLEANUP")) env["__GL_SHADER_DISK_CACHE_SKIP_CLEANUP"] = "1";
    }
    env["APKLAYER_INSTANCE"] = instance.id;
    env["APKLAYER_NATIVE"] = n;
    env["APKLAYER_LOGS"] = instance.logs();
    env["APKLAYER_INSTANCE_ROOT"] = join(instance.runtimeDir, "android-root");  // what this instance's stack stages for itself (cli/stack.cpp), before the shared root
    env["APKLAYER_STORAGE"] = realPath(instance.storageDir);  // the path layer serves Android's /storage, /sdcard and /data/media/0 from it (bridge/native/paths.c)
    env["APKLAYER_DATA"] = realPath(instance.dataDir);  // and the rest of /data
    // a domain that is the device's (providers.toml or automatic): libbinder's and libhwbinder's host contexts are the machine's own binder devices
    // (a Halium device's; docs/HALIUM.md), unless the environment names others
    if (anyDeviceDomain(layout, instance) || exists(hostHalsFile(instance))) {
        if (!env.count("APKLAYER_HOST_BINDER")) env["APKLAYER_HOST_BINDER"] = hostBinder("binder");  // the device's own, not the instance's (cli/binder.cpp)
        if (!env.count("APKLAYER_HOST_HWBINDER")) env["APKLAYER_HOST_HWBINDER"] = hostBinder("hwbinder");
    }
    // the userspace binder (docs/BINDER.md): the route in every Android process (bridge/native/binder_route.c) reads these
    if (stackUserspaceBinder(instance)) {
        env["APKLAYER_BINDER"] = "userspace";
        env["APKLAYER_BINDER_DIR"] = binderSocketDir(layout.runtimeHome);
    } else env["APKLAYER_BINDER"] = "kernel";  // the running stack's (or the stack about to start), whatever the caller's environment says
    // bionic_translation's libraries first (the patched ones), then ours; the path layer and bionic's TLS slots come first in every lookup
    env["LD_LIBRARY_PATH"] = layout.bionic + ":" + n;
    env["PATH"] = prepend(join(n, "bin"), getenvOr("PATH", "/usr/local/bin:/usr/bin:/bin"));  // getprop for the apps that run it
    const std::string angleShare = join(instance.root, "angle/share");
    const std::string runtimeShare = join(n, "share");
    auto& dataDirs = env["XDG_DATA_DIRS"];
    dataDirs = runtimeShare;
    // Launches from the hub can inherit an ANGLE environment. Select its EGL mapping again below.
    env.erase("APKLAYER_ANGLE_ACTIVE");
    env.erase("APKLAYER_ANGLE_DEVICE");
    env.erase("APKLAYER_ANGLE_GLES");
    env.erase("APKLAYER_ANGLE_LIBS");
    for (const std::string& dir : split(getenvOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share"), ':'))
        if (dir != runtimeShare && dir != angleShare) dataDirs += ":" + dir;
    if (deviceGraphics(layout, instance)) deviceGraphicsEnv(instance, env, layout.java.empty() ? "lib64" : "lib");  // a layout with its own JVM: the 32-bit one
    env["LD_PRELOAD"] = join(n, "libapklayer-preload.so") + ":libgcc_s.so.1";
    env["BIONIC_LD_LIBRARY_PATH"] = l;
    if (!env.count("APKLAYER_CRASH_TRACE")) env["APKLAYER_CRASH_TRACE"] = "1";
    // system_server's services stay in the JVM; native clients use their existing unavailable-service fallbacks
    if (!env.count("APKLAYER_NO_SYSTEM_SERVER")) env["APKLAYER_NO_SYSTEM_SERVER"] = "1";
    // Android and host Vulkan loaders retain separate dispatch tables once the frontend is installed.
    const bool hostVulkanStaged = !deviceGraphics(layout, instance) && exists(join(l, "libapklayer_vulkan.so")) && exists(join(l, "vulkan.apklayer.so"));  // graphics = device: the vendor's own Vulkan driver, no host loader behind libvulkan
    if (hostVulkanStaged) env["APKLAYER_VULKAN_HOST"] = "1";
    else env.erase("APKLAYER_VULKAN_HOST");
    const std::string vulkanSetting = getenvOr("APKLAYER_VULKAN_PRESENT", "");
    const bool vulkanDisabled = vulkanSetting == "0" || (vulkanSetting.empty() && env.count("APKLAYER_VULKAN_DISABLED"));
    // Android checks for the presence of the presentation flag. Keep the off policy for child CLI launches.
    if (vulkanDisabled) {
        env.erase("APKLAYER_VULKAN_PRESENT");
        env["APKLAYER_VULKAN_DISABLED"] = "1";
    } else {
        env.erase("APKLAYER_VULKAN_DISABLED");
    }
    // the host side of the graphics, media and audio HALs: every staged library is loaded (services and apps use all of them)
    std::string libs;
    for (const char* hal : {"graphics", "media", "audio"}) {
        std::string lib = join(n, std::string("libapklayer-hal-") + hal + ".so");
        if (std::string(hal) == "audio") lib = audioLibrary(layout, instance);  // the instance's audio provider (cli/providers.cpp)
        if (exists(lib)) libs += (libs.empty() ? "" : ":") + lib;
    }
    env["APKLAYER_HOST_LIBS"] = libs;
    result.java = findJava(layout);
    // the instance's GPU (cli/gpus.cpp): the graphics HAL's GBM device and with it EGL's (Egl.cpp), Vulkan's device (vulkan/Driver.cpp),
    // the codecs' VA device (bridge/hals/media); the compositor's node tells the HAL when window buffers cross GPUs (graphics.c)
    std::vector<Gpu> gpus = listGpus(layout);
    const Gpu* gpu = instanceGpu(gpus, instance);
    if (gpu) {
        env["APKLAYER_RENDER_NODE"] = gpu->node;
        // gstreamer-vaapi reads its device from here; the va plugin's decoders follow APKLAYER_RENDER_NODE by rank (gst_start, bridge/hals/media/codec.c;
        // untested with two VA GPUs)
        env["GST_VAAPI_DRM_DEVICE"] = gpu->node;
        for (const Gpu& g : gpus)
            if (g.compositor) env["APKLAYER_COMPOSITOR_NODE"] = g.node;
        // the compositor's modifiers, for window buffers rendered on its own GPU (graphics.c: tiled instead of LINEAR on Mesa)
        if (gpu->compositor && !getenv("APKLAYER_COMPOSITOR_MODIFIERS"))
            if (std::string mods = compositorModifiers(layout); !mods.empty()) env["APKLAYER_COMPOSITOR_MODIFIERS"] = mods;
    }
    std::string angleMode = getenvOr("APKLAYER_GLES_ANGLE", "auto");
    if (angleMode != "auto" && angleMode != "on" && angleMode != "off") die("APKLAYER_GLES_ANGLE: auto, on, or off");
    const bool useAngle = angleMode == "on";  // auto: the driver's own GLES, on NVIDIA too (owner, 2026-12-26)
    // graphics = device: ANGLE needs the host Vulkan/EGL plumbing (HAL buffer transfers, the compositor's host EGL), which the device's own
    // gralloc/Mali do not have: ANGLE's Vulkan backend runs straight on the vendor's Vulkan driver (Android-target libraries only).
    const bool angleDevice = useAngle && deviceGraphics(layout, instance);
    // ANGLE uses its GLES backend when usable Vulkan presentation isn't detected.
    bool venus = false;
    std::string vulkan = hostVulkanStaged && !vulkanDisabled ? hostVulkan(layout, env, &venus) : "";
    const std::string hostAngleEgl = getenvOr("APKLAYER_ANGLE_HOST_EGL", join(layout.angle, "angle/host/libEGL_angle.so"));
    if (useAngle && !angleDevice && vulkan.empty() && !exists(join(l, "libapklayer_egl.so"))) die("ANGLE's GLES backend needs libapklayer_egl.so");
    std::string anglePath, anglePackaged;
    if (useAngle) {
        std::string reason;
        if (anglePath = angleLibraryPath(layout, &anglePackaged, &reason); anglePath.empty()) die("ANGLE GLES libraries are not installed (" + reason + ")");
    }
    if (!vulkan.empty()) {
        if (size_t sp = vulkan.find(' '); sp != std::string::npos) env["APKLAYER_VULKAN_LEVEL"] = vulkan.substr(sp + 1), vulkan.resize(sp);
        env["APKLAYER_VULKAN_PRESENT"] = "1";
        env["APKLAYER_VULKAN_VERSION"] = vulkan;
    }
    const bool angleVulkan = useAngle && (!vulkan.empty() || angleDevice);
    if (angleDevice) {
        env["APKLAYER_ANGLE_ACTIVE"] = "1";
        env["APKLAYER_ANGLE_DEVICE"] = "1";  // no host ANGLE: the compositor keeps the vendor EGL (cli/stack.cpp)
        env["ANGLE_FEATURE_OVERRIDES_ENABLED"] = "exposeES32ForTesting";
    } else if (angleVulkan && venus) {
        // Venus: the apps' ANGLE runs on Vulkan (swapchain memory Venus allocates), but the compositor and the transfers import buffers the allocator
        // made (virgl), which Venus aborts on: they stay on the native EGL, as in the GLES mode (stack.cpp tells the two modes apart by the value)
        env["APKLAYER_ANGLE_GLES"] = "vulkan";
        env["ANGLE_FEATURE_OVERRIDES_ENABLED"] = "exposeES32ForTesting";
    } else if (angleVulkan) {
        env["APKLAYER_ANGLE_ACTIVE"] = "1";
        if (!exists(hostAngleEgl)) die("ANGLE GLES buffer transfers need the Linux ANGLE library at " + hostAngleEgl);
        env["APKLAYER_ANGLE_HOST_EGL"] = hostAngleEgl;
        env["ANGLE_FEATURE_OVERRIDES_ENABLED"] = "exposeES32ForTesting";
    } else if (useAngle) {
        // ANGLE translates app GLES through the native driver. Buffer allocation and
        // presentation use the normal native EGL path in this mode.
        env["APKLAYER_ANGLE_GLES"] = "1";
    }
    if (angleVulkan || angleDevice) {
        // VK_EXT_device_fault (ANGLE enables it when the driver has it, for its device-lost report): NVIDIA's driver then runs a thread per VkDevice that
        // polls /dev/nvidia0 every 10 ms, for the life of the process: ~100 wakeups/s in the allocator, SurfaceFlinger and every app's RenderThread of
        // an idle instance (measured 2026-12-06, driver 620.70). Off unless the environment asks for other overrides
        env["ANGLE_FEATURE_OVERRIDES_DISABLED"] = getenvOr("ANGLE_FEATURE_OVERRIDES_DISABLED", "supportsDeviceFault");
    }
    if (useAngle) {
        // The app's Vulkan setting can differ from the stack's. Pass the backend through
        // to Bionic's app environment, where ANGLE can use it for this process.
        env["ANGLE_DEFAULT_PLATFORM"] = angleVulkan ? "vulkan" : "gl";
        // With frame generation on, a game's long render pass goes to the GPU in pieces of so many ms (patches/angle 0009; NVIDIA only, ANGLE sees to that):
        // NVIDIA lets the compositor and the generated pictures in between them. Here and not at the launch: a warm spare is the app's process too
        if (angleVulkan && !env.count("ANGLE_SPLIT_RENDER_PASS_MS") && framegenOn(instance)) env["ANGLE_SPLIT_RENDER_PASS_MS"] = "2";
        auto& passthrough = env["APKLAYER_GUEST_ENV_PASSTHROUGH"];
        const auto names = split(passthrough, ',');
        for (const char* name : {"ANGLE_DEFAULT_PLATFORM", "ANGLE_FEATURE_OVERRIDES_ENABLED", "ANGLE_FEATURE_OVERRIDES_DISABLED", "ANGLE_SPLIT_RENDER_PASS_MS"}) {
            if (env.count(name) && std::find(names.begin(), names.end(), name) == names.end())
                passthrough = name + (passthrough.empty() ? std::string() : "," + passthrough);
        }
        // Android's EGL loader asks for /system/lib{,64}/lib*_angle.so, but bionic_translation
        // opens libraries on the host filesystem. Add their directories explicitly.
        if (!anglePackaged.empty()) env["APKLAYER_ANGLE_LIBS"] = anglePackaged;
        env["BIONIC_LD_LIBRARY_PATH"] = anglePath + ":" + env["BIONIC_LD_LIBRARY_PATH"];
        std::string vendorLib = layout.java.empty() ? "lib64" : "lib";
        if (!angleDevice)  // graphics = device already set it, with the vendor's VNDK dirs the Mali driver's dependencies need
            env["BIONIC_VENDOR_LD_LIBRARY_PATH"] = "/vendor/" + vendorLib + ":/vendor/" + vendorLib + "/egl:/vendor/" + vendorLib + "/hw";
        std::vector<std::string> shared = split(env.count("BIONIC_VENDOR_SHARED_LIBS") ? env["BIONIC_VENDOR_SHARED_LIBS"] : getenvOr("BIONIC_VENDOR_SHARED_LIBS", ""), ':');  // graphics = device put libhidlbase there
        for (const char* name : {"libnativewindow.so", "liblog.so", "libvulkan.so"})
            if (std::find(shared.begin(), shared.end(), name) == shared.end()) shared.emplace_back(name);
        std::string sharedLibs;
        for (const std::string& name : shared) if (!name.empty()) sharedLibs += (sharedLibs.empty() ? "" : ":") + name;
        env["BIONIC_VENDOR_SHARED_LIBS"] = sharedLibs;
        makeDirs(join(angleShare, "bionic_translation/cfg.d"));
        updateFile(join(angleShare, "bionic_translation/cfg.d/angle.cfg"),
                  "# Android's EGL loader selects the ANGLE vendor libraries from ro.hardware.egl=angle\n"
                  "libEGL.so libEGL.so\n"
                  "libGLESv1_CM.so libGLESv1_CM.so\n"
                  "libGLESv2.so libGLESv2.so\n"
                  "libGLESv3.so libGLESv3.so\n"
                  "app:libapklayer_egl.so libapklayer_egl.so\n");
        dataDirs = prepend(angleShare, dataDirs);
        fprintf(stderr, "apklayer: ANGLE GLES enabled (%s backend, %s)\n", angleVulkan ? "Vulkan" : "OpenGL ES",
                gpu ? gpu->node.c_str() : "automatic GPU");
    }
    // graphics = device: the version is the device's ro.opengles.version, and eglinfo here would probe libhybris (Droidian's segfaults, on every launch)
    std::string gles = angleVulkan ? "3.2" : deviceGraphics(layout, instance) ? "" : hostGles(layout, env);
    if (size_t sp = gles.find(' '); sp != std::string::npos) gles.resize(sp), env["APKLAYER_GLES_AEP"] = "1";
    if (useAngle && !angleVulkan) {
        // ANGLE's GL renderer caps GLES at 3.1 even on a host GLES 3.2 driver.
        if (gles == "3.2") gles = "3.1";
        env.erase("APKLAYER_GLES_AEP");
        env.erase("APKLAYER_GLES_VERSION");
    }
    if (!useAngle && !env.count("MESA_GLES_VERSION_OVERRIDE") && getenvOr("APKLAYER_GLES_OVERRIDE", "auto") != "off") {
        // eglinfo probes a device of its own choosing: with several GPUs the claim is made anyway (a no-op on a 3.2 driver)
        if (gles.rfind("2.", 0) == 0 || gles == "3.0" || gpus.size() > 1) env["MESA_GLES_VERSION_OVERRIDE"] = "3.2";
    }
    // radeonsi has no ASTC: Mesa decodes an app's ASTC textures to RGBA8; its driconf transcode_astc (Mesa 23.1+, off by default; Debian 13's
    // 25.0 has it) transcodes them to BC3 on the GPU instead: a quarter of the memory and sampling bandwidth. AMD only; APKLAYER_GLES_ASTC_BC=0 keeps RGBA8
    if (!useAngle && gpu && gpu->vendorDevice.rfind("1002:", 0) == 0 && !getenv("transcode_astc") && getenvOr("APKLAYER_GLES_ASTC_BC", "1") != "0")
        env["transcode_astc"] = "true";
    if (!useAngle && env.count("MESA_GLES_VERSION_OVERRIDE")) gles = env["MESA_GLES_VERSION_OVERRIDE"];
    if (!gles.empty()) env["APKLAYER_GLES_VERSION"] = gles;  // the stack's ro.opengles.version (cli/stack.cpp)
    limitGpuLoaders(gpus, env);  // after the probes
    return result;
}

std::vector<std::string> hostJvmArgs(const Layout& l, const Instance& inst, NativeEnv& ne) {
    const std::string& n = l.native;
    std::string nr = join(n, "android-root");
    makeDirs(inst.tmpDir());
    std::vector<std::string> a = {ne.java, "-XX:TieredStopAtLevel=1", "-XX:+UseSerialGC",
                                  // C1 only gets a 48 MB code cache; Meet filled it in a call ("Out of space in CodeCache for method handle intrinsic", the
                                  // JVM exits). 240 MB is the tiered default; it is reserved address space, committed as code is compiled
                                  "-XX:ReservedCodeCacheSize=240m",
                                  // memory of the always-on JVMs (docs/history/PLAN-2026-11-10.md "app start speed on phones" 8): SerialGC never shrinks below the initial heap
                                  // (1/64 of RAM: 90 MB on a 6 GB phone, ~45 MB live in the hub), and the Android natives' freed malloc stays in glibc's
                                  // arenas (a trim gave back 3-25 MB a JVM). Measured on the phone: no slower start
                                  // 64m and not the earlier 32m: an app's young generation was ~10 MB and collected every 100 ms while it drew (haydn, F-Droid's
                                  // first 17 s: 62 pauses 0.9 s -> 42 pauses 0.63 s, +8 MB RSS). MetaspaceSize: the default 21m was crossed twice while an app
                                  // opened its first screens, each a full collection of 100-170 ms; a threshold only, nothing is committed for it
                                  "-XX:InitialHeapSize=64m", "-XX:MetaspaceSize=128m", "-XX:TrimNativeHeapInterval=60000",
                                  // no /tmp/hsperfdata_<user>/<pid> per JVM (a 32 KB file written while it runs; jstat/jps only, jcmd <pid> needs none)
                                  "-XX:-UsePerfData",
                                  // a JVM defines ~5400 framework classes at start: with the default 32K buckets the symbol lookups of their constant pools
                                  // take about half of the class definition time (perf: SymbolTable::do_lookup), the table grows only later
                                  "-XX:+UnlockExperimentalVMOptions", "-XX:SymbolTableSize=262144",
                                  // idle wakeups: HotSpot's monitor deflation thread checks every 250 ms in every JVM (4 wakeups/s each, ~10 JVMs in an always-on
                                  // instance with Play services); once a second is enough for its threshold check (the 60 s guaranteed pass is unchanged)
                                  "-XX:+UnlockDiagnosticVMOptions", "-XX:AsyncDeflationInterval=1000",
                                  // HotSpot's type check of every class outside the JDK: the framework's and the app's converted ones (whose stack maps are
                                  // ours, not the app's). Off: a phone's start 7.5 -> 6.8 s with a spare, 13.8 -> 13.2 s cold (X23, F-Droid). The install checks
                                  // the classes' structure (VerifyInstall); the app's native code runs as the same user anyway
                                  "-XX:-BytecodeVerificationRemote",
                                  "@" + join(l.root, "runtime/host/jvm.args"), "-Drobolectric.offline=true",
                                  "-Drobolectric.dependency.dir=" + frameworkDependencyDir(l), "-Dapklayer.native=" + n, "-Dapklayer.androidlibs=" + l.androidLibs,
                                  "-Drobolectric.windowManager.useRequestedSize=true",
                                  "-Drobolectric.allowPlatformPermissions=true",  // system apps (ContactsProvider...) declare platform permissions of their own
                                  // Robolectric's native runtime: its library per JVM, its fonts and ICU data once (robolectric patch 0001), in the instance's state directory (disk)
                                  "-Djava.io.tmpdir=" + inst.tmpDir(),
                                  "-Dapklayer.storage=" + inst.storageDir};  // volumes: Internal storage (emulated/0 below), Home, Linux root
    // per-JVM memory (CHANGELOG 2026-11-14, Parallels): (1) a startup spike (ICU reads, class loading: ~150 MB of garbage) grows NewPipe's old generation to
    // 240 MB; after the Full GC that frees it SerialGC gave back a tenth of the excess per GC (ShrinkHeapInSteps) and kept 70% free: shrink at once, to 20-30%
    // free (app JVM 722 -> 573 MB PSS at its first frame). (2) Two C1 compiler threads instead of the default (their arenas: ~15 MB). Start times within
    // noise. APKLAYER_JVM_MEM=default: the JVM's own sizing. shortcut: the same on every device; an app whose live heap passes ~500 MB sees more Full GCs
    // while it grows: measure on the phones (docs/PLAN.md)
    if (getenvOr("APKLAYER_JVM_MEM", "") != "default") {
        long pages = sysconf(_SC_PHYS_PAGES), pageSize = sysconf(_SC_PAGESIZE);
        long long ramMb = pages > 0 && pageSize > 0 ? static_cast<long long>(pages) * pageSize / (1 << 20) : 4096;
        // the shrink policy is tight (keep 20-30% free) to hold the PSS down on the phones. On a RAM-rich host (>= 8 GB: desktops, laptops) that tightness
        // only made allocation-heavy apps thrash GC: the Play Store's home feed took 115 young GCs (one every ~275 ms), each stop-the-world pause freezing
        // its main thread until the compositor marked the window unresponsive (mp100, CachyOS, 2026-12-17). There keep more free heap
        // (MaxHeapFreeRatio=70: 115 GCs -> a handful), no -Xms so a light JVM commits nothing extra; the phones (docs/PLAN.md) are unchanged
        if (ramMb >= 8192)
            a.insert(a.begin() + 1, {"-XX:+UnlockExperimentalVMOptions", "-XX:-ShrinkHeapInSteps", "-XX:MinHeapFreeRatio=40", "-XX:MaxHeapFreeRatio=70", "-XX:CICompilerCount=2", "-XX:+DisableExplicitGC"});
        else
            a.insert(a.begin() + 1, {"-XX:-ShrinkHeapInSteps", "-XX:MinHeapFreeRatio=20", "-XX:MaxHeapFreeRatio=30", "-XX:CICompilerCount=2"});
        // (3) a heap limit: the JVM's default is a quarter of the RAM (8 GB a JVM on a 32 GB PC), so a leaking app grew until the machine swapped. Apps
        // see ART's limits (Runtime.maxMemory: dalvik.vm.heapgrowthlimit 256m, heapsize 512m with largeHeap, GuestLoaders); this heap also holds the framework
        // and Robolectric's per-object data (hub ~60 MB live, apps 90-260 MB measured): 2 GB, 4x the largeHeap limit, one value for every JVM as a spare
        // becomes any app. A 32-bit JVM (l.java, the arm32 runtime) keeps its own default: it may not reserve 2 GB at all
        long long quarterMb = pages > 0 && pageSize > 0 ? static_cast<long long>(pages) * pageSize / 4 / (1 << 20) : 2048;
        // The heap starts at 4 GiB or above: a heap of 2 GB or less otherwise takes 2-4 GiB (unscaled compressed oops), the range berberis's code window
        // (binary_translation 0063/0090) reserves for translated code, and every arm64 app died at its first code region ("Unable to reserve executable
        // code region", Endfield, 2026-12-07). Zero-based compressed oops above 4 GiB cost one shift per decode
        if (l.java.empty())
            a.insert(a.begin() + 1, {"-XX:MaxHeapSize=" + std::to_string(std::min(quarterMb, 2048LL)) + "m", "-XX:HeapBaseMinAddress=4g"});
        // (4) the Java heap in transparent huge pages by madvise: the instance's processes take THP only where advised (PR_THP_DISABLE_EXCEPT_ADVISED,
        // cli/main.cpp), which took them from the heap. Only where the kernel offers THP at all (HotSpot warns on every start otherwise)
        std::string thp = readFile("/sys/kernel/mm/transparent_hugepage/enabled").value_or("");
        if (thp.find("[always]") != std::string::npos || thp.find("[madvise]") != std::string::npos) a.insert(a.begin() + 1, "-XX:+UseTransparentHugePages");
    }
    // HotSpot's libjsig: a native library's fault handler (the native bridge's recovery, an app's own) is chained behind the JVM's, which
    // calls it for faults that are not its own (bionic_translation 0042); a spare-born process gets its route only later, so every JVM has it
    std::string image = getenvOr("APKLAYER_CDS", "") == "off" ? "" : jdkImage(l, ne.java);
    if (!image.empty()) { ne.java = a[0] = image; cdsArgs(l, inst, a); }
    std::string jsig = join(dirName(dirName(realPath(ne.java))), "lib/libjsig.so");
    if (exists(jsig)) ne.env["LD_PRELOAD"] += ":" + jsig;
    // libcore-only members Android's natives look up: the image has them in its java.base
    if (image.empty() && isDir(join(n, "jdk-patch"))) { a.push_back("--patch-module"); a.push_back("java.base=" + join(n, "jdk-patch")); }
    // the fonts of the device build, once a fonts.xml is staged beside them (Robolectric's font shadows read <fontdir>/fonts.xml); Robolectric's own otherwise
    if (exists(join(nr, "system/fonts/fonts.xml"))) a.push_back("-Drobolectric.nativeruntime.fontdir=" + join(nr, "system/fonts/"));
    std::string res = join(nr, "system/framework/org.lineageos.platform-res.apk");
    if (exists(res)) a.push_back("-Dapklayer.platformres=" + res);
    if (exists(join(n, "native-runtime.jar"))) a.push_back("-Dapklayer.nativejar=" + join(n, "native-runtime.jar"));
    if (isDir(join(nr, "apex"))) {
        ne.env["ANDROID_ROOT"] = join(nr, "system");
        // Google's permission allowlists (cli/gapps.cpp) stay in the data home: the runtime's android-root is read-only in a package build.
        // HostSystemConfig reads this beside ANDROID_ROOT; cli/sandbox.cpp binds it back in. The erase is not optional: nativeEnv starts from
        // currentEnv() and the hub spawns launches with its own environment, so a removal has to clear it, not merely stop setting it.
        if (std::string gapps = gappsEtcDir(l); !gapps.empty()) ne.env["APKLAYER_EXTRA_ETC"] = gapps;
        else ne.env.erase("APKLAYER_EXTRA_ETC");
        ne.env["ANDROID_DATA"] = "/data";  // the instance's own (APKLAYER_DATA through the path layer): SettingsProvider's files, not the shared native root's
        ne.env["ANDROID_I18N_ROOT"] = join(nr, "apex/com.android.i18n");
        ne.env["ANDROID_TZDATA_ROOT"] = join(nr, "apex/com.android.tzdata");
    }
    return a;
}

}  // namespace apklayer
