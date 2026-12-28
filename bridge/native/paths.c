/* Android's fixed paths for the desktop (PLAN archive P7.1 step 0.3). Android libraries read /system, /vendor, /apex, /etc/task_profiles.json,
 * /dev/binder ... A desktop has none of them, and an instance (PLAN archive P9) must not share them. This overlays them from the
 * instance's Android root: a path under a known prefix is served from $APKLAYER_ANDROID_ROOT/<path> (else <native>/android-root)
 * when that file exists there, otherwise the host's own file is used, so nothing the host needs is hidden. Installed into
 * bionic_translation's libc (open, fopen, stat, lstat, fstatat) through its apply_path_overrides hook. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <stdbool.h>
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static const char *const prefixes[] = {
    "/system/", "/vendor/", "/product/", "/system_ext/", "/odm/", "/apex/", "/data/", "/etc/", "/linkerconfig/", NULL,
};

/* The environment is read once, when this library loads: the path layer runs inside every stat/open, also while another thread's setenv
 * (GeckoView's mozglue sets variables from its own threads) reallocates environ, and a getenv walking the freed array crashed the JVM. */
static char root_buf[PATH_MAX];
static const char *inst_env, *own_env, *angle_env, *storage_env = "", *data_env = "", *host_binder_env, *host_hwbinder_env;
static int debug_env;
static int proc_verdict_cache_env;  /* APKLAYER_PROC_VERDICT_CACHE=on: the verdict for a /proc/<pid> is kept for 2 s while the pid's /proc directory is the same one (apklayer_proc_pid_hidden) */
static int own_cgroup_cache_env = 1;  /* APKLAYER_PROC_CGROUP_CACHE=off: the own cgroup is read again for every /proc/<pid> probe (apklayer_proc_pid_hidden) */

static const char *copy_env(const char *name, const char *fallback) { const char *v = getenv(name); return v ? strdup(v) : fallback; }

static void own_data_from_env(void);

__attribute__((constructor)) static void read_env(void)
{
    const char *e = getenv("APKLAYER_ANDROID_ROOT"), *n = getenv("APKLAYER_NATIVE");
    if (e) snprintf(root_buf, sizeof root_buf, "%s", e);
    else if (n) snprintf(root_buf, sizeof root_buf, "%s/android-root", n);
    /* the kernel's spelling (readlink of /proc/self/fd/N): a root under a symlink (the deb's runtime/current) must match it, or
     * apklayer_android_spelling misses and the guest linker finds no ld.config section for /system/bin/arm64/app_process64 */
    char real[PATH_MAX];
    if (root_buf[0] && realpath(root_buf, real)) snprintf(root_buf, sizeof root_buf, "%s", real);
    inst_env = copy_env("APKLAYER_INSTANCE", NULL);
    host_binder_env = copy_env("APKLAYER_HOST_BINDER", NULL);
    host_hwbinder_env = copy_env("APKLAYER_HOST_HWBINDER", NULL);
    own_env = copy_env("APKLAYER_INSTANCE_ROOT", NULL);
    angle_env = copy_env("APKLAYER_ANGLE_LIBS", NULL);
    storage_env = copy_env("APKLAYER_STORAGE", "");
    data_env = copy_env("APKLAYER_DATA", "");
    debug_env = getenv("APKLAYER_PATHS_DEBUG") != NULL;
    { const char *c = getenv("APKLAYER_PROC_VERDICT_CACHE"); proc_verdict_cache_env = c && !strcmp(c, "on"); }
    { const char *c = getenv("APKLAYER_PROC_CGROUP_CACHE"); own_cgroup_cache_env = !(c && !strcmp(c, "off")); }
    own_data_from_env();
}

static const char *root(void) { return root_buf; }

/* An instance other than "default" has its own binder contexts: /dev/<name> is /dev/binderfs/<name>-<instance>
 * (created by tools/host-setup/binder.sh <instance>), so two instances never share a servicemanager.
 * /dev/host_binder and /dev/host_hwbinder are the host contexts of libbinder and libhwbinder (docs/HALIUM.md): the device's binder and
 * hwbinder named by $APKLAYER_HOST_BINDER and $APKLAYER_HOST_HWBINDER. */
static bool binder_device(char **path)
{
    static const char *const names[] = { "binder", "hwbinder", "vndbinder", NULL };
    const char *inst = inst_env;
    if (!strcmp(*path, "/dev/host_binder") && host_binder_env && host_binder_env[0]) return (*path = strdup(host_binder_env)) != NULL;
    if (!strcmp(*path, "/dev/host_hwbinder") && host_hwbinder_env && host_hwbinder_env[0]) return (*path = strdup(host_hwbinder_env)) != NULL;
    if (!inst || !inst[0] || !strcmp(inst, "default") || strncmp(*path, "/dev/", 5)) return false;
    for (int i = 0; names[i]; i++) {
        if (strcmp(*path + 5, names[i])) continue;
        char *mapped;
        if (asprintf(&mapped, "/dev/binderfs/%s-%s", names[i], inst) < 0) return false;
        *path = mapped;
        return true;
    }
    return false;
}

/* /storage/<uuid>[/...] of a removable drive: its link in the storage directory resolved here, so the volume's root is the drive's directory and
 * not a symlink (a scanner's walk from the root, which follows no links, stops at one). rest is "/<uuid>..." */
static bool drive_path(const char *storage, const char *rest, char **mapped)
{
    if (rest[0] != '/' || !rest[1] || !strncmp(rest, "/emulated", 9)) return false;
    const char *slash = strchr(rest + 1, '/');
    size_t k = slash ? (size_t)(slash - rest) : strlen(rest);
    char link[4096], target[4096];
    if (snprintf(link, sizeof link, "%s%.*s", storage, (int)k, rest) >= (int)sizeof link) return false;
    ssize_t t = readlink(link, target, sizeof target - 1);
    if (t <= 0 || target[0] != '/') return false;
    target[t] = 0;
    return asprintf(mapped, "%s%s", target, rest + k) >= 0;
}

/* Android's storage paths are the instance's storage directory ($APKLAYER_STORAGE, cli/layout): /storage/emulated/0 as on a device (MediaProvider
 * reads volume and relative path from that spelling), and its other names /sdcard and /data/media/0; a removable drive's /mnt/media_rw/<uuid> is its
 * /storage/<uuid> (a link to the desktop's mount, HostVolumes.Removable). Mapped whether or not the file exists yet. */
static void storage_links(const char *storage)
{   /* /storage/self/primary -> /storage/emulated/0 and /sdcard -> /storage/self/primary, as links in the storage directory (readlink says Android's text: apklayer_virtual_readlink) */
    static int done;
    char dir[PATH_MAX], link[PATH_MAX];
    if (__atomic_exchange_n(&done, 1, __ATOMIC_ACQ_REL)) return;
    snprintf(dir, sizeof dir, "%s/self", storage);
    syscall(SYS_mkdirat, AT_FDCWD, dir, 0755);
    snprintf(link, sizeof link, "%s/primary", dir);
    syscall(SYS_symlinkat, "../emulated/0", AT_FDCWD, link);
    snprintf(link, sizeof link, "%s/.sdcard", dir);
    syscall(SYS_symlinkat, "primary", AT_FDCWD, link);
}

static bool storage_path(char **path)
{
    static const char *const names[][2] = { { "/storage", "" }, { "/sdcard", "/self/.sdcard" }, { "/data/media/0", "/emulated/0" }, { "/mnt/media_rw", "" } };
    const char *storage = storage_env;
    if (!storage[0]) return false;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        size_t n = strlen(names[i][0]);
        if (strncmp(*path, names[i][0], n) || ((*path)[n] && (*path)[n] != '/')) continue;
        char *mapped;
        if (i < 2) storage_links(storage);
        if (!names[i][1][0] && drive_path(storage, *path + n, &mapped)) { *path = mapped; return true; }
        if (asprintf(&mapped, "%s%s%s", storage, names[i][1], *path + n) < 0) return false;
        *path = mapped;
        return true;
    }
    return false;
}

/* The rest of /data is the instance's ($APKLAYER_DATA, cli/layout: seeded from the Android root's data/): keystore2's database and other state
 * never land in the native directory that all instances share. */
static bool data_path(char **path)
{
    const char *data = data_env;
    if (!data[0] || strncmp(*path, "/data", 5) || ((*path)[5] && (*path)[5] != '/')) return false;
    char *mapped;
    if (asprintf(&mapped, "%s%s", data, *path + 5) < 0) return false;
    *path = mapped;
    return true;
}

/* The app's own data directories under Android's spellings (/data/data/<pkg>, /data/user/0/<pkg>, /data/user_de/0/<pkg>): apps and their native code
 * hard-code them. Set once the process knows its package (apklayer_map_own_data: AppEnvironment through the shim; a spare learns it late), and
 * inherited by the programs it runs through APKLAYER_OWN_DATA=<pkg>:<uid>[,<gid>...]:<root> (exec_preload.c adds it to every exec). <root> is the app's
 * data tree (cli/layout appData): app/ is its data dir, device/ its device-protected one. Other packages' stay in the instance's /data (data_path), where
 * they do not exist. <uid> is its Android uid: without the sandbox the process runs as the user, and Android code is told the app uid (its ids,
 * the owner of the user's files: bionic_translation 0056) and the supplementary <gid>s zygote gives an app (getgroups: 0061); under the sandbox
 * the real ids are the app's and nothing changes. */
struct own_data { char *env, *pkg, *dir, *device, *apps; const char *libabi; long uid; int ngroups; gid_t groups[16]; };
static struct own_data *own_data;
static void load_scoped_links(const struct own_data *o);

/* the app uid bionic code sees, or -1 (none known, or the real uid is the app's: the sandbox) */
long apklayer_app_uid(void)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    return o && o->uid >= 0 && (uid_t)o->uid != getuid() ? o->uid : -1;
}

/* The same immutable app groups handed to bionic; -1 means the kernel already owns this process's identity. */
int apklayer_app_groups(gid_t *out, size_t capacity)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!o || o->uid < 0 || (uid_t)o->uid == getuid()) return -1;
    if (!capacity) return o->ngroups;
    if (capacity < (size_t)o->ngroups) { errno = EINVAL; return -1; }
    memcpy(out, o->groups, o->ngroups * sizeof *out);
    return o->ngroups;
}

