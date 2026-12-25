#include "sandbox.h"

#include "apps.h"
#include "binder.h"
#include "daemon.h"
#include "linux_compat.h"
#include "flatpak.h"
#include "gapps.h"
#include "logs.h"
#include "halium.h"
#include <algorithm>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <functional>
#include <ftw.h>
#include <grp.h>
#include <pwd.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

namespace apklayer {


namespace {
const long kFirstAppUid = 10000;  // Android's FIRST_APPLICATION_UID: namespace uids from here are the user's subordinate ids

struct Range { long start = 0, count = 0; };
// The user's line of /etc/subuid or /etc/subgid (by name or uid), the range newuidmap/newgidmap allow
Range subordinate(const char* file) {
    passwd* pw = getpwuid(getuid());
    std::string name = pw ? pw->pw_name : "", uid = std::to_string(getuid());
    for (const std::string& line : split(readFile(file).value_or(""), '\n')) {
        std::vector<std::string> f = split(line, ':');
        if (f.size() == 3 && (f[0] == name || f[0] == uid)) return {atol(f[1].c_str()), atol(f[2].c_str())};
    }
    return {};
}

// Android's groups an app process gets besides its own gid (ProcessList: shared and cache app gids, the user's everybody gid, permission gids)
const gid_t kInetGid = 3003, kEverybodyGid = 9997;
const long kExtraGids = 2;  // kInetGid and kEverybodyGid: mapped from the top of the subordinate range

// Android's AID_ISOLATED_START..END: an android:isolatedProcess service runs as one of these, one per process. They take the last kIsolatedCount of the
// 65536 subordinate ids (newuidmap's one range ends before 99000 would): the app range shrinks by that; fewer than 11000 ids map the apps only
const long kFirstIsolatedUid = 99000, kIsolatedCount = 1000;
long isolatedIds(const Range& r) { return r.count >= kFirstAppUid + kIsolatedCount ? kIsolatedCount : 0; }
long appIds(const Range& r) { return std::min(r.count, 65536L) - isolatedIds(r); }

// Namespace uid (and gid) 1000, Android's system uid (the hub, the services), is the user; 10000 and up the subordinate range, 99000 and up its last
// ids; gids 3003 and 9997 the two before the isolated ones
bool writeMaps(int pid) {
    Range u = subordinate("/etc/subuid"), g = subordinate("/etc/subgid");
    if (u.count < kFirstAppUid || g.count < kFirstAppUid) {
        fprintf(stderr, "apklayer: the sandbox needs 10000 or more subordinate ids for this user in /etc/subuid and /etc/subgid (usermod --add-subuids/--add-subgids)\n");
        return false;
    }
    Spawn map;
    map.env = currentEnv();
    map.argv = {"newuidmap", std::to_string(pid), "1000", std::to_string(getuid()), "1", std::to_string(kFirstAppUid), std::to_string(u.start), std::to_string(appIds(u))};
    if (isolatedIds(u)) map.argv.insert(map.argv.end(), {std::to_string(kFirstIsolatedUid), std::to_string(u.start + appIds(u)), std::to_string(kIsolatedCount)});
    if (runAndWait(map) != 0) return false;
    long gids = appIds(g) - kExtraGids;
    map.argv = {"newgidmap", std::to_string(pid), "1000", std::to_string(getgid()), "1", std::to_string(kFirstAppUid), std::to_string(g.start), std::to_string(gids),
                std::to_string(kInetGid), std::to_string(g.start + gids), "1", std::to_string(kEverybodyGid), std::to_string(g.start + gids + 1), "1"};
    if (isolatedIds(g)) map.argv.insert(map.argv.end(), {std::to_string(kFirstIsolatedUid), std::to_string(g.start + appIds(g)), std::to_string(kIsolatedCount)});
    return runAndWait(map) == 0;
}

// The groups Android's zygote gives an app process (ProcessList.startProcessLocked): its shared and cache app gids, the user's gid, inet with INTERNET
std::vector<gid_t> appGroups(const Layout& l, const std::string& package, uid_t uid) {
    long appId = (long)uid % 100000;
    std::vector<gid_t> groups = {uid, (gid_t)(50000 + appId - kFirstAppUid), (gid_t)(20000 + appId - kFirstAppUid), kEverybodyGid};
    for (const std::string& p : split(property(join(appDir(l, package), "info.properties"), "permissions"), ';'))
        if (p == "android.permission.INTERNET") groups.push_back(kInetGid);
    return groups;
}

// A namespace made by a process AppArmor did not allow it to (Ubuntu 23.10+: kernel.apparmor_restrict_unprivileged_userns) has no capabilities
bool capable() {
    pid_t probe = fork();
    if (probe == 0) _exit(unshare(CLONE_NEWNS) == 0 ? 0 : 1);
    int st = 0;
    waitpid(probe, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}
const char* kAppArmorHint = "apklayer: no capabilities in the sandbox's user namespace: this system restricts them (AppArmor); sudo tools/host-setup/sandbox.sh once\n";

int stackPid(const Instance& inst) {
    auto pid = readFile(inst.pidFile());
    if (!pid || atoi(pid->c_str()) <= 0) die("the sandbox needs the instance's stack running (its user namespace): " + inst.id);
    return atoi(pid->c_str());
}

// Joins the user namespace of the instance's stack: false when this process is in it already (it has no capabilities left there)
bool joinInstance(const Instance& inst) {
    int fd = open(("/proc/" + std::to_string(stackPid(inst)) + "/ns/user").c_str(), O_RDONLY | O_CLOEXEC);
    struct stat target{}, own{};
    if (fd < 0 || fstat(fd, &target) != 0 || ::stat("/proc/self/ns/user", &own) != 0) die("cannot open the user namespace of " + inst.id + "'s stack");
    if (target.st_ino == own.st_ino) { close(fd); return false; }
    if (setns(fd, CLONE_NEWUSER) != 0) die(std::string("cannot join the sandbox's user namespace: ") + strerror(errno));
    close(fd);
    return true;
}

// A directory's contents gone (the sandbox's namespace holds the capabilities that reach files of the subordinate uids), the directory itself kept
int removeEntry(const char* path, const struct stat*, int, FTW* where) { return where->level == 0 ? 0 : remove(path); }
void emptyDir(const std::string& dir) { nftw(dir.c_str(), removeEntry, 16, FTW_PHYS | FTW_DEPTH); }

uid_t chownTo;
int chownOne(const char* path, const struct stat*, int, FTW*) { return lchown(path, chownTo, chownTo) == 0 ? 0 : -1; }
void chownTree(const std::string& dir, uid_t id) {
    chownTo = id;
    if (nftw(dir.c_str(), chownOne, 16, FTW_PHYS) != 0) fprintf(stderr, "apklayer: cannot give %s to uid %u: %s\n", dir.c_str(), id, strerror(errno));
}

// The instance's shared storage (/storage/emulated/0) is every app's, as Android's sdcard emulation makes it: each directory open to all and
// with a default ACL that makes what anyone creates there read-write for all (an app's umask does not apply), the user's own files included.
// shortcut: no per-app media rules (scoped storage); MediaProvider and the pickers are the Android-side gates.
int openStorageDir(const char* path, const struct stat* st, int type, FTW*) {
    if (type != FTW_D) return 0;
    struct __attribute__((packed)) { uint32_t version; struct __attribute__((packed)) { uint16_t tag, perm; uint32_t id; } entry[3]; } acl =
        {2, {{0x01, 7, ~0u}, {0x04, 7, ~0u}, {0x20, 7, ~0u}}};  // POSIX ACL xattr: user::rwx group::rwx other::rwx
    if ((st->st_mode & 07777) != 0777) chmod(path, 0777);
    char current[64];
    if (getxattr(path, "system.posix_acl_default", current, sizeof current) != (ssize_t)sizeof acl) setxattr(path, "system.posix_acl_default", &acl, sizeof acl, 0);
    return 0;
}

bool under(const std::string& path, const std::string& dir) { return path == dir || path.rfind(dir + "/", 0) == 0; }

// What the host's GL, Vulkan, VA and OpenCL loaders read besides /usr and /etc, driver-agnostic: the files and directories their variables name,
// the user's and XDG_DATA_DIRS' ICD and vendor directories, and each manifest's library_path (a driver installed into the home, NVIDIA's
// egl-wayland or a Vulkan layer in ~/.local). The caller keeps what lies in a hidden directory.
std::vector<std::string> graphicsFiles(const Layout& l) {
    std::vector<std::string> out, dirs;
    for (const char* var : {"__EGL_VENDOR_LIBRARY_FILENAMES", "__EGL_VENDOR_LIBRARY_DIRS", "__EGL_EXTERNAL_PLATFORM_CONFIG_FILENAMES", "__EGL_EXTERNAL_PLATFORM_CONFIG_DIRS",
                            "VK_ICD_FILENAMES", "VK_DRIVER_FILES", "VK_ADD_DRIVER_FILES", "VK_LAYER_PATH", "VK_ADD_LAYER_PATH", "LIBGL_DRIVERS_PATH",
                            "GBM_BACKENDS_PATH", "LIBVA_DRIVERS_PATH", "OCL_ICD_VENDORS", "OCL_ICD_FILENAMES"})
        for (const std::string& entry : split(getenvOr(var, ""), ':'))
            if (!entry.empty() && entry[0] == '/') (isDir(entry) ? dirs : out).push_back(entry);
    std::vector<std::string> roots = {l.dataHome, getenvOr("XDG_CONFIG_HOME", join(homeDir(), ".config"))};
    for (const std::string& d : split(getenvOr("XDG_DATA_DIRS", "/usr/local/share:/usr/share"), ':')) if (!d.empty()) roots.push_back(d);
    for (const std::string& r : roots)
        for (const char* sub : {"vulkan/icd.d", "vulkan/implicit_layer.d", "vulkan/explicit_layer.d", "glvnd/egl_vendor.d", "egl/egl_external_platform.d"})
            if (isDir(join(r, sub))) dirs.push_back(join(r, sub));
    std::vector<std::string> manifests;
    for (const std::string& d : dirs) {
        out.push_back(d);
        for (const std::string& name : listDir(d)) manifests.push_back(join(d, name));
    }
    for (const std::string& f : out) if (f.size() > 5 && f.substr(f.size() - 5) == ".json") manifests.push_back(f);
    for (const std::string& m : manifests) {
        std::string text = readFile(m).value_or("");
        size_t key = text.find("\"library_path\""), colon = key == std::string::npos ? key : text.find(':', key);
        size_t open = colon == std::string::npos ? colon : text.find('"', colon), close = open == std::string::npos ? open : text.find('"', open + 1);
        if (close == std::string::npos) continue;
        std::string lib = text.substr(open + 1, close - open - 1);
        if (lib.find('/') == std::string::npos) continue;  // a bare name: found through the library path, which is bound already
        out.push_back(lib[0] == '/' ? lib : join(dirName(realPath(m)), lib));
    }
    return out;
}

// One step of an app's mount view, in order: a tmpfs, a clone of the host's tree (taken before anything is covered) moved to the same path, or a
// directory of the app's own made inside a tmpfs, or a symbolic link of the host's again in a tmpfs
struct Step {
    enum Kind { Tmpfs, Bind, OwnDir, Link } kind;
    std::string path;
    int tree = -1;
    bool file = false;
    uid_t owner = (uid_t)-1;
    std::string target;
};

int cloneTree(const std::string& path, bool writable) {
    int fd = open_tree(AT_FDCWD, path.c_str(), OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | AT_RECURSIVE);
    if (fd < 0) die("cannot clone " + path + " for the sandbox: " + strerror(errno));
    mount_attr attr{};
    attr.attr_set = MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV | (writable ? 0 : MOUNT_ATTR_RDONLY);
    if (mount_setattr(fd, "", AT_EMPTY_PATH | AT_RECURSIVE, &attr, sizeof attr) != 0) die("cannot restrict " + path + ": " + strerror(errno));
    return fd;
}

void makeMountPoint(const std::string& path, bool file) {
    makeDirs(file ? dirName(path) : path);
    if (file) close(open(path.c_str(), O_CREAT | O_WRONLY | O_CLOEXEC, 0600));
}

void apply(const std::vector<Step>& steps) {
    for (const Step& s : steps) {
        if (s.kind == Step::Tmpfs) {
            makeDirs(s.path);
            std::string options = s.owner == (uid_t)-1 ? "mode=0755" : "mode=0755,uid=" + std::to_string(s.owner) + ",gid=" + std::to_string(s.owner);
            if (mount("tmpfs", s.path.c_str(), "tmpfs", MS_NOSUID | MS_NODEV, options.c_str()) != 0) die("cannot hide " + s.path + ": " + strerror(errno));
        } else if (s.kind == Step::Bind) {
            makeMountPoint(s.path, s.file);
            if (move_mount(s.tree, "", AT_FDCWD, s.path.c_str(), MOVE_MOUNT_F_EMPTY_PATH) != 0) die("cannot mount " + s.path + " in the sandbox: " + strerror(errno));
            close(s.tree);
        } else if (s.kind == Step::Link) {
            struct stat st{};
            makeDirs(dirName(s.path));
            if (lstat(s.path.c_str(), &st) != 0 && symlink(s.target.c_str(), s.path.c_str()) != 0) die("cannot link " + s.path + " in the sandbox: " + strerror(errno));
        } else {
            makeDirs(s.path);
            if (chown(s.path.c_str(), s.owner, s.owner) != 0) die("cannot give " + s.path + " to the app");
        }
    }
}

// What an app process sees: its own data, the instance's shared storage and /data, the runtime read-only; the user's home, /tmp and runtime directory
// are empty tmpfs, the other apps' data is not there. Everything at the host's paths, so no path changes.

std::vector<Step> appView(const Layout& l, const Instance& inst, const std::string& package, uid_t uid, const std::string& java, bool isolated) {
    std::string home = realPath(homeDir()), runtime = realPath(l.runtimeHome);
    std::vector<std::string> hidden = {home, "/tmp"};
    if (!under(runtime, home)) hidden.push_back(runtime);
    auto isHidden = [&](const std::string& p) { return std::any_of(hidden.begin(), hidden.end(), [&](const std::string& h) { return under(p, h); }); };
    // the runtime's code and libraries (an entry that is the home itself or above it is left out: it would bring the whole home back)
    std::vector<std::string> shared = {l.root, l.build, l.native, l.androidLibs, l.bionic, l.deps, dirName(dirName(realPath(java)))};
    for (const char* var : {"LD_LIBRARY_PATH", "BIONIC_LD_LIBRARY_PATH", "LD_PRELOAD", "APKLAYER_HOST_LIBS"})
        for (const std::string& entry : split(getenvOr(var, ""), ':'))
            if (!entry.empty() && entry[0] == '/') shared.push_back(isDir(entry) ? entry : dirName(entry));
    for (const std::string& entry : graphicsFiles(l)) shared.push_back(isDir(entry) ? entry : dirName(entry));
    // what the runtime links to elsewhere (a Meson install links the prebuilts' jars and Android libraries into its native dir)
    for (const std::string& dir : {l.native, join(l.native, "aosp")})
        for (const std::string& name : listDir(dir)) {
            std::string target = realPath(join(dir, name));
            if (!target.empty() && !under(target, realPath(dir))) shared.push_back(isDir(target) ? target : dirName(target));
        }
    // what holds every instance's and app's data: emptied below, then only this instance's parts; the runtime of a deb install lies inside
    // (<data home>/apklayer/runtime) and is bound again after that
    std::vector<std::string> all;
    for (const std::string& a : {join(realPath(l.dataHome), "apklayer"), join(realPath(l.stateHome), "apklayer"), runtime})
        if (isDir(a)) all.push_back(a);
    auto inAll = [&](const std::string& p) { return std::any_of(all.begin(), all.end(), [&](const std::string& a) { return under(p, a); }); };
    std::vector<std::string> ro;
    for (const std::string& p : shared) {
        std::string r = realPath(p);
        if (!r.empty() && exists(r) && (isHidden(r) || inAll(r)) && !under(home, r)) ro.push_back(r);
    }
    std::sort(ro.begin(), ro.end());
    std::vector<Step> steps;
    auto bind = [&](const std::string& path, const std::string& source, bool writable, bool file = false) {
        steps.push_back({Step::Bind, path, cloneTree(source, writable), file});
    };
    for (const std::string& h : hidden) steps.push_back({Step::Tmpfs, h});
    if (!isolated && homeAccess(l, inst, package)) {  // the user's opt-in (`apklayer home-access`), as Flatpak's --filesystem=home
        // a private directory on the way to the runtime (~/.cache, 0700) would stop the app's uid: an empty one there, the runtime's part bound into it
        auto closed = [](const std::string& dir) {
            struct stat st{};
            return ::stat(dir.c_str(), &st) == 0 && !(st.st_mode & S_IXOTH);
        };
        // a home only its owner may pass (Ubuntu's 0750): its entries one by one in the open tmpfs. shortcut: the app's uid is not the user's, so it
        // reads and writes what the files' "other" bits allow; full access needs idmapped mounts (root only for a disk's filesystem)
        if (closed(home)) {
            for (const std::string& name : listDir(home)) {
                struct stat st{};
                std::string p = join(home, name);
                if (lstat(p.c_str(), &st) == 0 && (S_ISDIR(st.st_mode) || S_ISREG(st.st_mode))) bind(p, p, true, S_ISREG(st.st_mode));
            }
        } else {
            bind(home, home, true);
        }
        std::vector<std::string> shut, inside = ro;  // and on the way to the instance's parts bound below (~/.local/state)
        for (const std::string& own : {l.appsDir, inst.stateDir, inst.root, inst.runtimeDir}) inside.push_back(realPath(own));
        for (const std::string& r : inside)
            for (size_t at = home.size() + 1; (at = r.find('/', at)) != std::string::npos; at++)
                if (closed(r.substr(0, at))) {
                    if (std::find(shut.begin(), shut.end(), r.substr(0, at)) == shut.end()) shut.push_back(r.substr(0, at));
                    break;
                }
        for (const std::string& s : shut) steps.push_back({Step::Tmpfs, s});
        // start-up files read-only; where one (or a folder above it) sits in a folder anyone may write, that folder, so it is not made or moved either.
        // Writes there fail with EROFS; the broker refuses the rest (cli/broker.cpp). shortcut: a home anyone may write (0777) is bound as it is
        for (const std::string& raw : startupPaths()) {
            std::vector<std::string> links;
            chain(raw, &links);
            for (const std::string& p : {raw, links.back()}) {
                if (!under(p, home) || p == home) continue;
                size_t at = home.size();
                struct stat st{};
                while (at != std::string::npos && !(::stat(p.substr(0, at).c_str(), &st) == 0 && (st.st_mode & S_IWOTH))) at = p.find('/', at + 1);
                std::string keep = realPath(p.substr(0, at));
                if (exists(keep) && under(keep, home)) ro.push_back(keep);
            }
        }
        std::sort(ro.begin(), ro.end());
        ro.push_back(home);
    }
    auto bindShared = [&](bool late) {
        std::string last;
        for (const std::string& r : ro)
            if (r != home && inAll(r) == late && (last.empty() || !under(r, last))) { bind(r, r, false, !isDir(r)); last = r; }
    };
    bindShared(false);
    std::vector<Step> lateLinks;
    // the runtime is bound at its real paths: a link on the way to one in a hidden directory (~/apklayer -> ~/apklayer-m1, through which the JDK
    // image's java and the class path are named) again, as on the host; before a mount point made through one would make it a directory
    std::vector<std::string> named = shared;
    for (const std::string& own : {l.appsDir, inst.stateDir, inst.root, inst.runtimeDir, inst.storageDir, inst.tmpDir()}) named.push_back(own);
    for (const std::string& p : named)
        for (size_t at = 1; at <= p.size() && p[0] == '/'; at++) {
            if (at < p.size() && p[at] != '/') continue;
            std::string prefix = p.substr(0, at);
            struct stat st{};
            char target[4096];
            ssize_t n;
            if ((isHidden(prefix) || inAll(prefix)) && lstat(prefix.c_str(), &st) == 0 && S_ISLNK(st.st_mode) && (n = readlink(prefix.c_str(), target, sizeof target - 1)) > 0)
                (inAll(prefix) ? lateLinks : steps).push_back({Step::Link, prefix, -1, false, (uid_t)-1, std::string(target, n)});
        }
    // empty again where a bound tree has them inside (a source tree with its tests' data), also where no hidden directory holds them (a data
    // home on another disk)
    for (const std::string& a : all) steps.push_back({Step::Tmpfs, a});
    bindShared(true);
    steps.insert(steps.end(), lateLinks.begin(), lateLinks.end());
    for (const std::string& own : {l.appsDir, inst.stateDir, inst.root}) bind(realPath(own), own, false);
    // Google's permission allowlists (cli/gapps.cpp) sit beside the apps, so the tmpfs above hides them: bind them back, or
    // apklayer.host.HostSystemConfig reads an empty directory and Google's apps quietly lose their privileged permissions here
    if (std::string gapps = gappsEtcDir(l); !gapps.empty()) bind(realPath(gapps), gapps, false);
    std::string data = realPath(appDataDir(l, inst, package)), tmp = join(inst.tmpDir(), "sandbox-" + std::to_string(uid));
    makeDirs(tmp);
    if (chown(tmp.c_str(), uid, uid) != 0) die("cannot give " + tmp + " to the app");
    chmod(tmp.c_str(), 01777);  // the user (`apklayer open`) puts a file there for a running app; only this app's view shows the directory to others than the user
    steps.push_back({Step::Tmpfs, join(realPath(inst.root), "app-data")});  // the other apps' data is not in the view at all
    // an isolated process (android:isolatedProcess) has no access to the app's data or the shared storage: an empty directory of its own where the data
    // path is (the runtime expects it), nothing where the storage is
    if (isolated) {
        steps.push_back({Step::OwnDir, data, -1, false, uid});
        steps.push_back({Step::Tmpfs, realPath(inst.storageDir)});
    } else {
        bind(data, data, true);
        bind(realPath(inst.storageDir), inst.storageDir, true);
    }
    // Android's /data as an app sees it: nothing but its own (above) and what the system exposes (WebView's command line, the HAL list); a system
    // app (SettingsProvider: the system uid on Android) also /data/system
    std::string androidData = realPath(inst.dataDir);
    steps.push_back({Step::Tmpfs, androidData, -1, false, isolated ? (uid_t)-1 : uid});  // the app's own: its path layer makes /data/data and /data/user/0 in it (paths.c apklayer_map_own_data; Termux's `mkdir -p /data/data/...`)
    for (const char* shown : {"local/tmp", "apklayer"})
        if (isDir(join(androidData, shown))) bind(join(androidData, shown), join(androidData, shown), false);
    if (property(join(appDir(l, package), "info.properties"), "system") == "true") bind(join(androidData, "system"), join(androidData, "system"), true);
    bind(realPath(inst.tmpDir()), tmp, true);  // java.io.tmpdir: the app's own
    std::string assets = join(inst.tmpDir(), "robolectric-nativeruntime-assets");  // fonts and ICU data the instance's JVMs share (stack.cpp)
    if (isDir(assets)) bind(realPath(assets), assets, false);
    steps.push_back({Step::OwnDir, join(runtime, "apklayer"), -1, false, uid});  // in the hidden runtime directory: the app's vsync socket
    // the clipboard's files (bridge/shell/clipboard_rich.c, HostClipboard): the shell (the user) and the app's uid share this one directory, 0777 in the user's private runtime directory
    std::string clip = join(runtime, "apklayer-clip-shared");
    makeDirs(clip);
    chmod(clip.c_str(), 0777);
    bind(clip, clip, true);
    bind(realPath(inst.runtimeDir), inst.runtimeDir, false);  // the instance's properties
    for (const std::string& socket : {l.shellSocket(), daemonSocket(l)})  // apklayerd's is the broker's: an isolated process asks for nothing
        if (exists(socket) && !(isolated && socket == daemonSocket(l))) bind(socket, socket, true, true);
    // the userspace binder's sockets (cli/binder.cpp: the stack starts the daemon in this user namespace, so it sees the app uids)
    if (std::string binders = binderSocketDir(l.runtimeHome); stackUserspaceBinder(inst) && isDir(binders)) bind(realPath(binders), binders, true);
    return steps;
}
}  // namespace

static std::string homeAccessFile(const std::string& root) { return join(root, "home-access"); }  // an instance's packages granted the user's home, one per line

// The user's grant, or a system app that manages all storage (ExternalStorageProvider, whose Home root DocumentsUI shows: the picker hands one file on)
bool homeAccess(const Layout& l, const Instance& inst, const std::string& package) {
    for (const std::string& p : split(readFile(homeAccessFile(inst.root)).value_or(""), '\n')) if (p == package) return true;
    std::string info = join(appDir(l, package), "info.properties");
    if (property(info, "system") != "true") return false;
    for (const std::string& p : split(property(info, "permissions"), ';')) if (p == "android.permission.MANAGE_EXTERNAL_STORAGE") return true;
    return false;
}

std::vector<std::string> startupPaths() {
    std::string home = realPath(homeDir());
    std::vector<std::string> out;
    for (const char* p : {".profile", ".bashrc", ".bash_profile", ".bash_login", ".bash_logout", ".bash_aliases", ".zshrc", ".zshenv", ".zprofile", ".zlogin",
                          ".zlogout", ".pam_environment", ".xprofile", ".xsession", ".xsessionrc", ".xinitrc", ".ssh", "bin", ".local/bin"})
        out.push_back(join(home, p));
    for (const std::string& config : {join(home, ".config"), getenvOr("XDG_CONFIG_HOME", "")})
        for (const char* p : {"autostart", "systemd", "environment.d", "apklayer", "plasma-workspace", "fish"})
            if (!config.empty() && config[0] == '/') out.push_back(join(config, p));
    for (const std::string& data : {join(home, ".local/share"), getenvOr("XDG_DATA_HOME", "")})
        for (const char* p : {"applications", "systemd", "dbus-1"})
            if (!data.empty() && data[0] == '/') out.push_back(join(data, p));
    return out;
}

void chain(const std::string& path, std::vector<std::string>* out) {
    std::string done, rest = path;
    for (int links = 0; !rest.empty();) {
        size_t slash = rest.find('/');
        std::string name = rest.substr(0, slash);
        rest = slash == std::string::npos ? "" : rest.substr(slash + 1);
        if (name.empty() || name == ".") continue;
        if (name == "..") { out->push_back(done); done.erase(std::min(done.size(), done.find_last_of('/'))); continue; }
        std::string next = done + "/" + name;
        char buf[4096];
        ssize_t n = readlink(next.c_str(), buf, sizeof buf);
        if (n <= 0 || n == (ssize_t)sizeof buf || ++links > 40) { done = next; continue; }
        out->push_back(next);
        if (buf[0] == '/') done.clear();
        rest = std::string(buf, n) + "/" + rest;
    }
    out->push_back(done);
}

std::vector<std::string> driveRoots() {
    std::string name = getenvOr("USER", "");  // not getpwuid: inside the instance's user namespace the user is uid 1000
    if (name.empty()) { const passwd* pw = getpwuid(getuid()); name = pw ? pw->pw_name : ""; }
    if (name.empty()) return {};
    return {"/media/" + name, "/run/media/" + name};
}

uid_t appUidOf(uid_t hostUid) {
    Range u = subordinate("/etc/subuid");
    long n = appIds(u);
    return u.count && (long)hostUid >= u.start && (long)hostUid < u.start + n ? (uid_t)(kFirstAppUid + hostUid - u.start) : (uid_t)-1;
}

// Why this host cannot run the sandbox ("" when it can): subordinate ids, newuidmap/newgidmap, and where Ubuntu restricts unprivileged user
// namespaces the AppArmor profile for this binary (tools/host-setup/sandbox.sh, the deb's postinst)
std::string sandboxUnavailable() {
    if (inFlatpak()) return "inside Flatpak (its seccomp filter refuses nested user namespaces)";
    if (isHalium()) return "not set up on Halium devices yet";
    Range u = subordinate("/etc/subuid"), g = subordinate("/etc/subgid");
    if (u.count < kFirstAppUid || g.count < kFirstAppUid) return "no subordinate ids for this user (sudo usermod --add-subuids 100000-165535 --add-subgids 100000-165535 $USER)";
    for (const char* tool : {"/usr/bin/newuidmap", "/usr/bin/newgidmap"})
        if (!isExecutable(tool)) return std::string(tool) + " is missing (the uidmap package)";
    if (trim(readFile("/proc/sys/kernel/apparmor_restrict_unprivileged_userns").value_or("0")) == "1") {
        std::string exe = realPath("/proc/self/exe");
        bool profile = false;
        for (const std::string& name : listDir("/etc/apparmor.d"))
            if (name.rfind("apklayer", 0) == 0 && readFile(join("/etc/apparmor.d", name)).value_or("").find(exe) != std::string::npos) profile = true;
        if (!profile) return "no AppArmor profile allows " + exe + " user namespaces (sudo tools/host-setup/sandbox.sh, or reinstall the deb)";
    }
    return "";
}

// Opt-in: APKLAYER_SANDBOX=1 (on by default in 0.4.5 broke NVIDIA's device nodes and deb installs; back to opt-in in 0.4.6 until it's proven there)
bool sandboxOn() { return getenvOr("APKLAYER_SANDBOX", "") == "1"; }


void setHomeAccess(const std::string& root, const std::string& package, bool on) {
    if (!exists(homeAccessFile(root)) && !on) return;
    std::string kept;
    for (const std::string& p : split(readFile(homeAccessFile(root)).value_or(""), '\n')) if (!p.empty() && p != package) kept += p + "\n";
    if (on) kept += package + "\n";
    writeFile(homeAccessFile(root), kept);
}

int homeAccessCommand(const Layout& l, const Instance& inst, const std::string& package, const std::string& state) {
    if (!exists(join(appDir(l, package), "info.properties"))) die("not installed: " + package);
    if (state != "on" && state != "off") die("home-access <package> on|off");
    setHomeAccess(inst.root, package, state == "on");
    printf("apklayer: %s %s the user's home in instance %s (with the sandbox, from its next start)\n", package.c_str(), state == "on" ? "sees" : "no longer sees", inst.id.c_str());
    return 0;
}

void enterInstanceUserNs() {
    int go[2];
    if (pipe2(go, O_CLOEXEC) != 0) die("pipe failed");
    pid_t self = getpid();
    pid_t mapper = fork();
    if (mapper == 0) {  // the maps are written from outside: newuidmap checks the writer's own ids
        char byte;
        _exit(read(go[0], &byte, 1) == 1 && writeMaps(self) ? 0 : 1);
    }
    if (unshare(CLONE_NEWUSER) != 0) die(std::string("cannot make the sandbox's user namespace: ") + strerror(errno));
    (void)!write(go[1], "x", 1);
    int st = 0;
    waitpid(mapper, &st, 0);
    close(go[0]);
    close(go[1]);
    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) die("the sandbox's uid maps could not be written (newuidmap/newgidmap: the uidmap package)");
    if (!capable()) { fputs(kAppArmorHint, stderr); exit(1); }
}

void sandboxSpawn(const Layout& l, const Instance& inst, Spawn& spec, const std::string& package) {
    std::vector<std::string> argv = {l.cliBinary(), "--instance", inst.id, "sandbox-exec", package};
    // the hub names the uid of an android:isolatedProcess service's process (the launcher's environment, cli/run.cpp)
    if (std::string iso = getenvOr("APKLAYER_ISOLATED_UID", ""); !iso.empty() && package != "-") argv.insert(argv.end(), {"--isolated", iso});
    argv.push_back("--");
    // an app reads the instance's class data sharing archive but never writes it (code the other apps' JVMs map): the hub dumps it (HubHost, JDK 21); on
    // JDK 25 (.aot) no sandboxed JVM records (the hub's would exit to write its configuration): the spare the hub starts is not sandboxed and trains
    // (CdsDump.trainSpare)
    bool aot = std::any_of(spec.argv.begin(), spec.argv.end(), [](const std::string& a) { return a.rfind("-Dapklayer.cdsdump=", 0) == 0 && a.size() > 4 && a.compare(a.size() - 4, 4, ".aot") == 0; });
    for (const std::string& a : spec.argv) {
        bool aotRecording = aot && (a == "-XX:AOTMode=record" || a.rfind("-XX:AOTConfiguration=", 0) == 0 || a.rfind("-Dapklayer.cdsdump=", 0) == 0);
        if (!aotRecording && (package == "-" || (a != "-XX:+RecordDynamicDumpInfo" && a.rfind("-Dapklayer.cdsdump=", 0) != 0))) argv.push_back(a);
    }
    spec.argv = argv;
    // not in sandbox-exec itself: the path layer would answer its own path lookups with Android's (/storage...); sandbox-exec hands it on
    if (spec.env.count("LD_PRELOAD")) { spec.env["APKLAYER_SANDBOX_PRELOAD"] = spec.env["LD_PRELOAD"]; spec.env.erase("LD_PRELOAD"); }
    // the CLI drops APKLAYER_STORAGE at its start (cli/main.cpp): without it the app had host paths for /storage (MediaProvider found no volume)
    if (spec.env.count("APKLAYER_STORAGE")) spec.env["APKLAYER_SANDBOX_STORAGE"] = spec.env["APKLAYER_STORAGE"];
}

int sandboxExec(const Layout& l, const Instance& inst, const std::vector<std::string>& args) {
    // sandbox-exec <package|-> [--isolated <uid>] -- command...: with --isolated the process of an android:isolatedProcess service (uid 99000 and up)
    size_t dashes = args.size() > 3 && args[1] == "--isolated" ? 3 : 1;
    if (args.size() < dashes + 2 || args[dashes] != "--") die("sandbox-exec <package|-> [--isolated <uid>] -- command...");
    const std::string& package = args[0];
    long isolatedUid = dashes == 3 ? atol(args[2].c_str()) : 0;
    bool isolated = isolatedUid != 0;
    if (isolated && (package == "-" || isolatedUid < kFirstIsolatedUid || isolatedUid >= kFirstIsolatedUid + kIsolatedCount)) die("no isolated uid " + args[2]);
    std::vector<std::string> argv(args.begin() + dashes + 1, args.end());
    char cwd[4096];
    std::string dir = getcwd(cwd, sizeof cwd) ? cwd : "/";
    if (!joinInstance(inst)) die("no sandbox to enter: the stack of " + inst.id + " runs without it (apklayer stop, then start with APKLAYER_SANDBOX=1), or this process is in it already (launches from inside go through apklayerd)");
    if (package != "-") {
        uid_t uid = isolated ? (uid_t)isolatedUid : (uid_t)atol(property(join(appDir(l, package), "info.properties"), "uid").c_str());
        if (uid < (uid_t)kFirstAppUid) die("no app uid for " + package);
        if (isolated && !isolatedIds(subordinate("/etc/subuid"))) die("no isolated uids: /etc/subuid has fewer than 11000 ids for this user");
        if (unshare(CLONE_NEWNS) != 0) { fputs(kAppArmorHint, stderr); return 1; }
        if (mount(nullptr, "/", nullptr, MS_REC | MS_SLAVE, nullptr) != 0) die("cannot make the sandbox's mounts private");
        std::string data = appDataDir(l, inst, package);
        struct stat st{};
        if (!isolated) {
            if (::stat(data.c_str(), &st) == 0 && st.st_uid != uid) chownTree(data, uid);  // the app's files are its own uid's (data from before the sandbox too)
            chmod(data.c_str(), 0700);
            // a system app (SettingsProvider) writes /data/system/users: its settings files and the ANDROID_IDs (read only, they were lost at every stop)
            if (property(join(appDir(l, package), "info.properties"), "system") == "true") chownTree(join(realPath(inst.dataDir), "system/users"), uid);
            nftw(realPath(inst.storageDir).c_str(), openStorageDir, 16, FTW_PHYS);
        } else {
            emptyDir(join(inst.tmpDir(), "sandbox-" + std::to_string(uid)));  // what an earlier process of this uid (another app's) left
        }
        for (const std::string& f : listDir(appDir(l, package)))  // its APKs readable by its uid (installs before cli/apps.cpp made them 0644)
            if (f.size() > 4 && f.substr(f.size() - 4) == ".apk") chmod(join(appDir(l, package), f).c_str(), 0644);
        // a launch's intent file (APKLAYER_INTENT_FILE, wherever its writer put it) goes with it into the app's own tmp, consumed as the app would
        const char* intentFile = getenv("APKLAYER_INTENT_FILE");
        std::optional<std::string> intent = intentFile ? readFile(intentFile) : std::nullopt;
        if (intent) unlink(intentFile);
        apply(appView(l, inst, package, uid, argv[0], isolated));
        if (intent) {
            std::string moved = join(inst.tmpDir(), "intent-" + std::to_string(getpid()) + ".properties");
            writeFile(moved, *intent);
            if (chown(moved.c_str(), uid, uid) != 0) die("cannot give the intent file to the app");
            setenv("APKLAYER_INTENT_FILE", moved.c_str(), 1);
        }
        // what the app's uid may not open but the user may hand it (GPU nodes, the granted home): apklayerd's broker (cli/broker.cpp, bridge/native/broker.c)
        // an isolated process has no broker: its view has no socket and its environment no variable
        if (!isolated && exists(daemonSocket(l))) setenv("APKLAYER_BROKER", daemonSocket(l).c_str(), 1);
        // the folders it may ask for (':'-separated): the granted home, the drives (apklayerd checks the app's storage permission on each request)
        std::string roots = homeAccess(l, inst, package) ? realPath(homeDir()) : "";
        for (const std::string& dir : driveRoots()) roots += (roots.empty() ? "" : ":") + dir;
        if (!isolated && !roots.empty()) setenv("APKLAYER_BROKER_HOME", roots.c_str(), 1);
        if (!isolated) setenv("APKLAYER_BROKER_LOG", appLogPath(inst, package).c_str(), 1);
        if (isolated) { unsetenv("APKLAYER_BROKER"); unsetenv("APKLAYER_BROKER_HOME"); unsetenv("APKLAYER_BROKER_LOG"); }
        // the host's shader caches (Mesa's, NVIDIA's under XDG_CACHE_HOME) in the app's own cache: the user's cache is not in the view
        setenv("XDG_CACHE_HOME", join(data, "cache/host").c_str(), 1);
        if (chdir(dir.c_str()) != 0 && chdir("/") != 0) die("no working directory in the sandbox");  // by path again: the old one is a handle into the hidden tree
        // never the user's own groups (1000 and the unmapped ones); an isolated process has its own gid only
        std::vector<gid_t> groups = isolated ? std::vector<gid_t>{uid} : appGroups(l, package, uid);
        if (setgroups(groups.size(), groups.data()) != 0 || setresgid(uid, uid, uid) != 0 || setresuid(uid, uid, uid) != 0) die("cannot become uid " + std::to_string(uid));
    }
    prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);  // and no capabilities after exec: the namespace's uids are not 0
    if (const char* preload = getenv("APKLAYER_SANDBOX_PRELOAD")) { setenv("LD_PRELOAD", preload, 1); unsetenv("APKLAYER_SANDBOX_PRELOAD"); }
    if (const char* storage = getenv("APKLAYER_SANDBOX_STORAGE")) { setenv("APKLAYER_STORAGE", storage, 1); unsetenv("APKLAYER_SANDBOX_STORAGE"); }
    std::vector<char*> pointers;
    for (std::string& a : argv) pointers.push_back(a.data());
    pointers.push_back(nullptr);
    execvp(pointers[0], pointers.data());
    die("cannot run " + argv[0] + ": " + strerror(errno));
}

