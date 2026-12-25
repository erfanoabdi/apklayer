#include "cds.h"

#include "apps.h"
#include "env.h"
#include "sandbox.h"

#include <ctime>
#include <fcntl.h>
#include <glob.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

namespace apklayer {

namespace {
std::string javaHome(const std::string& java) { return dirName(dirName(realPath(java))); }

// jdk-image.sh can build an image from this JDK: a JRE (openjdk-25-jre-headless alone) has no jlink, and its JVMs run without CDS
bool canBuildImage(const Layout& l, const std::string& home) {
    return isExecutable(join(home, "bin/jlink")) && (exists(join(home, "jmods/java.base.jmod")) || isExecutable(join(home, "bin/jimage"))) &&
           isDir(join(l.native, "jdk-patch"));
}

std::string modulesStamp(const std::string& home) {
    struct stat modules{};
    return stat(join(home, "lib/modules").c_str(), &modules) == 0 ? std::to_string(modules.st_mtime) : "";
}

std::string imageLog(const Layout& l) { return join(l.native, ".jdk-image.log"); }

// The image is made by the bundle's setup (setup-runtime.sh) and by meson install only: a JDK installed later, or updated (a distribution's security
// update changes lib/modules, and the image no longer matches), left every JVM without CDS for good. Built here then, detached and at the lowest
// priority, once per JDK build (.jdk-image-tried) and one at a time (.jdk-image.lock, held by the build); the launch after it gets the image.
// Returns whether a build runs now.
bool refreshJdkImage(const Layout& l, const std::string& java) {
    std::string home = javaHome(java), stamp = modulesStamp(home), tried = join(l.native, ".jdk-image-tried");
    if (!l.java.empty() || home.empty() || stamp.empty() || exists(join(home, "apklayer-stamp")) || !canBuildImage(l, home) ||
        access(l.native.c_str(), W_OK) != 0)
        return false;
    int lock = open(join(l.native, ".jdk-image.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (lock < 0) return false;
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) { close(lock); return true; }  // a build runs
    if (trim(readFile(tried).value_or("")) == stamp) { close(lock); return false; }  // tried for this JDK: it failed (the log says why)
    writeFile(tried, stamp + "\n");
    std::string script = join(l.root, "tools/jdk-image.sh");  // installed: <share>/tools; the source tree: tools/release
    if (!exists(script)) script = join(l.root, "tools/release/jdk-image.sh");
    fcntl(lock, F_SETFD, 0);  // the build holds the lock until it ends
    Spawn build;
    build.argv = {"nice", "-n", "19", "sh", script, java, l.native};
    build.env = hostToolEnv();
    build.logFile = imageLog(l);
    build.detach = true;
    spawn(build);
    close(lock);
    fprintf(stderr, "apklayer: building the JDK image for class data sharing in the background (%s); apps start faster from the next launch\n", imageLog(l).c_str());
    return true;
}
}  // namespace

// Class data sharing (docs/history/PLAN-2026-11-10.md "app start speed on phones"): the runtime's JDK image (tools/release/jdk-image.sh, java.base with the
// patch built in) while it was made from this JDK's modules
std::string jdkImage(const Layout& l, const std::string& java) {
    std::string img = join(l.native, "jdk"), home = javaHome(java), stamp = modulesStamp(home);
    if (!home.empty() && exists(join(home, "apklayer-stamp"))) return java;  // an image itself (the click's own JDK, tools/release/click.sh)
    if (!stamp.empty() && isExecutable(join(img, "bin/java")) && trim(readFile(join(img, "apklayer-stamp")).value_or("")) == stamp) return join(img, "bin/java");
    refreshJdkImage(l, java);
    return "";
}

// The instance's archive of the classes a start loads, made by the first launch that finds none (apklayer.host.CdsDump), named by the class path's
// files: a new runtime gets its own. The JVM checks it itself and runs without it when it does not match (-Xshare:auto).
void cdsArgs(const Layout& l, const Instance& inst, std::vector<std::string>& a) {
    std::string key = readFile(join(dirName(dirName(realPath(a[0]))), "apklayer-stamp")).value_or("");  // the image a[0] runs
    for (const std::string& entry : split(hostClasspath(l), ':')) {
        struct stat st{};
        if (stat(entry.c_str(), &st) == 0) key += entry + std::to_string(st.st_size) + "." + std::to_string(st.st_mtime) + ":";
    }
    char name[32];
    // JDK 25: the AOT cache (JEP 483) instead of the dynamic archive. The idle spare records (-XX:AOTMode=record: the configuration is written at a normal
    // JVM exit, which CdsDump makes after its training) and CdsDump starts the create step in a JVM of its own; a missing or mismatched cache is no error
    // (AOTMode auto: the JVM runs on without it)
    std::string rel = readFile(join(dirName(dirName(realPath(a[0]))), "release")).value_or("");
    size_t ver = rel.find("JAVA_VERSION=\"");
    bool aot = ver != std::string::npos && atoi(rel.c_str() + ver + 14) >= 25 && getenvOr("APKLAYER_AOT", "") != "off";
    snprintf(name, sizeof name, aot ? "%016zx.aot" : "%016zx.jsa", std::hash<std::string>{}(key));
    // one archive per runtime and JDK (the key) for all instances, in the cache home: per instance it was 135 MB each and every new instance trained
    // and dumped again (~500 MB written). The dump's own rules keep the directory to the current key's file (CdsDump: an older archive goes once a new
    // one is made; the create step removes the other .aot files) and serialize instances (its dump.lock). A sandboxed JVM keeps the instance's
    // directory: only the instance's own trees are in its view (cli/sandbox.cpp)
    std::string dir = sandboxOn() ? join(inst.stateDir, "cds") : join(getenvOr("XDG_CACHE_HOME", join(homeDir(), ".cache")), "apklayer/cds");
    std::string jsa = join(dir, name);
    const bool hasArchive = exists(jsa);
    // at the address it was written for, the AOT cache too: relocated (the default since JDK 17) its ~75 MB of read-only pages are written and each JVM's
    // own (2026-12-23, x86_64, JDK 25: ~90 MB private per JVM against ~30); the JVM relocates it still when that address is taken
    bool preferArchiveAddress = hasArchive;
#if defined(__x86_64__)
    // HotSpot can relocate the archive and its 1 GiB class space into Berberis's MAP_32BIT range.
    // Try the address recorded in the archive first, including for the default archive on cold starts.
    preferArchiveAddress |= l.java.empty();
#endif
    if (preferArchiveAddress) a.insert(a.end(), {"-XX:+UnlockDiagnosticVMOptions", "-XX:ArchiveRelocationMode=0"});
    if (aot) {
        if (hasArchive) {
            a.push_back("-XX:AOTCache=" + jsa);
            // the configurations of the JVMs that recorded and ended after the cache was made; an earlier runtime's too (nothing records once a cache
            // exists, so cli/spare.cpp's cleanup no longer runs), after ten minutes: its create may still be reading one
            glob_t old{};
            if (glob((dir + "/*.aotconf.*").c_str(), 0, nullptr, &old) == 0)
                for (size_t i = 0; i < old.gl_pathc; i++) {
                    struct stat st{};
                    bool own = std::string(old.gl_pathv[i]).rfind(jsa + "conf.", 0) == 0;
                    if (own || (stat(old.gl_pathv[i], &st) == 0 && time(nullptr) - st.st_mtime >= 600)) unlink(old.gl_pathv[i]);
                }
            globfree(&old);
            // another runtime's or build's cache: a second install beside this one keeps its own for as long as it is used (each launch marks its cache),
            // an updated runtime's old one goes after three days
            utimensat(AT_FDCWD, jsa.c_str(), nullptr, 0);
            if (glob((dir + "/*.aot").c_str(), 0, nullptr, &old) == 0)
                for (size_t i = 0; i < old.gl_pathc; i++) {
                    struct stat st{};
                    if (old.gl_pathv[i] != jsa && stat(old.gl_pathv[i], &st) == 0 && time(nullptr) - st.st_mtime >= 3 * 86400) unlink(old.gl_pathv[i]);
                }
            globfree(&old);
        } else {  // no cache yet: only the idle spare records and trains (cli/spare.cpp runAppSpare adds the recording, CdsDump.trainSpare), never a user's launch
            makeDirs(dirName(jsa));
            a.push_back("-Dapklayer.cdsdump=" + jsa);
        }
        return;
    }
    // JDK 21, instance PSS on UTM: 2237 MB without an archive, 2329 relocated, 2197 at its own address (above)
    if (hasArchive) a.push_back("-XX:SharedArchiveFile=" + jsa);
    else a.insert(a.end(), {"-XX:+RecordDynamicDumpInfo", "-Dapklayer.cdsdump=" + jsa});
}


std::string cdsStatus(const Layout& l) {
    if (getenvOr("APKLAYER_CDS", "") == "off") return "off (APKLAYER_CDS=off)";
    std::string java = findJava(l), home = javaHome(java);
    if (std::string image = jdkImage(l, java); !image.empty()) return "yes (" + dirName(dirName(image)) + ")";
    if (!canBuildImage(l, home))
        return "NO: " + (home.empty() ? java : home) + " has no jlink (a JRE): apps start slower and use more memory; install openjdk-25-jdk-headless "
               "(or the distribution's JDK 25)";
    if (refreshJdkImage(l, java)) return "not yet: the JDK image is being built (" + imageLog(l) + "); apps get it from their next start";
    return "NO: building the JDK image failed for this JDK (" + imageLog(l) + "; delete " + join(l.native, ".jdk-image-tried") + " to try again)";
}

}  // namespace apklayer