/* into bionic_translation's libc once it is loaded (also from apklayer_install_path_layer) */
static void push_app_uid(void)
{
    void (*set)(long) = dlsym(RTLD_DEFAULT, "libc_bio_set_app_uid");
    void (*set_groups)(int, const gid_t *) = dlsym(RTLD_DEFAULT, "libc_bio_set_app_groups");
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    long uid = apklayer_app_uid();
    if (set && uid >= 0) set(uid);
    if (set_groups && uid >= 0) set_groups(o->ngroups, o->groups);
}

/* link -> target, replacing a link that points elsewhere (an instance dir copied from another keeps absolute links into the first one: the app would write there) */
static void relink(const char *target, const char *link)
{
    char cur[PATH_MAX], *tmp = NULL;
    ssize_t n = syscall(SYS_readlinkat, AT_FDCWD, link, cur, sizeof cur - 1);
    if (n >= 0) { cur[n] = 0; if (!strcmp(cur, target)) return; }
    if (syscall(SYS_symlinkat, target, AT_FDCWD, link) == 0 || errno != EEXIST || n < 0) return;  /* n < 0: not a link (a directory stays) */
    if (asprintf(&tmp, "%s.%ld.tmp", link, (long)getpid()) >= 0) {
        if (syscall(SYS_symlinkat, target, AT_FDCWD, tmp) == 0 && syscall(SYS_renameat, AT_FDCWD, tmp, AT_FDCWD, link)) syscall(SYS_unlinkat, AT_FDCWD, tmp, 0);
        free(tmp);
    }
}

/* Android's lib/<abi> directory name of the app's native libraries, as HostBuild.appAbi names them for the ApplicationInfo: the host's ABI, arm64 when
 * the app's code goes through the native bridge (info.properties nativeRoute=bridge-arm64). A mismatch tells the app its library is not where
 * nativeLibraryDir says (PairIP's VM in Minecraft decrypts garbage and crashes). */
static const char *installed_lib_abi(const char *apps)
{
#if defined(__x86_64__) || defined(__i386__)
    const char *host = sizeof(void *) == 8 ? "x86_64" : "x86";
    char *props = NULL, line[256];
    if (!apps || asprintf(&props, "%s/info.properties", apps) < 0) return host;
    FILE *f = fopen(props, "re");
    free(props);
    if (!f) return host;
    const char *abi = host;
    while (fgets(line, sizeof line, f))
        if (!strncmp(line, "nativeRoute=bridge-arm64", 24)) { abi = "arm64"; break; }
        else if (!strncmp(line, "nativeRoute=bridge-arm", 22)) { abi = "arm"; break; }
    fclose(f);
    return abi;
#else
    (void)apps;
    return sizeof(void *) == 8 ? "arm64" : "arm";
#endif
}

/* groups: the app's supplementary gids, comma separated ("" or NULL: none) */
void apklayer_map_own_data(const char *pkg, long uid, const char *groups, const char *root)
{
    struct own_data *o = calloc(1, sizeof *o);
    if (!groups) groups = "";
    if (!o || strchr(pkg, ':') || strchr(groups, ':') || asprintf(&o->env, "APKLAYER_OWN_DATA=%s:%ld%s%s:%s", pkg, uid, *groups ? "," : "", groups, root) < 0
        || !(o->pkg = strdup(pkg)) || asprintf(&o->dir, "%s/app", root) < 0 || asprintf(&o->device, "%s/device", root) < 0) return;
    o->uid = uid;
    {   /* the installed code, <dataHome>/apklayer/apps/<pkg> (base.apk, splits, lib/), from the data root <dataHome>/apklayer/<n>/app-data/<pkg>: for own_apk_path */
        char *tail = NULL;
        if (asprintf(&tail, "/app-data/%s", pkg) >= 0) {
            size_t n = strlen(root), t = strlen(tail);
            if (n > t && !strcmp(root + n - t, tail)) {
                char *top = strndup(root, n - t);          /* <dataHome>/apklayer/<n> */
                char *slash = top ? strrchr(top, '/') : NULL;
                if (slash) { *slash = 0; if (asprintf(&o->apps, "%s/apps/%s", top, pkg) < 0) o->apps = NULL; }
                free(top);
            }
            free(tail);
        }
    }
    o->libabi = installed_lib_abi(o->apps);
    for (char *end; *groups && o->ngroups < (int)(sizeof o->groups / sizeof *o->groups); groups = end + (*end == ',')) {
        o->groups[o->ngroups] = (gid_t)strtoul(groups, &end, 10);
        if (end == groups || (*end && *end != ',')) break;
        o->ngroups++;
    }
    __atomic_store_n(&own_data, o, __ATOMIC_RELEASE);  /* every thread's file calls read it: published whole, an earlier one stays allocated (a reader may hold it) */
    push_app_uid();
    load_scoped_links(o);
    {   /* ActivityThread's Os.setenv("TMPDIR", cache dir): the app's own, not a host tool's (this runs only once the process knows its package) */
        int (*set)(const char *, const char *, int) = dlsym(RTLD_DEFAULT, "bionic_setenv");
        char *cache = NULL, *tmp = NULL;
        if (set && asprintf(&cache, "%s/cache", o->dir) >= 0) mkdir(cache, 0771);
        if (set && asprintf(&tmp, "/data/user/0/%s/cache", pkg) >= 0) set("TMPDIR", tmp, 1);
        free(cache); free(tmp);
    }
    {   /* AT_EXECFN names the JDK's java in the stack's string: an app process reads app_process64 (proc_task.c, the preload's) */
        extern void apklayer_proc_rewrite_execfn(void) __attribute__((weak));
        if (apklayer_proc_rewrite_execfn) apklayer_proc_rewrite_execfn();
    }
    /* and in the instance's /data as directories, as on Android: a walk that reaches them component by component (mkdir -p: /data/data, then
     * "com.termux" relative to it) lands in the app's tree, not in a new one (errors ignored: the sandbox's view has its own) */
    const char *links[][3] = { {"data", "", o->dir}, {"user", "/0", o->dir}, {"user_de", "/0", o->device} };
    {   /* /data/data is a link to /data/user/0 on Android (lstat, readlink and realpath say so: apklayer_virtual_readlink); an older instance's directory is emptied of its links first */
        char *dl = NULL;
        struct stat st;
        if (data_env[0] && asprintf(&dl, "%s/data", data_env) >= 0) {
            if (lstat(dl, &st) == 0 && S_ISDIR(st.st_mode)) {
                DIR *d = opendir(dl);
                for (struct dirent *e; d && (e = readdir(d));) {
                    char *entry = NULL;
                    if (e->d_name[0] != '.' && asprintf(&entry, "%s/%s", dl, e->d_name) >= 0 && lstat(entry, &st) == 0 && S_ISLNK(st.st_mode)) unlink(entry);
                    free(entry);
                }
                if (d) closedir(d);
                rmdir(dl);
            }
            char *user = NULL;
            if (asprintf(&user, "%s/user/0", data_env) >= 0) { char *top = NULL; if (asprintf(&top, "%s/user", data_env) >= 0) mkdir(top, 0771); mkdir(user, 0771); free(top); free(user); }
            symlink("user/0", dl);  /* EEXIST: another process of the app made it, or the directory has files in it and stays (then it holds this app's link, as before) */
            if (lstat(dl, &st) == 0 && S_ISDIR(st.st_mode)) {
                char *own = NULL;
                if (asprintf(&own, "%s/%s", dl, pkg) >= 0) relink(o->dir, own);
                free(own);
            }
            free(dl);
        }
    }
    for (int i = 1; data_env[0] && i < 3; i++) {
        char *top = NULL, *dir = NULL, *link = NULL;
        if (asprintf(&top, "%s/%s", data_env, links[i][0]) >= 0) mkdir(top, 0771);
        if (asprintf(&dir, "%s/%s%s", data_env, links[i][0], links[i][1]) >= 0) mkdir(dir, 0771);
        if (asprintf(&link, "%s/%s%s/%s", data_env, links[i][0], links[i][1], pkg) >= 0) relink(links[i][2], link);
        free(top);
        free(dir);
        free(link);
    }
}

/* "APKLAYER_OWN_DATA=<pkg>:<uid>[,<gid>...]:<root>" for a child's environment, or NULL */
const char *apklayer_own_data_env(void)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    return o ? o->env : NULL;
}

static void own_data_from_env(void)
{
    char *v = getenv("APKLAYER_OWN_DATA"), *colon = v ? strchr(v, ':') : NULL, *end;
    if (!colon || colon == v) return;
    long uid = strtol(colon + 1, &end, 10);
    char *groups = *end == ',' ? end + 1 : end, *root = strchr(groups, ':');  /* <uid>[,<gid>...]:<root> */
    if (end == colon + 1 || !root || (*end != ',' && *end != ':') || !root[1]) return;
    char *pkg = strndup(v, (size_t)(colon - v)), *gids = strndup(groups, (size_t)(root - groups));
    if (pkg && gids) apklayer_map_own_data(pkg, uid, gids, root + 1);
    free(pkg);
    free(gids);
}

static bool own_data_path(char **path)
{
    static const char *const spellings[] = { "/data/data/", "/data/user/0/", "/data/user_de/0/" };
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!o) return false;
    for (int i = 0; i < 3; i++) {
        size_t n = strlen(spellings[i]), k = strlen(o->pkg);
        if (strncmp(*path, spellings[i], n)) continue;
        const char *rest = *path + n;
        if (strncmp(rest, o->pkg, k) || (rest[k] && rest[k] != '/')) return false;
        char *mapped;
        if (asprintf(&mapped, "%s%s", i == 2 ? o->device : o->dir, rest + k) < 0) return false;
        *path = mapped;
        return true;
    }
    return false;
}

/* The app's own data prefixes as plain strings (raw_syscall.c's libc-free handler maps /data/data/<pkg> with them): false before the process knows its package. */
bool apklayer_own_data_paths(char *pkg, size_t pn, char *dir, size_t dn, char *device, size_t vn)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!o || !o->dir || !o->device || strlen(o->pkg) >= pn || strlen(o->dir) >= dn || strlen(o->device) >= vn) return false;
    strcpy(pkg, o->pkg);
    strcpy(dir, o->dir);
    strcpy(device, o->device);
    return true;
}

/* The app's installed code under Android's spelling: /data/app/~~<tag>/<pkg>-<tag>/base.apk, split_<name>.apk, lib/<abi>/<lib>.so (Android 11+; the tag is random there
 * and any here). The installer keeps base.apk, the splits and a flat lib/ in <dataHome>/apklayer/apps/<pkg>, so this maps the first two as they are and lib/<abi>/x
 * to lib/x. Only the app's own package. Always on: no other file has such a name; whether the app is shown these spellings (ApplicationInfo.sourceDir, nativeLibraryDir)
 * is the Java side's APKLAYER_APK_PATHS=android (AppEnvironment). */