bool grantPath(const Instance& inst, int pid, const std::string& path) {
    pid_t worker = fork();
    if (worker == 0) {
        int target = open(("/proc/" + std::to_string(pid) + "/ns/mnt").c_str(), O_RDONLY | O_CLOEXEC);
        if (target < 0 || !joinInstance(inst) || unshare(CLONE_NEWNS) != 0) { fprintf(stderr, "apklayer: cannot reach the app's view\n"); _exit(1); }
        // a mount namespace of the sandbox's own that still shows the host: the picked tree is cloned here, then moved into the app's view
        int tree = open_tree(AT_FDCWD, path.c_str(), OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC);
        if (tree < 0 || setns(target, CLONE_NEWNS) != 0) { fprintf(stderr, "apklayer: cannot hand %s over: %s\n", path.c_str(), strerror(errno)); _exit(1); }
        struct stat st{};
        makeMountPoint(path, fstat(tree, &st) == 0 && !S_ISDIR(st.st_mode));
        if (move_mount(tree, "", AT_FDCWD, path.c_str(), MOVE_MOUNT_F_EMPTY_PATH) != 0) { fprintf(stderr, "apklayer: cannot mount %s for the app: %s\n", path.c_str(), strerror(errno)); _exit(1); }
        _exit(0);
    }
    int st = 0;
    waitpid(worker, &st, 0);
    return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

// Runs `work` in a user namespace of its own (the instance's may be down): there the app uids are mapped and the user may read and chown them.
static bool asSandboxRoot(const std::function<bool()>& work) {
    int go[2], done[2];
    if (pipe2(go, O_CLOEXEC) != 0 || pipe2(done, O_CLOEXEC) != 0) die("pipe failed");
    pid_t worker = fork();
    if (worker == 0) {
        char byte;
        if (unshare(CLONE_NEWUSER) != 0) _exit(1);
        (void)!write(go[1], "x", 1);
        if (read(done[0], &byte, 1) != 1 || byte != 'y') _exit(1);
        _exit(work() ? 0 : 1);
    }
    char byte = 0;
    bool mapped = read(go[0], &byte, 1) == 1 && writeMaps(worker);
    (void)!write(done[1], mapped ? "y" : "n", 1);
    int status = 0;
    waitpid(worker, &status, 0);
    for (int fd : {go[0], go[1], done[0], done[1]}) close(fd);
    return mapped && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

void reclaim(const std::string& dir) {
    struct stat st{};
    if (lstat(dir.c_str(), &st) != 0 || st.st_uid == getuid()) return;
    if (!asSandboxRoot([&] { chownTree(dir, 1000); return true; })) fprintf(stderr, "apklayer: cannot take %s back from the sandbox's uids\n", dir.c_str());
}

static void addSizes(const std::string& dir, bool cache, int depth, uint64_t out[2]) {
    for (const std::string& name : listDir(dir)) {
        const std::string path = dir + "/" + name;
        struct stat st{};
        if (lstat(path.c_str(), &st) != 0) continue;  // links are not followed: an app's own could point anywhere
        bool cached = cache || (depth < 2 && (name == "cache" || name == "code_cache"));  // app/cache, device/code_cache, ...
        if (S_ISDIR(st.st_mode)) addSizes(path, cached, depth + 1, out);
        else if (S_ISREG(st.st_mode)) { out[0] += (uint64_t)st.st_size; if (cached) out[1] += (uint64_t)st.st_size; }
    }
}

bool printDataSizes(const std::vector<std::pair<std::string, std::string>>& apps) {
    return asSandboxRoot([&] {
        for (const auto& [name, dir] : apps) {
            uint64_t sizes[2] = {0, 0};
            addSizes(dir, false, 0, sizes);
            printf("%s %llu %llu\n", name.c_str(), (unsigned long long)sizes[0], (unsigned long long)sizes[1]);
        }
        return fflush(stdout) == 0;
    });
}

}  // namespace apklayer