static bool own_apk_path(char **path)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!o || !o->apps || strncmp(*path, "/data/app/~~", 12)) return false;
    const char *dir = strchr(*path + 12, '/');
    if (!dir) return false;
    dir++;
    size_t k = strlen(o->pkg);
    if (strncmp(dir, o->pkg, k) || dir[k] != '-') return false;
    const char *rest = strchr(dir, '/');
    rest = rest ? rest : "";
    char *mapped;
    if (!strncmp(rest, "/lib", 4) && (!rest[4] || rest[4] == '/')) {        /* lib or lib/<abi>[/...] */
        const char *abi = rest[4] == '/' ? strchr(rest + 5, '/') : NULL;
        if (asprintf(&mapped, "%s/lib%s", o->apps, abi ? abi : "") < 0) return false;
    } else if (asprintf(&mapped, "%s%s", o->apps, rest) < 0) return false;
    *path = mapped;
    return true;
}

/* /system/bin/linker64 is the file of Android code's linker, bionic_translation's libdl (its getauxval(AT_BASE), 0054): hook libraries
 * (bytehook) read the linker's .symtab from it */
static bool linker_path(char **path)
{
    Dl_info linker;
    void *entry;
    char *mapped;
    if (strcmp(*path, sizeof(void *) == 8 ? "/system/bin/linker64" : "/system/bin/linker")) return false;
    if (!(entry = dlsym(RTLD_DEFAULT, "bionic_getauxval")) || !dladdr(entry, &linker) || !linker.dli_fname) return false;
    if (!(mapped = strdup(linker.dli_fname))) return false;
    *path = mapped;
    return true;
}

/* What Android shows an app of /proc: hidepid=invisible, only the processes of its own uid. Here every process of the desktop is in /proc, and
 * Tencent ACE (PGR, Endfield) stats, lstats and reads the cmdline of Firefox, the hub and others. An app process (own_data set) sees as its own
 * the processes in its cgroup (the app's systemd scope: its JVM, translator threads, children); another pid's /proc/<pid>[/...] is ENOENT. Not hidden:
 * /proc, /proc/self, /proc/thread-self and everything not numeric. The kernel's own answer is read with raw syscalls (the wrappers call this).
 * APKLAYER_PROC_VIEW=host turns it off. Without a scope for the app (no systemd) nothing is hidden: every process shares the cgroup. */
__thread volatile int apklayer_proc_raw;  /* set while the filter itself reads a cgroup: proc_view.c must not project that read (it judges processes by the real value) */
static int cgroup_read(long pid, char *out, size_t n)
{
    char p[48];
    snprintf(p, sizeof p, "/proc/%ld/cgroup", pid);
    apklayer_proc_raw = 1;
    int fd = (int)syscall(SYS_openat, AT_FDCWD, p, O_RDONLY | O_CLOEXEC);
    apklayer_proc_raw = 0;
    if (fd < 0) return -1;
    ssize_t r = read(fd, out, n - 1);
    close(fd);
    if (r < 0) return -1;
    out[r] = 0;
    return 0;
}

/* apklayer patch (r13 hostside): the process's own cgroup, read at most once per second instead of once per /proc/<pid> probe. Tencent ACE walks /proc of the whole
 * desktop on a thread of its own (Endfield on mp100: thread "Thread-1854", 3.8% of all samples of the process, 14.5% of a core, kernel path walks and readlinks);
 * each hidden-pid check opened, read and closed /proc/<own pid>/cgroup (3 syscalls) next to the same three for the probed pid. A process's scope does not change
 * while it runs (systemd places the app's scope before the JVM starts; a re-read after 1 s catches a move anyway). Lock-free seqlock, signal-safe: a reader that sees
 * a write in progress reads the file itself. Cached only on success. APKLAYER_PROC_CGROUP_CACHE=off reads it every time. */
static struct { unsigned seq; long pid; long long until_ms; char text[1024]; } own_cg;
static int own_cgroup(long pid, char *out, size_t n)
{
    if (!own_cgroup_cache_env) return cgroup_read(pid, out, n);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
    long long now = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
    unsigned s1 = __atomic_load_n(&own_cg.seq, __ATOMIC_ACQUIRE);
    if (!(s1 & 1) && own_cg.pid == pid && now < own_cg.until_ms) {
        size_t len = strnlen(own_cg.text, sizeof own_cg.text - 1);
        if (len < n) {
            memcpy(out, own_cg.text, len); out[len] = 0;
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&own_cg.seq, __ATOMIC_RELAXED) == s1) return 0;
        }
    }
    if (cgroup_read(pid, out, n)) return -1;
    unsigned s = __atomic_load_n(&own_cg.seq, __ATOMIC_RELAXED);
    if (!(s & 1) && strlen(out) < sizeof own_cg.text && __atomic_compare_exchange_n(&own_cg.seq, &s, s + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        __atomic_thread_fence(__ATOMIC_RELEASE);  /* the odd seq is visible before the data stores (an acquire-only RMW does not order later stores on arm64) */
        own_cg.pid = pid; own_cg.until_ms = now + 1000;
        strcpy(own_cg.text, out);
        __atomic_store_n(&own_cg.seq, s + 2, __ATOMIC_RELEASE);
    }
    return 0;
}

/* apklayer's own tooling that shares the app's scope: the `apklayer run` wrapper and the CLI it started live in the app's systemd scope next to the app's JVMs, and
 * their command lines name the host (`/usr/lib/apklayer/cli/apklayer --no-daemon --instance default run <package>`). Android shows an app its own processes only: the
 * app's JVMs (java) stay, the host's tools (an executable named apklayer*) do not. Raw syscall: the wrappers call this. */
static int host_tool_process(long pid)
{
    char path[48], exe[PATH_MAX];
    snprintf(path, sizeof path, "/proc/%ld/exe", pid);
    long n = syscall(SYS_readlinkat, AT_FDCWD, path, exe, sizeof exe - 1);
    if (n <= 0) return 0;
    exe[n] = 0;
    const char *base = strrchr(exe, '/');
    base = base ? base + 1 : exe;
    return !strncmp(base, "apklayer", 8);
}

/* apklayer patch (r14 vkhal): per-pid verdict cache. The anti-cheat's /proc scan (Tencent ACE, thread "Thread-1854": 3.8% of the samples of Endfield, mp100) lists
 * /proc and probes every pid again and again; each probe cost the pid's cgroup (open, read, close) and, for an app process, its exe (readlink). A verdict is
 * kept for kVerdictTtlMs, keyed by the pid AND the identity of its /proc/<pid> directory: one newfstatat of the directory returns its ctime, which the kernel
 * sets when the dentry's inode is made; a process that exits drops the dentry (d_invalidate in proc_flush_pid) and a reused pid gets a new inode with a new
 * ctime, so a pid reused after the entry was made misses (it would need the same ctime tick, 1-4 ms, within the TTL, and a pid wrap-around in between). A
 * stat that fails (the process is gone) never uses the cache. What the TTL can miss: a process of the same pid that moves cgroup or execs another binary within
 * 2 s. Direct-mapped table, one seqlock per slot (signal-safe, lock-free); the own pid is part of the key (a fork child has its own cgroup read). Default off. */
#define VERDICT_SLOTS 2048
#define VERDICT_TTL_MS 2000
static struct verdict { unsigned seq; long pid, self; long long sec, until_ms; long nsec; int hidden; } verdicts[VERDICT_SLOTS];

static int stamp_pid_dir(long pid, long long *sec, long *nsec)
{
    char p[32];
    struct stat st;
    snprintf(p, sizeof p, "/proc/%ld", pid);
    apklayer_proc_raw = 1;
    long r = syscall(SYS_newfstatat, AT_FDCWD, p, &st, 0);
    apklayer_proc_raw = 0;
    if (r) return -1;
    *sec = st.st_ctim.tv_sec; *nsec = st.st_ctim.tv_nsec;
    return 0;
}

static int verdict_lookup(long pid, long self, long long sec, long nsec, long long now, int *hidden)
{
    struct verdict *v = &verdicts[pid & (VERDICT_SLOTS - 1)];
    unsigned s1 = __atomic_load_n(&v->seq, __ATOMIC_ACQUIRE);
    if (s1 & 1) return 0;
    long vp = v->pid, vs = v->self, vn = v->nsec; long long vsec = v->sec, vu = v->until_ms; int vh = v->hidden;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&v->seq, __ATOMIC_RELAXED) != s1) return 0;
    if (vp != pid || vs != self || vsec != sec || vn != nsec || now >= vu) return 0;
    *hidden = vh;
    return 1;
}

static void verdict_store(long pid, long self, long long sec, long nsec, long long now, int hidden)
{
    struct verdict *v = &verdicts[pid & (VERDICT_SLOTS - 1)];
    unsigned s = __atomic_load_n(&v->seq, __ATOMIC_RELAXED);
    if ((s & 1) || !__atomic_compare_exchange_n(&v->seq, &s, s + 1, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) return;
    __atomic_thread_fence(__ATOMIC_RELEASE);  /* as in own_cgroup */
    v->pid = pid; v->self = self; v->sec = sec; v->nsec = nsec; v->until_ms = now + VERDICT_TTL_MS; v->hidden = hidden;
    __atomic_store_n(&v->seq, s + 2, __ATOMIC_RELEASE);
}

/* whether /proc/<pid> (the digits at *name, ended by '/' or the end) is a process of another app or of the desktop */
int apklayer_proc_pid_hidden(const char *name)
{
    static int host_view = -1;
    if (host_view < 0) { const char *v = getenv("APKLAYER_PROC_VIEW"); host_view = v && !strcmp(v, "host"); }
    static __thread volatile int busy;  /* volatile: GCC drops the store of a non-escaping local around the call (systemd-run recursed to SIGSEGV); the cgroup read below is a path call of its own (the preload wraps syscall) */
    if (host_view || busy || !__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) return 0;
    char *end;
    long pid = strtol(name, &end, 10);
    if (end == name || (*end && *end != '/')) return 0;
    long self = getpid();
    if (pid == self) return 0;
    char mine[1024], theirs[1024];
    busy = 1;
    int hidden, stamped = 0;
    long long sec = 0, now = 0;
    long nsec = 0;
    if (proc_verdict_cache_env && !stamp_pid_dir(pid, &sec, &nsec)) {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC_COARSE, &ts);
        now = (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
        if (verdict_lookup(pid, self, sec, nsec, now, &hidden)) { busy = 0; return hidden; }
        stamped = 1;
    }
    hidden = !own_cgroup(self, mine, sizeof mine) && strstr(mine, "/") && (cgroup_read(pid, theirs, sizeof theirs) || strcmp(mine, theirs));
    if (!hidden) hidden = host_tool_process(pid);  /* same scope: the app's own JVMs stay, the host's tools go */
    if (stamped) verdict_store(pid, self, sec, nsec, now, hidden);
    busy = 0;
    return hidden;
}

/* whether the directory `dirfd` (AT_FDCWD: the working directory) is /proc */
int apklayer_proc_is_dir(int dirfd)
{
    static __thread volatile int busy;  /* volatile: see apklayer_proc_pid_hidden */
    struct stat here, proc;
    if (busy) return 0;
    busy = 1;
    int is = syscall(SYS_newfstatat, dirfd, "", &here, AT_EMPTY_PATH) == 0 && syscall(SYS_newfstatat, AT_FDCWD, "/proc", &proc, 0) == 0
        && here.st_ino == proc.st_ino && here.st_dev == proc.st_dev;
    busy = 0;
    return is;
}

/* /proc/<pid>[/...] under any spelling: "//", "/./", "/../" collapsed, a prefix through /proc/self/root (or <own pid>, thread-self) stripped. `rel` is a path
 * under /proc already (no leading slash). Hidden only when its first component is a number of a process outside the app's view. */
static int proc_rel_hidden(const char *rel)
{
    while (*rel == '/') rel++;
    return *rel >= '0' && *rel <= '9' && apklayer_proc_pid_hidden(rel);
}

extern int apklayer_proc_map_hidden(int dirfd, const char *path) __attribute__((weak));

int apklayer_proc_hidden(const char *path)
{
    if (apklayer_proc_map_hidden && apklayer_proc_map_hidden(AT_FDCWD, path)) return 1;
    if (!path) return 0;
    if (path[0] != '/') {  /* relative to the working directory: /proc itself ("1/status"), or / ("proc/1/status") */
        const char *c = path;
        while (!strncmp(c, "./", 2)) c += 2;
        if (!strncmp(c, "proc/", 5) && c[5] >= '0' && c[5] <= '9') {
            struct stat root, here;
            static __thread volatile int busy_cwd;
            if (busy_cwd) return 0;
            busy_cwd = 1;
            int at_root = syscall(SYS_newfstatat, AT_FDCWD, ".", &here, 0) == 0 && syscall(SYS_newfstatat, AT_FDCWD, "/", &root, 0) == 0 && here.st_ino == root.st_ino && here.st_dev == root.st_dev;
            busy_cwd = 0;
            return at_root && proc_rel_hidden(c + 5);
        }
        return *c >= '0' && *c <= '9' && apklayer_proc_is_dir(AT_FDCWD) && proc_rel_hidden(c);
    }
    size_t len = strlen(path);
    if (len < 6 || len >= PATH_MAX || !strstr(path, "proc")) return 0;
    char norm[PATH_MAX], *w = norm;  /* the path with its dots and repeated slashes resolved, textually */
    for (const char *r = path; *r;) {
        if (*r == '/') { while (*r == '/') r++; if (r[0] == '.' && (r[1] == '/' || !r[1])) { r++; continue; } 
            if (r[0] == '.' && r[1] == '.' && (r[2] == '/' || !r[2])) { r += 2; while (w > norm && *--w != '/') ; continue; }
            *w++ = '/'; continue; }
        *w++ = *r++;
    }
    *w = 0;
    const char *p = norm;
    for (int hops = 0; hops < 4 && !strncmp(p, "/proc/", 6); hops++) {
        const char *rest = p + 6;
        if (*rest >= '0' && *rest <= '9' && !(hops == 0 && 0)) {
            char self[16];
            snprintf(self, sizeof self, "%ld/", (long)getpid());
            if (!strncmp(rest, self, strlen(self)) && !strncmp(rest + strlen(self), "root/", 5)) { p = rest + strlen(self) + 4; continue; }
            return apklayer_proc_pid_hidden(rest);
        }
        if (!strncmp(rest, "self/root/", 10)) { p = rest + 9; continue; }
        if (!strncmp(rest, "thread-self/root/", 17)) { p = rest + 16; continue; }
        return 0;
    }
    return 0;
}

/* an *at call's path: relative to a directory fd that is /proc (opendir + openat/fstatat "1/status"), or absolute/cwd-relative as above. A path relative to /proc
 * is judged as the absolute one it names ("self/../1" is /proc/1, "../proc/1" too), so the textual rules above apply to it as they do to /proc/<path>. */
static int other_scoped_at(int dirfd, const char *path);

int apklayer_proc_hidden_at(int dirfd, const char *path)
{
    if (apklayer_proc_map_hidden && apklayer_proc_map_hidden(dirfd, path)) return 1;
    if (other_scoped_at(dirfd, path)) return 1;
    if (!path || path[0] == '/' || dirfd == AT_FDCWD) return apklayer_proc_hidden(path);
    if (!*path) return 0;  /* AT_EMPTY_PATH: the open descriptor itself (glibc's fstat is fstatat(fd, "", AT_EMPTY_PATH)), no name to hide */
    char abs[PATH_MAX];
    if (strlen(path) + 7 >= sizeof abs || !apklayer_proc_is_dir(dirfd)) return 0;
    snprintf(abs, sizeof abs, "/proc/%s", path);
    return apklayer_proc_hidden(abs);
}

bool apklayer_apply_path_overrides(char **path);

/* Other packages' data is not an app's to see: Android's /data/data is not listable for an app and another package's directory is not reachable. The instance's
 * /data/data (data_env/data) holds a link for every installed package, so without this an app lists them all. Applies to app uids (>= 10000); a system uid
 * (the hub's system components) sees them. Filter: a name under the three spellings of the user's data that is not the app's own package. */
static const char *const data_roots[] = { "/data/data", "/data/user/0", "/data/user_de/0", NULL };

static int data_filter_active(void)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    static int host_view = -1;
    if (host_view < 0) { const char *v = getenv("APKLAYER_PROC_VIEW"); host_view = v && !strcmp(v, "host"); }
    return o && !host_view && o->uid >= 10000;
}

/* a directory entry of one of those roots: false for the app's own package */
int apklayer_data_entry_hidden(const char *name)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    return data_filter_active() && strcmp(name, ".") && strcmp(name, "..") && strcmp(name, o->pkg);
}

/* the path is one of the roots themselves (a trailing slash allowed) */
int apklayer_is_data_root(const char *path)
{
    if (!path || !data_filter_active()) return 0;
    for (int i = 0; data_roots[i]; i++) {
        size_t n = strlen(data_roots[i]);
        if (!strncmp(path, data_roots[i], n) && (!path[n] || (path[n] == '/' && !path[n + 1]))) return 1;
    }
    return 0;
}

/* the directory `fd` is one of the roots (what the translator's getdents64 sees): compared by device and inode with the mapped roots, once */
int apklayer_fd_is_data_root(int fd)
{
    static dev_t dev[3]; static ino_t ino[3]; static int known;
    struct stat st;
    if (!data_filter_active()) return 0;
    if (!__atomic_load_n(&known, __ATOMIC_ACQUIRE)) {
        for (int i = 0; i < 3; i++) {
            char *m = (char *)data_roots[i];
            bool alloc = apklayer_apply_path_overrides(&m);
            struct stat r;
            int ok = syscall(SYS_newfstatat, AT_FDCWD, m, &r, 0) == 0;
            if (alloc) free(m);
            dev[i] = ok ? r.st_dev : 0; ino[i] = ok ? r.st_ino : 0;
        }
        __atomic_store_n(&known, 1, __ATOMIC_RELEASE);
    }
    if (syscall(SYS_newfstatat, fd, "", &st, AT_EMPTY_PATH)) return 0;
    for (int i = 0; i < 3; i++) if (ino[i] && st.st_ino == ino[i] && st.st_dev == dev[i]) return 1;
    return 0;
}

/* /data/data/<other>[/...] (and the user spellings) */
static int other_package_path(const char *path)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!data_filter_active()) return 0;
    for (int i = 0; data_roots[i]; i++) {
        size_t n = strlen(data_roots[i]);
        if (strncmp(path, data_roots[i], n) || path[n] != '/') continue;
        const char *rest = path + n + 1;
        size_t k = strlen(o->pkg);
        if (!*rest) return 0;
        return !(!strncmp(rest, o->pkg, k) && (!rest[k] || rest[k] == '/'));
    }
    return 0;
}

/* apklayer patch (scoped storage, Android 11+): <external>/Android/data/<other> and Android/obb/<other> are the owning package's alone (the FUSE daemon answers
 * ENOENT for the others), also for an app with MANAGE_EXTERNAL_STORAGE. The system's (no own package), MediaProvider, the storage provider and DownloadProvider (it writes a download into the requesting app's
 * Android/data/<pkg>/files) see them. The spellings listed (/storage/emulated/0, /storage/self/primary, /sdcard, /data/media/0 and Android's /mnt/user, /mnt/runtime, /mnt/pass_through forms; ".." and "." are collapsed first) are judged textually, any other path by other_scoped_resolved (relative paths against the cwd, symlinks). A link an earlier process made is found under the external-storage spellings (may_cross_made_link); a name relative to a directory fd by the fd's real path (other_scoped_at). A link into another package's directory is made with a dead target (apklayer_link_target): the next process follows it from anywhere, as the app's own data. A link to a parent (Android/data itself) in the app's own data is remembered beside it (keep_scoped_link). */
static bool mapped_path(char **path);
static int symlinks_made;
/* apklayer patch: the links this process made, by their absolute path, so that only a path through one of them is resolved (every process makes a symlink at start-up,
 * and the old process-wide flag sent every path call of PGR's engine start through realpath: 17% of its 8.7 s); a link of another spelling (relative, or by a directory fd),
 * or more than LINKS of them, falls back to the flag */
#define LINKS 32
static char link_paths[LINKS][512]; static int link_count, links_unknown;
static pthread_mutex_t links_lock = PTHREAD_MUTEX_INITIALIZER;
void apklayer_note_symlink(const char *linkpath)  /* paths_preload.c: the process made a symlink (the flag is per process, children inherit it) */
{
    __atomic_store_n(&symlinks_made, 1, __ATOMIC_RELEASE);
    if (!linkpath || linkpath[0] != '/' || strlen(linkpath) >= sizeof link_paths[0]) { __atomic_store_n(&links_unknown, 1, __ATOMIC_RELEASE); return; }
    pthread_mutex_lock(&links_lock);
    int n = link_count;
    if (n < LINKS) { strcpy(link_paths[n], linkpath); __atomic_store_n(&link_count, n + 1, __ATOMIC_RELEASE); }
    else __atomic_store_n(&links_unknown, 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&links_lock);
}
/* apklayer patch: a link in the app's own data that leads to a parent of another package's scoped directory (Android/data itself, the storage root) is followed by
 * a later process too, and nothing about a path under it says so. Its path is kept beside the app's data (<root>/scoped-links, outside the app's /data), and a
 * process that learns its package reads them back (apklayer_map_own_data). */
static void note_own_link(const char *linkpath, const struct own_data *o)
{
    static const char *const spellings[] = { "/data/data/", "/data/user/0/" };
    char other[512];
    apklayer_note_symlink(linkpath);
    size_t k = strlen(o->pkg);
    for (int i = 0; i < 2; i++) {  /* the app's other names for the same place */
        size_t n = strlen(spellings[i]);
        if (strncmp(linkpath, spellings[i], n) || strncmp(linkpath + n, o->pkg, k) || linkpath[n + k] != '/') continue;
        if ((size_t)snprintf(other, sizeof other, "%s%s%s", spellings[1 - i], o->pkg, linkpath + n + k) < sizeof other) apklayer_note_symlink(other);
    }
}
static void load_scoped_links(const struct own_data *o)
{
    char file[PATH_MAX], line[512];
    snprintf(file, sizeof file, "%s-scoped-links", o->dir);
    FILE *f = fopen(file, "re");
    if (!f) return;
    __atomic_store_n(&symlinks_made, 1, __ATOMIC_RELEASE);
    while (fgets(line, sizeof line, f)) { line[strcspn(line, "\n")] = 0; if (line[0] == '/') note_own_link(line, o); }
    fclose(f);
}
static void keep_scoped_link(const char *linkpath, const char *host)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    char parent[PATH_MAX], file[PATH_MAX], primary[PATH_MAX];
    if (!o || !linkpath || linkpath[0] != '/' || !storage_env[0] || strlen(linkpath) >= 512) return;
    size_t s = strlen(storage_env);
    static const char *const aliases[] = { "/self/.sdcard", "/self/primary" };  /* storage_path's names of emulated/0 */
    for (int i = 0; i < 2 && !strncmp(host, storage_env, s); i++) {
        size_t a = strlen(aliases[i]);
        if (!strncmp(host + s, aliases[i], a) && (!host[s + a] || host[s + a] == '/')
            && (size_t)snprintf(primary, sizeof primary, "%s/emulated/0%s", storage_env, host + s + a) < sizeof primary) { host = primary; break; }
    }
    size_t n = strlen(host);
    while (n > 1 && host[n - 1] == '/') n--;
    int above = 0;
    static const char *const scoped[] = { "data", "obb" };
    for (int i = 0; i < 2 && !above; i++) {
        snprintf(parent, sizeof parent, "%s/emulated/0/Android/%s", storage_env, scoped[i]);
        above = !strncmp(parent, host, n) && (!parent[n] || parent[n] == '/' || n == 1);
    }
    if (!above) return;
    note_own_link(linkpath, o);
    snprintf(file, sizeof file, "%s-scoped-links", o->dir);
    long fd = syscall(SYS_openat, AT_FDCWD, file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return;
    char entry[514];
    int len = snprintf(entry, sizeof entry, "%s\n", linkpath);
    if (syscall(SYS_write, fd, entry, len) != len) { /* a full disk: the link is only known to this process */ }
    syscall(SYS_close, fd);
}

static int may_cross_made_link(const char *path)
{
    if (__atomic_load_n(&links_unknown, __ATOMIC_ACQUIRE)) return 1;
    /* a link an earlier process made (the app's previous run, a file manager) in external storage: a path under any of its spellings is resolved */
    static const char *const external[] = { "/storage/", "/sdcard", "/mnt/user/", "/mnt/runtime/", "/mnt/pass_through/", "/data/media/", NULL };
    for (int i = 0; external[i]; i++) if (!strncmp(path, external[i], strlen(external[i]))) return 1;
    if (storage_env[0] && !strncmp(path, storage_env, strlen(storage_env))) return 1;
    int n = __atomic_load_n(&link_count, __ATOMIC_ACQUIRE);
    for (int i = 0; i < n; i++) { size_t k = strlen(link_paths[i]); if (!strncmp(path, link_paths[i], k) && (!path[k] || path[k] == '/')) return 1; }
    return 0;
}

/* The same check for what the path names once resolved: a relative path against the process's working directory, a path through a symlink the process made
 * (Android's kernel resolves both, FUSE answers for the target). Judged on the instance's host storage directory, the real spelling after the kernel's resolution. */
static int other_scoped_resolved(const char *path, int force)
{
    static __thread volatile int busy;
    static char base[PATH_MAX]; static size_t base_len; static int known;
    char abs[PATH_MAX], real[PATH_MAX], tail[NAME_MAX + 1] = "";
    if (!storage_env[0] || busy) return 0;
    if (!strncmp(path, "/proc/", 6)) {  /* apklayer patch: of /proc only its magic links lead anywhere (cwd, root, exe, fd/N, map_files, ns): maps, status, stat... are no
                                         * link; resolving each (a readlink per component) was 17% of PGR's engine start-up */
        static const char *const magic[] = { "/cwd", "/root", "/exe", "/fd", "/map_files", "/ns", "/.." , NULL };
        int any = 0;
        for (int i = 0; magic[i] && !any; i++) any = strstr(path + 5, magic[i]) != NULL;
        if (!any) return 0;
    }
    if (!__atomic_load_n(&known, __ATOMIC_ACQUIRE)) {
        char tmp[PATH_MAX];
        busy = 1;  /* realpath is a wrapper of this layer too */
        char *got = realpath(storage_env, tmp);
        busy = 0;
        if (!got) return 0;
        snprintf(base, sizeof base, "%s/emulated/0/Android/", tmp);
        base_len = strlen(base);
        __atomic_store_n(&known, 1, __ATOMIC_RELEASE);
    }
    if (path[0] != '/') {
        if (syscall(SYS_getcwd, abs, sizeof abs) <= 0) return 0;
        if (!__atomic_load_n(&symlinks_made, __ATOMIC_ACQUIRE) && strncmp(abs, base, base_len - 1)) return 0;
        size_t n = strlen(abs);
        if (n + 1 + strlen(path) >= sizeof abs) return 0;
        snprintf(abs + n, sizeof abs - n, "/%s", path);
    } else if ((!force && !may_cross_made_link(path) && strncmp(path, "/proc/", 6)) || strlen(path) >= sizeof abs) return 0;  /* /proc/self/cwd and the like are links the kernel follows */
    else strcpy(abs, path);
    char *m = abs;
    busy = 1;
    bool alloc = mapped_path(&m);  /* an Android spelling (a link into /sdcard) to the host's */
    int ok = realpath(m, real) != NULL;
    if (!ok) {  /* a file yet to be made: its directory resolved, the name appended */
        char *slash = strrchr(m, '/');
        if (slash && strlen(slash + 1) <= NAME_MAX) { snprintf(tail, sizeof tail, "%s", slash + 1); *slash = 0; ok = realpath(*m ? m : "/", real) != NULL; }
    }
    busy = 0;
    if (alloc) free(m);
    if (!ok) return 0;
    size_t rl = strlen(real);
    if (rl + 1 + strlen(tail) + 1 >= sizeof real) return 0;
    if (tail[0]) snprintf(real + rl, sizeof real - rl, "/%s", tail);
    if (strncmp(real, base, base_len)) return 0;
    const char *rest = real + base_len;
    if (!strncmp(rest, "data/", 5)) rest += 5; else if (!strncmp(rest, "obb/", 4)) rest += 4; else return 0;
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    size_t k = strlen(o->pkg);
    return *rest && !(!strncmp(rest, o->pkg, k) && (!rest[k] || rest[k] == '/'));
}

static int other_scoped_path(const char *path)
{
    static const char *const roots[] = { "/storage/emulated/0/Android/", "/storage/self/primary/Android/", "/sdcard/Android/", "/data/media/0/Android/",
        "/mnt/user/0/primary/Android/", "/mnt/user/0/emulated/0/Android/", "/mnt/pass_through/0/emulated/0/Android/", "/mnt/androidwritable/0/emulated/0/Android/",
        "/mnt/runtime/default/emulated/0/Android/", "/mnt/runtime/read/emulated/0/Android/", "/mnt/runtime/write/emulated/0/Android/", NULL };
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!data_filter_active() || !strcmp(o->pkg, "com.android.providers.media.module") || !strcmp(o->pkg, "com.android.providers.media")
        || !strcmp(o->pkg, "com.android.externalstorage")
        || !strcmp(o->pkg, "com.android.providers.downloads")) return 0;
    for (int i = 0; roots[i]; i++) {
        size_t n = strlen(roots[i]);
        if (strncmp(path, roots[i], n)) continue;
        const char *rest = path + n;
        if (!strncmp(rest, "data/", 5)) rest += 5; else if (!strncmp(rest, "obb/", 4)) rest += 4; else return 0;
        size_t k = strlen(o->pkg);
        if (!*rest) return 0;
        return !(!strncmp(rest, o->pkg, k) && (!rest[k] || rest[k] == '/'));
    }
    return other_scoped_resolved(path, 0);
}

/* apklayer patch (scoped storage): a name relative to a directory fd (openat, fstatat...) is judged on the directory's real path, as the kernel resolves it.
 * Only directories of the instance's own external storage are looked at (a readlink of /proc/self/fd/N per such call). */
static int other_scoped_at(int dirfd, const char *path)
{
    char fdlink[48], dir[PATH_MAX], abs[PATH_MAX];
    if (!path || !*path || path[0] == '/' || dirfd == AT_FDCWD || !storage_env[0] || !data_filter_active()) return 0;
    snprintf(fdlink, sizeof fdlink, "/proc/self/fd/%d", dirfd);
    long n = syscall(SYS_readlinkat, AT_FDCWD, fdlink, dir, sizeof dir - 1);
    if (n <= 0 || (size_t)n + 1 + strlen(path) >= sizeof abs) return 0;
    dir[n] = 0;
    if (!strstr(dir, "/storage")) return 0;  /* the instance's external storage is <data home>/<instance>/storage/emulated/0 */
    snprintf(abs, sizeof abs, "%s/%s", dir, path);
    return other_scoped_resolved(abs, 1);
}

/* The desktop's terminals: /dev/pts/<n> are the user's shells and terminal tabs. An app on Android has none of them in its /dev/pts; ACE (PGR) probes
 * /dev/pts/0..7, which on Android tells a debugger or `adb shell` session from a plain start. ENOENT for an app process (own data set) under any path that
 * names one by number; /dev/pts itself and /dev/pts/ptmx stay (Termux opens a pty of its own: its new terminals are numbered ones too, so APKLAYER_PTS_VIEW=host
 * turns the filter off). apklayer patch: a process that opened /dev/ptmx itself (a terminal emulator) keeps its numbered slaves: Termux's forked child
 * opens /dev/pts/<n> of its own pty after closing the master; ENOENT ended it in exit(-1) and the shell never started (the flag survives fork). */
static int opened_ptmx;

static int desktop_terminal_path(const char *path)
{
    if (!strcmp(path, "/dev/ptmx") || !strcmp(path, "/dev/pts/ptmx")) __atomic_store_n(&opened_ptmx, 1, __ATOMIC_RELEASE);
    if (strncmp(path, "/dev/pts/", 9) || __atomic_load_n(&opened_ptmx, __ATOMIC_ACQUIRE)) return 0;
    const char *leaf = path + 9;
    static int host_view = -1;
    if (host_view < 0) { const char *v = getenv("APKLAYER_PTS_VIEW"); host_view = v && !strcmp(v, "host"); }
    return !host_view && *leaf >= '0' && *leaf <= '9' && __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
}

/* The desktop's own files in /etc that Android has no equivalent of: its distribution, hostname, machine and shell identity. An app that reads them learns it
 * runs on Ubuntu (Tencent ACE asks the path layer for /etc/passwd and /etc/localtime; hello-arm64's audit lists /etc/os-release as visible). ENOENT for an app
 * process (own data set). Not hidden: /etc/localtime (glibc's time zone: the JVM reads it), /etc/resolv.conf and /etc/hosts (the resolver; hosts is Android's own
 * file in the root), /etc/passwd and /etc/group (Android's empty files in the root), ld.so.cache and the TLS and fonts directories the host libraries need.
 * APKLAYER_ETC_VIEW=host turns the filter off. */
static int desktop_etc_path(const char *path)
{
    static const char *const names[] = {"/etc/os-release", "/etc/lsb-release", "/etc/issue", "/etc/issue.net", "/etc/hostname", "/etc/machine-id", "/etc/timezone",
                                        "/etc/debian_version", "/etc/fstab", "/etc/mtab", "/etc/shadow", "/etc/gshadow", "/etc/sudoers", "/etc/shells", "/etc/motd",
                                        "/etc/apt", "/etc/dpkg", "/etc/systemd", "/etc/netplan", "/etc/NetworkManager", "/etc/X11", "/etc/xdg", "/etc/alternatives",
                                        "/etc/default", "/etc/network", "/etc/cloud", "/etc/udev", "/etc/pam.d", "/etc/security", "/etc/sudoers.d", "/etc/profile.d",
                                        "/etc/profile", "/etc/environment", "/etc/fedora-release", "/etc/redhat-release", "/etc/centos-release",
                                        "/etc/system-release", "/etc/system-release-cpe", "/etc/SuSE-release", "/etc/arch-release", "/etc/alpine-release", NULL};
    if (strncmp(path, "/etc/", 5) || !__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) return 0;
    static int host_view = -1;
    if (host_view < 0) { const char *v = getenv("APKLAYER_ETC_VIEW"); host_view = v && !strcmp(v, "host"); }
    if (host_view) return 0;
    for (int i = 0; names[i]; i++) {
        size_t n = strlen(names[i]);
        if (!strncmp(path, names[i], n) && (!path[n] || path[n] == '/')) return 1;
    }
    return 0;
}

/* apklayer patch: host top-level directories Android has none of (/usr, /usr/lib, /lib64, /run/user, /lib/<arch>-linux-gnu): ENOENT for the exact
 * directory only, so stat/access/opendir of the node answer as on a device while the JVM and the host libraries (which open files below them) keep working.
 * APKLAYER_ETC_VIEW=host turns it off. */
static int desktop_root_path(const char *path)
{
    static const char *const names[] = {"/usr", "/usr/lib", "/lib64", "/run/user",
#if defined(__aarch64__)
        "/lib/aarch64-linux-gnu",
#else
        "/lib/x86_64-linux-gnu",
#endif
        NULL};
    if (path[0] != '/' || !__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) return 0;
    static int host_view = -1;
    if (host_view < 0) { const char *v = getenv("APKLAYER_ETC_VIEW"); host_view = v && !strcmp(v, "host"); }
    if (host_view) return 0;
    for (int i = 0; names[i]; i++) {
        size_t n = strlen(names[i]);
        if (!strncmp(path, names[i], n) && (!path[n] || (path[n] == '/' && !path[n + 1]))) return 1;
    }
    return 0;
}

/* apklayer patch: an x86_64 host's CPU frequency and capacity files. The arm64 guest runs on a desktop CPU: cpuinfo_max_freq reads 4470508 kHz for every one of
 * 12 cpus and cpu_capacity 1024 for all, which no phone has; Tencent ACE (PGR) and Unity's CPU topology code read them hundreds of times. ENOENT, as on an aarch64
 * virtual machine (the AWS host, where PGR runs for hours): the cpufreq directories (/sys/devices/system/cpu/cpu<N>/cpufreq, /sys/devices/system/cpu/cpufreq/policy<N>,
 * also under /sys/bus/cpu/devices), cpu<N>/cpu_capacity, the x86 drivers' amd_pstate/intel_pstate/intel_uncore_frequency, cpu<N>/microcode and acpi_cppc, for an app
 * process (own data set) on x86_64 hosts only: an aarch64 host's are a device's own. Measured alone it does not stop ACE's verdict on the tester PC (CHANGELOG
 * 2026-11-16). APKLAYER_CPUFREQ_VIEW=host (config cpufreq-view) turns it off. */
static int desktop_cpu_path(const char *path)
{
#if defined(__x86_64__)
    const char *r;
    bool system_cpu = !strncmp(path, "/sys/devices/system/cpu/", 24);
    if (system_cpu) r = path + 24;
    else if (!strncmp(path, "/sys/bus/cpu/devices/", 21)) r = path + 21;
    else return 0;
    if (!__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) return 0;
    static int host_view = -1;
    if (host_view < 0) { const char *v = getenv("APKLAYER_CPUFREQ_VIEW"); host_view = v && !strcmp(v, "host"); }
    if (host_view) return 0;
    if (system_cpu) {  /* the policies (/sys/devices/system/cpu/cpufreq/policy<N>) and the x86 CPUs' frequency drivers (their names say AMD or Intel) */
        static const char *const x86[] = {"cpufreq", "amd_pstate", "intel_pstate", "intel_uncore_frequency", NULL};
        for (int i = 0; x86[i]; i++) {
            size_t n = strlen(x86[i]);
            if (!strncmp(r, x86[i], n) && (!r[n] || r[n] == '/')) return 1;
        }
    }
    if (strncmp(r, "cpu", 3) || r[3] < '0' || r[3] > '9') return 0;
    r += 3;
    while (*r >= '0' && *r <= '9') r++;
    if (*r++ != '/') return 0;
    return (!strncmp(r, "cpufreq", 7) && (!r[7] || r[7] == '/')) || !strcmp(r, "cpu_capacity") || !strncmp(r, "microcode", 9) || !strncmp(r, "acpi_cppc", 9);
#else
    (void)path;
    return 0;
#endif
}

/* apklayer patch: Android paths an app can stat and this machine has no file for, as stand-ins in the instance's data (made on first use, once). /data/local/tmp is
 * Android's, empty and writable; /system/bin/app_process64 (and 32) is the ELF stand-in of /proc/self/exe (proc_view.c); /data/dalvik-cache and /vendor/lib64
 * are empty directories; /dev/socket/zygote is a bound unix socket nobody listens on; /system/framework/framework.jar links to the Robolectric framework jar
 * of the runtime, /apex/com.android.art/javalib/core-oj.jar is an empty zip (the runtime has no such jar). Exactly these paths, nothing below them. */
extern size_t apklayer_app_process_elf(unsigned char *out) __attribute__((weak));

static void make_stand_in(char kind, const char *file)
{
    if (!syscall(SYS_faccessat, AT_FDCWD, file, F_OK)) return;
    char target[PATH_MAX];
    long fd;
    switch (kind) {
    case 'd': syscall(SYS_mkdirat, AT_FDCWD, file, 0771); break;
    case 'e': {
        if (!apklayer_app_process_elf) break;
        unsigned char elf[128];
        size_t n = apklayer_app_process_elf(elf);
        fd = syscall(SYS_openat, AT_FDCWD, file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0755);
        if (fd >= 0) { syscall(SYS_write, fd, elf, n); syscall(SYS_close, fd); }
        break; }
    case 'z': {  /* the end-of-central-directory record of an empty archive */
        static const unsigned char empty_zip[22] = {'P', 'K', 5, 6};
        fd = syscall(SYS_openat, AT_FDCWD, file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (fd >= 0) { syscall(SYS_write, fd, empty_zip, sizeof empty_zip); syscall(SYS_close, fd); }
        break; }
    case 'j': {
        char jar[PATH_MAX];
        snprintf(target, sizeof target, "%s/../aosp/android-all/android-all-current-robolectric-r0.jar", root());
        if (!realpath(target, jar) || syscall(SYS_symlinkat, jar, AT_FDCWD, file)) make_stand_in('z', file);
        break; }
    case 's': {  /* bound through the directory's /proc/self/fd path: a socket path holds 107 characters, the instance's data path may be longer */
        char dir[PATH_MAX], *slash;
        snprintf(dir, sizeof dir, "%s", file);
        if (!(slash = strrchr(dir, '/'))) break;
        *slash = 0;
        long dirfd = syscall(SYS_openat, AT_FDCWD, dir, O_PATH | O_DIRECTORY | O_CLOEXEC, 0);
        fd = syscall(SYS_socket, AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        struct sockaddr_un sa = {.sun_family = AF_UNIX};
        snprintf(sa.sun_path, sizeof sa.sun_path, "/proc/self/fd/%ld/%s", dirfd, slash + 1);
        if (dirfd >= 0 && fd >= 0) syscall(SYS_bind, fd, &sa, sizeof sa);
        if (fd >= 0) syscall(SYS_close, fd);
        if (dirfd >= 0) syscall(SYS_close, dirfd);
        break; }
    }
}

static bool android_stub_path(char **path)
{
    static const struct { const char *path, *file; char kind; } stand_ins[] = {
        {"/system/bin/app_process64", "local/.app_process64", 'e'}, {"/system/bin/app_process32", "local/.app_process64", 'e'},
        {"/data/dalvik-cache", "dalvik-cache", 'd'}, {"/vendor/lib64", "local/.vendor-lib64", 'd'}, {"/dev/socket/zygote", "local/.zygote", 's'},
        {"/system/framework/framework.jar", "local/.framework.jar", 'j'}, {"/apex/com.android.art/javalib/core-oj.jar", "local/.core-oj.jar", 'z'},
    };
    const char *p = *path, *data = data_env;
    if (!data[0] || p[0] != '/') return false;
    int local = !strncmp(p, "/data/local/tmp", 15), found = -1;
    for (size_t i = 0; i < sizeof stand_ins / sizeof *stand_ins && !local; i++) if (!strcmp(p, stand_ins[i].path)) found = (int)i;
    if (!local && found < 0) return false;
    char dir[PATH_MAX], file[PATH_MAX];
    snprintf(dir, sizeof dir, "%s/local", data);
    syscall(SYS_mkdirat, AT_FDCWD, dir, 0771);
    if (local) {
        snprintf(dir, sizeof dir, "%s/local/tmp", data);
        syscall(SYS_mkdirat, AT_FDCWD, dir, 0771);
        return false;  /* data_path maps it */
    }
    snprintf(file, sizeof file, "%s/%s", data, stand_ins[found].file);
    make_stand_in(stand_ins[found].kind, file);
    char *m = strdup(file);
    if (!m) return false;
    *path = m;
    return true;
}

static bool from_root(const char *r, char **path);
static int root_has(const char *file);

/* apklayer patch: the path below a /proc/self/root (or /proc/thread-self/root, /proc/<own pid>/root) prefix, "//" collapsed; NULL for any other path. Android's
 * root is the process's own, so "/proc/self/root//data/user/0/<pkg>/files" is "/data/user/0/<pkg>/files": Tencent ACE (PGR) stats both and takes a
 * difference (the path layer served only the plain spelling, the other met the host's /data) for a virtual-app container, and its shutdown follows. */
static const char *proc_root_rest(const char *p)
{
    char own[32];
    if (!p || strncmp(p, "/proc/", 6)) return NULL;
    p += 6;
    snprintf(own, sizeof own, "%ld/root", (long)getpid());
    size_t n = !strncmp(p, "self/root", 9) ? 9 : !strncmp(p, "thread-self/root", 16) ? 16 : !strncmp(p, own, strlen(own)) ? strlen(own) : 0;
    if (!n || (p[n] && p[n] != '/')) return NULL;
    p += n;
    while (p[0] == '/' && p[1] == '/') p++;
    /* /proc/self/root/proc/... is the hidden-process rules'. Only the data and storage spellings: apklayer's own CLI under the preload (the stack, `run`) reads the host's
     * /vendor and /odm as /proc/self/root/vendor (cli/device_hals.cpp), which must stay the host's (the device's HALs, 27 manifest fragments, not the Android root's 9) */
    return p[0] == '/' && (!strncmp(p, "/data", 5) || !strncmp(p, "/storage", 8) || !strncmp(p, "/sdcard", 7) || !strncmp(p, "/mnt", 4)) ? p : NULL;
}

/* apklayer patch: what readlink says of the three links Android has and the instance's data and storage have as host links (their targets are host-relative):
 * /data/data -> /data/user/0, /sdcard -> /storage/self/primary, /storage/self/primary -> /storage/emulated/0. `mapped` is the path after the mapping; -2: not one. */
ssize_t apklayer_virtual_readlink(const char *mapped, char *buf, size_t n)
{
    if (!__atomic_load_n(&own_data, __ATOMIC_ACQUIRE) || !mapped) return -2;
    const struct { const char *base, *file, *target; } links[] = {
        { data_env, "/data", "/data/user/0" }, { storage_env, "/self/.sdcard", "/storage/self/primary" }, { storage_env, "/self/primary", "/storage/emulated/0" } };
    for (int i = 0; i < 3; i++) {
        size_t b = strlen(links[i].base);
        if (!b || strncmp(mapped, links[i].base, b) || strcmp(mapped + b, links[i].file)) continue;
        size_t t = strlen(links[i].target);
        if (t > n) t = n;  /* readlink truncates and does not terminate */
        memcpy(buf, links[i].target, t);
        return (ssize_t)t;
    }
    return -2;
}

/* apklayer patch: "//", "/./" and "/../" collapsed textually in the paths the layer maps (/data, /storage, /sdcard), NULL when there is nothing to collapse. Android's
 * root is the process's own, so /data/user/0/<pkg>/.. is /data/user/0; the kernel would take the host's parent of the app's directory (and a name above the app's own
 * package would pass the other-package check) */
static char *collapsed(const char *p)
{
    if (strncmp(p, "/data/", 6) && strncmp(p, "/storage/", 9) && strncmp(p, "/sdcard/", 8) && strncmp(p, "/mnt/", 5)) return NULL;
    size_t len = strlen(p);
    if (!strstr(p, "//") && !strstr(p, "/./") && !strstr(p, "/../") && strcmp(p + len - 2, "/.") && strcmp(p + len - 3, "/..")) return NULL;
    char *out = malloc(len + 2), *w = out;
    if (!out) return NULL;
    for (const char *r = p; *r;) {
        while (*r == '/') r++;
        if (!*r) break;
        const char *e = strchr(r, '/');
        size_t k = e ? (size_t)(e - r) : strlen(r);
        if (k == 2 && r[0] == '.' && r[1] == '.') { while (w > out && *--w != '/') ; }
        else if (k != 1 || r[0] != '.') { *w++ = '/'; memcpy(w, r, k); w += k; }
        r += k;
    }
    if (w == out || p[len - 1] == '/') *w++ = '/';
    *w = 0;
    return out;
}

/* apklayer patch: the three ANGLE drivers Android's EGL loader looks for in /system/lib{,64} are this process's package's own (APKLAYER_ANGLE_LIBS, cli/env.cpp), not
 * a file of the runtime, which other builds share. A library the package lacks falls through to the roots. */
static bool angle_path(char **path)
{
    static const char *const names[] = { "libEGL_angle.so", "libGLESv1_CM_angle.so", "libGLESv2_angle.so" };
    const char *p = *path;
    if (!angle_env || !angle_env[0] || strncmp(p, "/system/lib", 11)) return false;
    const char *abi = p + 8, *name = !strncmp(abi, "lib64/", 6) ? abi + 6 : !strncmp(abi, "lib/", 4) ? abi + 4 : NULL;
    for (int i = 0; name && i < 3; i++) {
        char *mapped;
        if (strcmp(name, names[i])) continue;
        if (asprintf(&mapped, "%s/%.*segl/%s", angle_env, (int)(name - abi), abi, name) < 0) return false;
        if (root_has(mapped)) { *path = mapped; return true; }
        free(mapped);
        return false;
    }
    return false;
}

static bool mapped_path(char **path)
{
    return binder_device(path) || android_stub_path(path) || storage_path(path) || own_data_path(path) || own_apk_path(path) || data_path(path) || angle_path(path) || linker_path(path);
}

/* Android 10+ (untrusted_app) answers EACCES for /proc/net/unix (also /proc/self/net, /proc/<own pid>/net, /proc/thread-self/net); the x86 guest gets it from
 * binary_translation 0018. App processes only (own data set); APKLAYER_PROC_VIEW=host turns it off. The path becomes one the kernel itself refuses
 * (/root: mode 0700, not searchable for an app uid), so every wrapper and bionic's libc fail with EACCES without a separate errno channel. */
static int proc_net_unix_denied(const char *path)
{
    if (strncmp(path, "/proc/", 6) || !__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) return 0;
    char own[32];
    snprintf(own, sizeof own, "%ld/", (long)getpid());
    const char *r = path + 6;
    if (!strncmp(r, "self/", 5)) r += 5;
    else if (!strncmp(r, "thread-self/", 12)) r += 12;
    else if (!strncmp(r, own, strlen(own))) r += strlen(own);
    if (strcmp(r, "net/unix")) return 0;
    const char *v = getenv("APKLAYER_PROC_VIEW");
    return !(v && !strcmp(v, "host"));
}

/* apklayer patch: the target to store for a new symlink. Another package's scoped directory becomes a dead one, so that following the link finds nothing, as on Android, in
 * any later process too. The app's own data, its installed code and the shared storage are stored by their host path (`buf`, PATH_MAX bytes): the kernel follows a link past the
 * path layer, and /data/user/0/<pkg>/... named nothing there (Starling's merged game files were 51 dead links). apklayer_link_spelling gives the app its own text back. */
const char *apklayer_link_target(const char *linkpath, const char *target, char *buf)
{
    if (!target || target[0] != '/') return target;
    char *flat = collapsed(target), *host = flat ? flat : (char *)target;
    const char *stored = target;
    if (other_scoped_path(host)) stored = "/proc/.apklayer-hidden";
    else if (__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) {
        bool storage = storage_path(&host);  /* a removable drive's path has no way back to its Android name: that link keeps its text */
        if ((storage ? !strncmp(host, storage_env, strlen(storage_env)) : own_data_path(&host) || own_apk_path(&host)) && strlen(host) < PATH_MAX) stored = strcpy(buf, host);
        if (storage) keep_scoped_link(linkpath, stored);
        if (host != flat && host != target) free(host);
    }
    free(flat);
    return stored;
}

bool apklayer_apply_path_overrides(char **path)
{
    char *flat = collapsed(*path);
    if (flat) {  /* the checks and the mapping below judge the path as Android's kernel would resolve it */
        char *mapped = flat;
        if (apklayer_apply_path_overrides(&mapped)) free(flat);
        *path = mapped;
        return true;
    }
    if (apklayer_proc_hidden(*path) || other_package_path(*path) || other_scoped_path(*path) || desktop_terminal_path(*path) || desktop_etc_path(*path) || desktop_root_path(*path) || desktop_cpu_path(*path)) {  /* any path call of the process (the wrappers and bionic_translation's libc): no such process */
        char *gone = strdup("/proc/.apklayer-hidden");
        if (gone) { *path = gone; return true; }
    }
    if (proc_net_unix_denied(*path)) {
        char *denied = strdup("/root/.apklayer-denied");
        if (denied) { *path = denied; return true; }
    }
    if (debug_env) fprintf(stderr, "[paths] %s (root %s)\n", *path, root());
    const char *below = proc_root_rest(*path);
    char *plain = below ? strdup(below) : NULL;
    if (plain && apklayer_apply_path_overrides(&plain)) { *path = plain; return true; }  /* plain does not start with /proc/self/root again: no loop */
    free(plain);
    if (mapped_path(path)) return true;
    /* what one instance's stack stages for itself (the vintf fragments of the HALs it runs, cli/stack.cpp) comes before the shared root */
    const char *own = own_env;
    return (own && own[0] && from_root(own, path)) || from_root(root(), path);
}

/* apklayer patch (perf4 paths): whether a file of the Android root exists, by the kernel's faccessat: access() is the preload's wrapper (the whole path layer again on
 * the root's host path, the binder route and the broker), up to four of them per /system, /vendor or /etc call */
static long (*root_has_raw)(long, ...);
static void root_has_resolve(void)
{
    long (*f)(long, ...) = (long (*)(long, ...))dlsym(RTLD_NEXT, "syscall");
    __atomic_store_n(&root_has_raw, f ? f : (long (*)(long, ...))syscall, __ATOMIC_RELAXED);
}
/* at load, single-threaded: a dlsym on a thread's first call waited for another thread's dlopen (real_symbols.h, the GStreamer scan hang) */
__attribute__((constructor)) static void root_has_init(void) { root_has_resolve(); }
static int root_has(const char *file)
{
    if (!__atomic_load_n(&root_has_raw, __ATOMIC_RELAXED)) root_has_resolve();
    long (*f)(long, ...) = __atomic_load_n(&root_has_raw, __ATOMIC_RELAXED);
    int saved = errno, r = (int)f(SYS_faccessat, AT_FDCWD, file, F_OK, 0);
    errno = saved;
    return r == 0;
}

static bool from_root(const char *r, char **path)
{
    const char *p = *path;
    if (!r[0] || p[0] != '/') return false;
    for (int i = 0; prefixes[i]; i++) {
        size_t n = strlen(prefixes[i]);  /* "/system/..." and the directory itself, "/system" (the guest linker's config sections test it); not the host's /etc */
        if (strncmp(p, prefixes[i], n) && (strncmp(p, prefixes[i], n - 1) || p[n - 1] || !strcmp(prefixes[i], "/etc/"))) continue;
        /* /etc is a symlink to /system/etc on Android */
        const char *tries[2] = { "", !strcmp(prefixes[i], "/etc/") ? "/system" : NULL };
        for (int t = 0; t < 2 && tries[t]; t++) {
            char *mapped;
            if (asprintf(&mapped, "%s%s%s", r, tries[t], p) < 0) return false;
            if (root_has(mapped)) { *path = mapped; return true; }
            if (!strcmp(prefixes[i], "/data/")) {  /* a file that is yet to be created (keystore2's database and its journal): served when its directory is in the root */
                char *dir = strdup(mapped), *slash = strrchr(dir, '/');
                if (slash) *slash = 0;
                int there = slash && root_has(dir);
                free(dir);
                if (there) { *path = mapped; return true; }
            }
            free(mapped); /* not in the instance's root: try the next spelling, then the host's own file */
        }
        return false;
    }
    return false;
}

/* The reverse of own_data_path. A link the kernel resolves (an fd's /proc/self/fd/N, map_files, realpath) names the app's data directory by its host
 * path (<root>/app, <root>/device); Android code reads /data/user/0/<pkg> and /data/user_de/0/<pkg> there, as getFilesDir returned them (Tencent ACE,
 * mmkv and crash reporters compare the two). Rewritten in place, never longer than the host path (the caller's buffer holds n bytes); the new
 * length is returned, n when the path is not below the app's data directories. */
static long own_data_spelling(char *buf, long n, long size)
{
    const struct own_data *o = __atomic_load_n(&own_data, __ATOMIC_ACQUIRE);
    if (!o || !o->dir || !o->device || n <= 0) return n;
    if (o->apps) {   /* the installed code: <apps>/base.apk, split_*.apk and lib/x as /data/app/~~Zl3q8XvKc0bYtqN2dHkP5Q==/<pkg>-Zl3q8XvKc0bYtqN2dHkP5Q==/..., lib/<abi>/x. Only when it fits: the caller's buffer holds n bytes */
        long k = (long)strlen(o->apps);
        if (n >= k && !strncmp(buf, o->apps, (size_t)k) && (n == k || buf[k] == '/')) {
            char spelled[PATH_MAX];
            const char *rest = buf + k;
            int restn = (int)(n - k), m;
            if (restn >= 4 && !strncmp(rest, "/lib", 4) && (restn == 4 || rest[4] == '/'))
                m = snprintf(spelled, sizeof spelled, "/data/app/~~Zl3q8XvKc0bYtqN2dHkP5Q==/%s-Zl3q8XvKc0bYtqN2dHkP5Q==/lib%s%s%.*s", o->pkg, o->libabi ? "/" : "", o->libabi ? o->libabi : "", restn - 4, rest + 4);
            else
                m = snprintf(spelled, sizeof spelled, "/data/app/~~Zl3q8XvKc0bYtqN2dHkP5Q==/%s-Zl3q8XvKc0bYtqN2dHkP5Q==%.*s", o->pkg, restn, rest);
            if (m > 0 && m < (int)sizeof spelled && m <= size) { memcpy(buf, spelled, (size_t)m); return m; }
            return n;
        }
    }
    const char *const hosts[2] = { o->dir, o->device };
    const char *const androids[2] = { "/data/user/0/", "/data/user_de/0/" };
    for (int i = 0; i < 2; i++) {
        long k = (long)strlen(hosts[i]);
        if (n < k || strncmp(buf, hosts[i], (size_t)k) || (n > k && buf[k] != '/')) continue;
        char spelled[PATH_MAX];
        int m = snprintf(spelled, sizeof spelled, "%s%s", androids[i], o->pkg);
        long rest = n - k;
        if (m < 0 || m + rest > (long)sizeof spelled || m + rest > size) return n;  /* never past the caller's buffer */
        memmove(buf + m, buf + k, (size_t)rest);
        memcpy(buf, spelled, (size_t)m);
        return m + rest;
    }
    return n;
}

long apklayer_android_spelling_own_data(char *buf, long n, long size) { return own_data_spelling(buf, n, size); }  /* paths_preload.c: realpath, getcwd */

/* apklayer patch: what a link's text (n bytes of buf, a buffer of `size`) reads as to the app: apklayer_link_target's host path under its Android name again */
long apklayer_link_spelling(char *buf, long n, long size)
{
    static const char *const names[][2] = { { "/emulated/0", "/storage/emulated/0" }, { "/self/.sdcard", "/sdcard" }, { "/self/primary", "/storage/self/primary" } };
    long k = (long)strlen(storage_env);
    if (!__atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) return n;
    if (k && n > k && !strncmp(buf, storage_env, (size_t)k))
        for (int i = 0; i < 3; i++) {
            long h = k + (long)strlen(names[i][0]), a = (long)strlen(names[i][1]);
            if (n < h || strncmp(buf + k, names[i][0], (size_t)(h - k)) || (n > h && buf[h] != '/') || a + n - h > size) continue;
            memmove(buf + a, buf + h, (size_t)(n - h));
            memcpy(buf, names[i][1], (size_t)a);
            return a + n - h;
        }
    return own_data_spelling(buf, n, size);
}

/* A file the overlay served (under the instance's or the shared Android root) spelled as Android's again, in place (readlink's buffer, n bytes,
 * no terminator): what /proc/self/fd/N links to. bionic's realpath (O_PATH, then readlink of the fd) in translated code reads it, and the guest
 * linker matches the result against its config's /system sections. Returns the new length. */
long apklayer_android_spelling(char *buf, long n, long size)
{
    n = own_data_spelling(buf, n, size);
    const char *roots[2] = { own_env, root() };
    for (int i = 0; i < 2; i++) {
        long k = roots[i] ? (long)strlen(roots[i]) : 0;
        if (!k || n <= k || strncmp(buf, roots[i], (size_t)k) || buf[k] != '/') continue;
        for (int j = 0; prefixes[j]; j++) {
            long p = (long)strlen(prefixes[j]);  /* the directory itself too ("/system": n - k == p - 1) */
            if (n - k >= p - 1 && !strncmp(buf + k, prefixes[j], (size_t)(n - k >= p ? p : p - 1))) { memmove(buf, buf + k, (size_t)(n - k)); return n - k; }
        }
    }
    return n;
}

/* apklayer patch: what Android code (bionic_translation's libc) sees: the exact directories /home and /tmp are absent (Android has neither), files below them stay
 * (the app's data and apks are host paths below /home). Only this guest hook hides them: the JVM and the glibc wrappers keep the host view, so Files.createDirectories
 * on a path below /home never meets an ENOENT parent. APKLAYER_ETC_VIEW=host turns it off. */
bool apklayer_guest_path_overrides(char **path)
{
    const char *p = *path;
    if (p && (!strncmp(p, "/home", 5) || !strncmp(p, "/tmp", 4)) && __atomic_load_n(&own_data, __ATOMIC_ACQUIRE)) {
        size_t n = p[1] == 'h' ? 5 : 4;
        const char *v = getenv("APKLAYER_ETC_VIEW");
        if ((!p[n] || (p[n] == '/' && !p[n + 1])) && !(v && !strcmp(v, "host")) && (*path = strdup("/proc/.apklayer-hidden"))) return true;
    }
    return apklayer_apply_path_overrides(path);
}

/* Hands the override function to bionic_translation's libc (loaded as a glibc library once Android code is). */
void apklayer_install_path_layer(void)
{
    void (*set)(bool (*)(char **)) = dlsym(RTLD_DEFAULT, "libc_bio_set_apply_path_overrides_func");
    if (set) set(apklayer_guest_path_overrides);
    push_app_uid();
    {   /* this process's exec environment where another process of the app can read it (its /proc/<pid>/environ view, proc_task.c) */
        extern int apklayer_proc_publish_environment(void) __attribute__((weak));
        if (apklayer_proc_publish_environment) apklayer_proc_publish_environment();
    }
    if (getenv("APKLAYER_PATHS_DEBUG")) fprintf(stderr, "[paths] path layer %s\n", set ? "installed" : "NOT installed (libc_bio not loaded)");
}
