/* LD_PRELOAD part of the path layer (PLAN archive P7.1 step 0.3): some Android libraries (libbase, libcutils, libprocessgroup) reach glibc's
 * file functions by name, past bionic_translation's libc wrappers, so Android's fixed paths must be mapped at the glibc level too.
 * This library is first in symbol lookup for every library of the process (the JVM running the native runtime, or btload) and maps
 * the path arguments through apklayer_apply_path_overrides (paths.c: an overlay of $APKLAYER_ANDROID_ROOT, else the host's file).
 * The real functions are reached with dlsym(RTLD_NEXT). Only functions that take a path are wrapped. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/statfs.h>
#include "free_space.h"
#include <sys/statvfs.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

bool apklayer_apply_path_overrides(char **path);
bool apklayer_guest_path_overrides(char **path);  /* paths.c: the same, with /home and /tmp absent (Android code's view) */
int apklayer_proc_fd(int fd);
int apklayer_proc_prctl_view(int option, long *result);  /* proc_task.c; declared before the syscall() wrapper uses it (gcc 15: implicit declarations are errors) */
long apklayer_proc_getdents64(int fd, void *buf, size_t count);
int apklayer_seq_syscall(long nr, const long *a, long *r);  /* seq_read.c */
void apklayer_seq_new_fd(long fd);
FILE *apklayer_proc_file(FILE *file);
int apklayer_proc_pid_hidden(const char *name);
int apklayer_proc_hidden_at(int dirfd, const char *path);  /* paths.c: path (relative to dirfd) names a process this app does not see */
int apklayer_data_entry_hidden(const char *name);  /* paths.c: a name in /data/data that is not this app's package */
int apklayer_is_data_root(const char *path);
#define PROC_GONE(dirfd, path) do { if (apklayer_proc_hidden_at(dirfd, path)) { errno = ENOENT; return -1; } } while (0)  /* paths.c: whether /proc/<pid> is a process this app does not see */
/* the userspace binder's nodes (binder_route.c): opened through its daemon, -2 when the path is not one */
int apklayer_binder_route_open(const char *path, int flags);
int apklayer_binder_route_exists(const char *path);
/* the sandbox's file broker (broker.c): an fd for a refused open the user may make, else the caller's result */
int apklayer_broker_open(const char *path, int flags, int mode, int failed);
int apklayer_broker_openat(int dirfd, const char *path, int flags, int mode, int failed);
/* mkdir, unlink, rmdir, rename, access, chmod, symlink, link in the granted home: 0 in place of the caller's failed result when apklayerd did it */
int apklayer_broker_change(const char *op, int dirfd, const char *path, int dirfd2, const char *to, int x, int failed);
#define CHANGE(r, op, dirfd, p, x) r = apklayer_broker_change(op, dirfd, p, AT_FDCWD, NULL, x, r)
int apklayer_broker_utimes(int dirfd, const char *path, const struct timespec t[2], int nofollow, int failed);
int apklayer_broker_fdpath(int fd, char *out, size_t n);
long apklayer_broker_xattr(const char *op, const char *path, const char *name, const void *value, void *buf, size_t size, int flags, int nofollow, long failed);
#ifndef AT_STATX_SYNC_TYPE
#define AT_STATX_SYNC_TYPE 0x6000
#endif
#define BROKER(r, p, flags, mode) r = apklayer_broker_open(p, flags, mode, r)
/* a stat the broker answers, from an O_PATH fd it opened (a file inside a directory the app's uid may not search) */
#define BROKER_STAT(r, p, nofollow, call) BROKER_STATAT(r, AT_FDCWD, p, nofollow, call)
#define BROKER_STATAT(r, dirfd, p, nofollow, call) do { if (r != 0 && errno == EACCES) { int fd_ = apklayer_broker_openat(dirfd, p, O_PATH | O_CLOEXEC | ((nofollow) ? O_NOFOLLOW : 0), 0, -1); \
    if (fd_ >= 0) { r = call; int e_ = errno; close(fd_); errno = e_; } } } while (0)
#define ROUTE(p, flags) do { int h_ = apklayer_binder_route_open(p, flags); if (h_ != -2) { DONE(m); return h_; } } while (0)  /* m: MAP's */

#include "real_symbols.h"  /* REAL(name): looked up once at load, never under another thread's dlopen */
/* apklayer patch: libhybris's linker (a Halium phone's Vulkan front end, in the same process as btload) opens the device's own /system and /vendor
 * libraries by their Android paths; mapped into the runtime's android-root it found no libvulkan.so ("not found", a null call in ANGLE's eglInitialize). */
static bool hybris_open(const char *p, void *ra)
{
    static const char *const roots[] = {"/system/", "/vendor/", "/odm/", "/product/", "/apex/", "/android/"};
    Dl_info i;
    if (!p || p[0] != '/') return false;
    /* apklayer patch (perf4 paths): the caller's verdict kept per thread by its return address (a dladdr per /system call took the loader's lock and walked
     * every loaded object: 2 us of a 3 us stat); a code address keeps its library while it is loaded, and libhybris is never unloaded */
    /* 3, not 4: gcc 15 aligns a 64-byte array to 64, the whole TLS segment with it, and the bionic slots (bionic_tls.c) then start at tp+64, not tp+16 */
    static __thread struct { void *ra; bool hybris; } seen[3];
    static __thread unsigned next;
    for (size_t k = 0; k < sizeof roots / sizeof *roots; k++) {
        if (strncmp(p, roots[k], strlen(roots[k]))) continue;
        for (int j = 0; j < 3; j++) if (seen[j].ra == ra) return seen[j].hybris;
        bool hybris = dladdr(ra, &i) && i.dli_fname && strstr(i.dli_fname, "libhybris");
        seen[next % 3].ra = ra; seen[next % 3].hybris = hybris; next++;
        return hybris;
    }
    return false;
}
#define MAP(var, p) char *var = (char *)(p); bool var##_alloc = (p) && !hybris_open(var, __builtin_return_address(0)) && apklayer_apply_path_overrides(&var)
#define DONE(var) do { if (var##_alloc) free(var); } while (0)
#define AT(var, p) MAP(var, (p) && (p)[0] == '/' ? (p) : NULL); const char *var##_use = var ? var : (p)
#define MODE(flags, mode) do { mode = 0; if ((flags) & (O_CREAT | O_TMPFILE)) { va_list ap; va_start(ap, flags); mode = va_arg(ap, int); va_end(ap); } } while (0)
/* glibc before 2.33 exports no stat or mknod functions (its headers make them calls of __xstat, __xmknod ...), so REAL finds none there: an
 * Android program's stat64 or mknod, bound to these wrappers by name, goes to the kernel (newfstatat's struct stat is glibc's on 64-bit) */
#include <sys/syscall.h>
#define SYSCALL(...) ((long (*)(long, ...))REAL(syscall))(__VA_ARGS__)
#define KSTAT(dirfd, path, st, flags) (int)SYSCALL(SYS_newfstatat, (long)(dirfd), (long)(path), (long)(st), (long)(flags))

int open(const char *path, int flags, ...) { int mode; MODE(flags, mode); MAP(m, path); ROUTE(m, flags); int r = ((int (*)(const char *, int, ...))REAL(open))(m, flags, mode); BROKER(r, m, flags, mode); DONE(m); return apklayer_proc_fd(r); }
int open64(const char *path, int flags, ...) { int mode; MODE(flags, mode); MAP(m, path); ROUTE(m, flags); int r = ((int (*)(const char *, int, ...))REAL(open64))(m, flags, mode); BROKER(r, m, flags, mode); DONE(m); return apklayer_proc_fd(r); }
int __open_2(const char *path, int flags) { MAP(m, path); ROUTE(m, flags); int r = ((int (*)(const char *, int, ...))REAL(open))(m, flags, 0); BROKER(r, m, flags, 0); DONE(m); return apklayer_proc_fd(r); }
int __open64_2(const char *path, int flags) { MAP(m, path); ROUTE(m, flags); int r = ((int (*)(const char *, int, ...))REAL(open64))(m, flags, 0); BROKER(r, m, flags, 0); DONE(m); return apklayer_proc_fd(r); }
int openat(int dirfd, const char *path, int flags, ...) { int mode; MODE(flags, mode); PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path; ROUTE(use, flags); int r = ((int (*)(int, const char *, int, ...))REAL(openat))(dirfd, use, flags, mode); r = apklayer_broker_openat(dirfd, use, flags, mode, r); DONE(m); return apklayer_proc_fd(r); }
int openat64(int dirfd, const char *path, int flags, ...) { int mode; MODE(flags, mode); PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path; ROUTE(use, flags); int r = ((int (*)(int, const char *, int, ...))REAL(openat64))(dirfd, use, flags, mode); r = apklayer_broker_openat(dirfd, use, flags, mode, r); DONE(m); return apklayer_proc_fd(r); }
int __openat_2(int dirfd, const char *path, int flags) { return openat(dirfd, path, flags, 0); }
int __openat64_2(int dirfd, const char *path, int flags) { return openat64(dirfd, path, flags, 0); }
/* fopen's open is glibc's own (not the wrapper above): a refused one goes to the broker here, with the flags its mode means */
static FILE *broker_fopen(const char *path, const char *mode, FILE *r)
{
    if (r || errno != EACCES) return r;
    int plus = strchr(mode, '+') != NULL, flags = mode[0] == 'r' ? (plus ? O_RDWR : O_RDONLY)
        : (plus ? O_RDWR : O_WRONLY) | O_CREAT | (mode[0] == 'w' ? O_TRUNC : mode[0] == 'a' ? O_APPEND : 0);
    if (strchr(mode, 'e')) flags |= O_CLOEXEC;
    if (strchr(mode, 'x')) flags |= O_EXCL;
    int fd = apklayer_broker_open(path, flags, 0666, -1);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, mode);
    if (!f) close(fd);
    return f;
}
FILE *fopen(const char *path, const char *mode) { MAP(m, path); FILE *r = ((FILE * (*)(const char *, const char *))REAL(fopen))(m, mode); r = broker_fopen(m, mode, r); DONE(m); return apklayer_proc_file(r); }
FILE *fopen64(const char *path, const char *mode) { MAP(m, path); FILE *r = ((FILE * (*)(const char *, const char *))REAL(fopen64))(m, mode); r = broker_fopen(m, mode, r); DONE(m); return apklayer_proc_file(r); }
int access(const char *path, int mode) { MAP(m, path); if (apklayer_binder_route_exists(m)) { DONE(m); return 0; } int r = ((int (*)(const char *, int))REAL(access))(m, mode); CHANGE(r, "access", AT_FDCWD, m, mode); DONE(m); return r; }
int stat(const char *path, struct stat *st) { MAP(m, path); void *f = REAL(stat); int r = f ? ((int (*)(const char *, struct stat *))f)(m, st) : KSTAT(AT_FDCWD, m, st, 0); BROKER_STAT(r, m, 0, fstat(fd_, st)); DONE(m); return r; }
int stat64(const char *path, struct stat64 *st) { MAP(m, path); void *f = REAL(stat64); int r = f ? ((int (*)(const char *, struct stat64 *))f)(m, st) : KSTAT(AT_FDCWD, m, st, 0); BROKER_STAT(r, m, 0, fstat64(fd_, st)); DONE(m); return r; }
int lstat(const char *path, struct stat *st) { MAP(m, path); void *f = REAL(lstat); int r = f ? ((int (*)(const char *, struct stat *))f)(m, st) : KSTAT(AT_FDCWD, m, st, AT_SYMLINK_NOFOLLOW); BROKER_STAT(r, m, 1, fstat(fd_, st)); DONE(m); return r; }
int lstat64(const char *path, struct stat64 *st) { MAP(m, path); void *f = REAL(lstat64); int r = f ? ((int (*)(const char *, struct stat64 *))f)(m, st) : KSTAT(AT_FDCWD, m, st, AT_SYMLINK_NOFOLLOW); BROKER_STAT(r, m, 1, fstat64(fd_, st)); DONE(m); return r; }
int fstatat(int dirfd, const char *path, struct stat *st, int flags) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path; void *f = REAL(fstatat); int r = f ? ((int (*)(int, const char *, struct stat *, int))f)(dirfd, use, st, flags) : KSTAT(dirfd, use, st, flags); BROKER_STATAT(r, dirfd, use, flags & AT_SYMLINK_NOFOLLOW, fstat(fd_, st)); DONE(m); return r; }
/* the DIR*s of /data/data and its user spellings an app process opened: readdir leaves other packages out (paths.c apklayer_data_entry_hidden) */
static DIR *data_dirs[8];
static void data_dir_note(DIR *d) { for (int i = 0; d && i < 8; i++) { DIR *z = NULL; if (__atomic_compare_exchange_n(&data_dirs[i], &z, d, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return; } }
static int is_data_dir(DIR *d) { for (int i = 0; i < 8; i++) if (__atomic_load_n(&data_dirs[i], __ATOMIC_ACQUIRE) == d) return 1; return 0; }
int closedir(DIR *d) { for (int i = 0; i < 8; i++) { DIR *z = d; __atomic_compare_exchange_n(&data_dirs[i], &z, NULL, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE); } return ((int (*)(DIR *))REAL(closedir))(d); }
DIR *opendir(const char *path) { MAP(m, path); DIR *r = ((DIR * (*)(const char *))REAL(opendir))(m);
    if (!r) { int fd = apklayer_broker_open(m, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0, -1); if (fd >= 0 && !(r = fdopendir(fd))) close(fd); } if (r && apklayer_is_data_root(path)) data_dir_note(r); DONE(m); return r; }
long apklayer_android_spelling(char *buf, long n, long size);  /* paths.c: size is the buffer: the Android spelling may be longer than the host path */
long apklayer_android_spelling_own_data(char *buf, long n, long size);  /* paths.c: only the app's own data directory's host path -> /data/user/0/<pkg> (realpath, getcwd) */
/* /proc links (an fd, the executable) to a file the overlay served read as its Android path (paths.c) */
long apklayer_proc_link_view(const char *path, char *buf, long n, size_t size);  /* proc_task.c: exe and fd links as an Android app process shows them */
static ssize_t proc_link(const char *path, char *buf, ssize_t r, size_t size)
{
    if (r > 0 && path && !strncmp(path, "/proc/", 6)) { r = apklayer_android_spelling(buf, r, (long)size); r = apklayer_proc_link_view(path, buf, r, size); }
    return r;
}
const char *apklayer_own_data_env(void);
long apklayer_link_spelling(char *buf, long n, long size);  /* paths.c: a stored host path under its Android name */
/* readlinkat of a mapped path: the link's whole text is read first (a caller's small buffer would cut the longer host path before it is spelled), then cut as the kernel does */
static ssize_t link_text(int dirfd, const char *path, char *buf, size_t n)
{
    char text[PATH_MAX];
    if (!n || !apklayer_own_data_env()) return ((ssize_t (*)(int, const char *, char *, size_t))REAL(readlinkat))(dirfd, path, buf, n);
    ssize_t r = ((ssize_t (*)(int, const char *, char *, size_t))REAL(readlinkat))(dirfd, path, text, sizeof text);
    if (r < 0) return r;
    if (strncmp(path, "/proc/", 6)) r = apklayer_link_spelling(text, r, sizeof text);  /* /proc's links: proc_link */
    if ((size_t)r > n) r = (ssize_t)n;
    memcpy(buf, text, (size_t)r);
    return r;
}
ssize_t apklayer_virtual_readlink(const char *mapped, char *buf, size_t n);  /* paths.c: /data/data, /sdcard and /storage/self/primary read as Android's links; -2 for any other path */
ssize_t readlink(const char *path, char *buf, size_t n) { MAP(m, path); ssize_t r = apklayer_virtual_readlink(m, buf, n); if (r == -2) r = link_text(AT_FDCWD, m, buf, n); DONE(m); return proc_link(path, buf, r, n); }

/* readdir on /proc leaves out the processes the app does not see (paths.c apklayer_proc_pid_hidden); the directory is told by its device and inode */
static int is_proc_dir(DIR *d)
{
    static dev_t dev; static ino_t ino; static int known;
    struct stat st, mine;
    if (!known) { if (KSTAT(AT_FDCWD, "/proc", &st, 0)) return 0; dev = st.st_dev; ino = st.st_ino; known = 1; }
    return (mine.st_ino = 0, (int)SYSCALL(SYS_fstat, (long)dirfd(d), (long)&mine) == 0) && mine.st_ino == ino && mine.st_dev == dev;
}
int apklayer_proc_map_hidden(int dirfd, const char *path);
#define PROC_READDIR(name, type) struct type *name(DIR *d) { struct type *(*real)(DIR *) = (struct type *(*)(DIR *))REAL(name); struct type *e; \
    int proc = -1, data = is_data_dir(d); while ((e = real(d))) { if (apklayer_proc_map_hidden(dirfd(d), e->d_name)) continue; if (data) { if (!apklayer_data_entry_hidden(e->d_name)) return e; continue; } \
        if (e->d_name[0] < '0' || e->d_name[0] > '9') return e; if (proc < 0) proc = is_proc_dir(d); \
        if (!proc || !apklayer_proc_pid_hidden(e->d_name)) return e; } return NULL; }
PROC_READDIR(readdir, dirent)
PROC_READDIR(readdir64, dirent64)

/* What Java's file APIs (java.io, NIO) call besides the above, so that a mapped directory (/storage, paths.c) can be written: one path argument,
 * or an absolute one for the *at forms. */
#define WRAP(ret, name, params, types, ...) ret name params { MAP(m, path); ret r = ((ret (*) types)REAL(name))(__VA_ARGS__); DONE(m); return r; }
#define WRAPAT(ret, name, params, types, ...) ret name params { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path; \
    ret r = ((ret (*) types)REAL(name))(__VA_ARGS__); DONE(m); return r; }
int mkdir(const char *path, mode_t mode) { MAP(m, path); int r = ((int (*)(const char *, mode_t))REAL(mkdir))(m, mode); CHANGE(r, "mkdir", AT_FDCWD, m, (int)mode); DONE(m); return r; }
int rmdir(const char *path) { MAP(m, path); int r = ((int (*)(const char *))REAL(rmdir))(m); CHANGE(r, "rmdir", AT_FDCWD, m, 0); DONE(m); return r; }
int unlink(const char *path) { MAP(m, path); int r = ((int (*)(const char *))REAL(unlink))(m); CHANGE(r, "unlink", AT_FDCWD, m, 0); DONE(m); return r; }
/* glibc's remove tries unlink then rmdir through its own calls: the broker likewise */
int remove(const char *path) { MAP(m, path); int r = ((int (*)(const char *))REAL(remove))(m);
    if (r != 0 && (errno == EACCES || errno == EPERM)) { int e = errno; CHANGE(r, "unlink", AT_FDCWD, m, 0); if (r != 0 && errno == EISDIR) { errno = e; CHANGE(r, "rmdir", AT_FDCWD, m, 0); } }
    DONE(m); return r; }
WRAP(int, chdir, (const char *path), (const char *), m)
int chmod(const char *path, mode_t mode) { MAP(m, path); int r = ((int (*)(const char *, mode_t))REAL(chmod))(m, mode); CHANGE(r, "chmod", AT_FDCWD, m, (int)mode); DONE(m); return r; }
WRAP(int, chown, (const char *path, uid_t u, gid_t g), (const char *, uid_t, gid_t), m, u, g)
WRAP(int, lchown, (const char *path, uid_t u, gid_t g), (const char *, uid_t, gid_t), m, u, g)
WRAP(int, truncate, (const char *path, off_t n), (const char *, off_t), m, n)
WRAP(int, truncate64, (const char *path, off64_t n), (const char *, off64_t), m, n)
/* utimes, lutimes, utimensat, futimens: refused to the app's uid in the granted home (not the file's owner): apklayerd sets the times */
static int times_of(const struct timeval *t, struct timespec ts[2]) { if (!t) return 0; for (int i = 0; i < 2; i++) { ts[i].tv_sec = t[i].tv_sec; ts[i].tv_nsec = t[i].tv_usec * 1000; } return 1; }
int utimes(const char *path, const struct timeval t[2]) { MAP(m, path); struct timespec ts[2]; int r = ((int (*)(const char *, const struct timeval *))REAL(utimes))(m, t);
    r = apklayer_broker_utimes(AT_FDCWD, m, times_of(t, ts) ? ts : NULL, 0, r); DONE(m); return r; }
int lutimes(const char *path, const struct timeval t[2]) { MAP(m, path); struct timespec ts[2]; int r = ((int (*)(const char *, const struct timeval *))REAL(lutimes))(m, t);
    r = apklayer_broker_utimes(AT_FDCWD, m, times_of(t, ts) ? ts : NULL, 1, r); DONE(m); return r; }
int futimens(int fd, const struct timespec t[2]) { char p[4096]; int r = ((int (*)(int, const struct timespec *))REAL(futimens))(fd, t);
    if (r != 0 && (errno == EACCES || errno == EPERM) && apklayer_broker_fdpath(fd, p, sizeof p)) r = apklayer_broker_utimes(AT_FDCWD, p, t, 0, r); return r; }
/* the free-space answers: cut to what is really there behind a sparse /home (free_space.h) */
#define SPACE(name, type, block) int name(const char *path, struct type *s) { MAP(m, path); int r = ((int (*)(const char *, struct type *))REAL(name))(m, s); \
    if (r == 0) { int e = errno; statvfs_fn vfs = (statvfs_fn)REAL(statvfs); s->f_bavail = free_space_blocks(m, s->f_bavail, s->block, vfs); \
        if (s->f_bfree > s->f_bavail && s->f_bavail == 0) s->f_bfree = 0; errno = e; } DONE(m); return r; }
SPACE(statvfs, statvfs, f_frsize)
SPACE(statvfs64, statvfs64, f_frsize)
SPACE(statfs, statfs, f_bsize)
SPACE(statfs64, statfs64, f_bsize)
/* a link to another process's /proc entry would be followed by the kernel past the path layer: not made (the target is no path of this app's view) */
void apklayer_note_symlink(const char *linkpath);
const char *apklayer_link_target(const char *linkpath, const char *target, char *buf);  /* buf: PATH_MAX bytes for the host path to store */
int symlink(const char *target, const char *path) { char host[PATH_MAX]; apklayer_note_symlink(path); target = apklayer_link_target(path, target, host); if (apklayer_proc_hidden_at(AT_FDCWD, target)) { errno = ENOENT; return -1; } MAP(m, path); int r = ((int (*)(const char *, const char *))REAL(symlink))(target, m);
    r = apklayer_broker_change("symlink", AT_FDCWD, m, AT_FDCWD, target, 0, r); DONE(m); return r; }
int fstatat64(int dirfd, const char *path, struct stat64 *st, int flags) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path;
    void *f = REAL(fstatat64); int r = f ? ((int (*)(int, const char *, struct stat64 *, int))f)(dirfd, use, st, flags) : KSTAT(dirfd, use, st, flags); BROKER_STATAT(r, dirfd, use, flags & AT_SYMLINK_NOFOLLOW, fstat64(fd_, st)); DONE(m); return r; }
int statx(int dirfd, const char *path, int flags, unsigned int mask, struct statx *st) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path;
    int r = ((int (*)(int, const char *, int, unsigned int, struct statx *))REAL(statx))(dirfd, use, flags, mask, st);
    BROKER_STATAT(r, dirfd, use, flags & AT_SYMLINK_NOFOLLOW, ((int (*)(int, const char *, int, unsigned int, struct statx *))REAL(statx))(fd_, "", AT_EMPTY_PATH | (flags & AT_STATX_SYNC_TYPE), mask, st)); DONE(m); return r; }
/* glibc before 2.33's own entry points, which programs built against it call (the Temurin JDK of the Sailfish package: java.io.File's
 * exists/isDirectory call __xstat64, so Termux's /data/data/com.termux/files was the host's). On a newer glibc they are compat symbols dlsym
 * does not return (an old program on it binds to these): the kernel's call. */
int __xstat(int ver, const char *path, struct stat *st);
int __xstat64(int ver, const char *path, struct stat64 *st);
int __lxstat(int ver, const char *path, struct stat *st);
int __lxstat64(int ver, const char *path, struct stat64 *st);
int __fxstatat(int ver, int dirfd, const char *path, struct stat *st, int flags);
int __fxstatat64(int ver, int dirfd, const char *path, struct stat64 *st, int flags);
static int old_stat(void *real, bool at, int ver, int dirfd, const char *path, void *st, int flags)
{
    MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path;
    int r = !real ? KSTAT(dirfd, use, st, flags)
        : at ? ((int (*)(int, int, const char *, void *, int))real)(ver, dirfd, use, st, flags) : ((int (*)(int, const char *, void *))real)(ver, use, st);
    BROKER_STATAT(r, dirfd, use, flags & AT_SYMLINK_NOFOLLOW, KSTAT(fd_, "", st, AT_EMPTY_PATH));
    DONE(m); return r;
}
int __xstat(int ver, const char *path, struct stat *st) { return old_stat(REAL(__xstat), false, ver, AT_FDCWD, path, st, 0); }
int __xstat64(int ver, const char *path, struct stat64 *st) { return old_stat(REAL(__xstat64), false, ver, AT_FDCWD, path, st, 0); }
int __lxstat(int ver, const char *path, struct stat *st) { return old_stat(REAL(__lxstat), false, ver, AT_FDCWD, path, st, AT_SYMLINK_NOFOLLOW); }
int __lxstat64(int ver, const char *path, struct stat64 *st) { return old_stat(REAL(__lxstat64), false, ver, AT_FDCWD, path, st, AT_SYMLINK_NOFOLLOW); }
int __fxstatat(int ver, int dirfd, const char *path, struct stat *st, int flags) { return old_stat(REAL(__fxstatat), true, ver, dirfd, path, st, flags); }
int __fxstatat64(int ver, int dirfd, const char *path, struct stat64 *st, int flags) { return old_stat(REAL(__fxstatat64), true, ver, dirfd, path, st, flags); }
int faccessat(int dirfd, const char *path, int mode, int flags) { AT(m, path); int r = ((int (*)(int, const char *, int, int))REAL(faccessat))(dirfd, m_use, mode, flags);
    CHANGE(r, "access", dirfd, m_use, mode); DONE(m); return r; }
int mkdirat(int dirfd, const char *path, mode_t mode) { AT(m, path); int r = ((int (*)(int, const char *, mode_t))REAL(mkdirat))(dirfd, m_use, mode);
    CHANGE(r, "mkdir", dirfd, m_use, (int)mode); DONE(m); return r; }
int unlinkat(int dirfd, const char *path, int flags) { AT(m, path); int r = ((int (*)(int, const char *, int))REAL(unlinkat))(dirfd, m_use, flags);
    CHANGE(r, (flags & AT_REMOVEDIR) ? "rmdir" : "unlink", dirfd, m_use, 0); DONE(m); return r; }
int fchmodat(int dirfd, const char *path, mode_t mode, int flags) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path;
    int r = ((int (*)(int, const char *, mode_t, int))REAL(fchmodat))(dirfd, use, mode, flags); if (!flags) CHANGE(r, "chmod", dirfd, use, (int)mode); DONE(m); return r; }
int utimensat(int dirfd, const char *path, const struct timespec t[2], int flags) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path;
    int r = ((int (*)(int, const char *, const struct timespec *, int))REAL(utimensat))(dirfd, use, t, flags);
    r = apklayer_broker_utimes(dirfd, use, t, flags & AT_SYMLINK_NOFOLLOW, r); DONE(m); return r; }
int rename(const char *from, const char *to) { MAP(a, from); MAP(b, to); int r = ((int (*)(const char *, const char *))REAL(rename))(a, b);
    r = apklayer_broker_change("rename", AT_FDCWD, a, AT_FDCWD, b, 0, r); DONE(a); DONE(b); return r; }
int link(const char *from, const char *to) { MAP(a, from); MAP(b, to); int r = ((int (*)(const char *, const char *))REAL(link))(a, b);
    r = apklayer_broker_change("link", AT_FDCWD, a, AT_FDCWD, b, 0, r); DONE(a); DONE(b); return r; }
/* A removable drive's /storage/<uuid> is a link in the storage directory to the desktop's mount (HostVolumes.Removable): a path that resolved
 * into that mount is spelled through the link again (/storage/<uuid>/..., or /mnt/media_rw/<uuid>/... as asked), as vold's mounts are.
 * Returns r, or a new string when resolved was NULL. */
static char *drive_spelling(const char *path, const char *storage, size_t n, char *r, char *resolved)
{
    const char *name = !strncmp(path, "/storage/", 9) ? path + 9 : !strncmp(path, "/mnt/media_rw/", 14) ? path + 14 : NULL;
    if (!name) return r;
    const char *slash = strchr(name, '/');
    char link[4096], target[4096];
    if (snprintf(link, sizeof link, "%s/%.*s", storage, slash ? (int)(slash - name) : (int)strlen(name), name) >= (int)sizeof link) return r;
    struct stat st;
    if (lstat(link, &st) != 0 || !S_ISLNK(st.st_mode) || !((char *(*)(const char *, char *))REAL(realpath))(link, target)) return r;
    size_t t = strlen(target);
    if (strncmp(r, target, t) || (r[t] && r[t] != '/')) return r;
    char spelled[4096];
    if (snprintf(spelled, sizeof spelled, "%.*s%s%s", (int)(name - 1 - path), path, link + n, r + t) >= (int)sizeof spelled) return r;
    if (resolved) { if (strlen(spelled) < 4096) strcpy(r, spelled); return r; }  /* the caller's buffer holds PATH_MAX */
    char *copy = strdup(spelled);
    if (!copy) return r;
    free(r);
    return copy;
}

/* The app's own directories under Android's names in a path a libc call returned. The Android spelling can be longer than the host path, so a buffer is never grown in
 * place: a caller's buffer (room = its size, or 0 for none) is rewritten only when the new name fits, a malloc'd result (glibc sizes it exactly: realpath(p, NULL),
 * getcwd(NULL, 0), get_current_dir_name) is replaced by a new allocation. */
static char *own_spelled(char *r, size_t room, int heap)
{
    if (!r) return r;
    char tmp[PATH_MAX];
    size_t len = strlen(r);
    if (len >= sizeof tmp) return r;
    memcpy(tmp, r, len + 1);
    long spelled = apklayer_android_spelling_own_data(tmp, (long)len, (long)sizeof tmp - 1);
    if (spelled == (long)len && !memcmp(tmp, r, len)) return r;
    tmp[spelled] = 0;
    if (heap) { char *n = strdup(tmp); if (!n) return r; free(r); return n; }
    if ((size_t)spelled + 1 <= room) memcpy(r, tmp, (size_t)spelled + 1);
    return r;
}

/* The working directory under its Android name: an app is started in its install directory (cli/run.cpp), which the path layer spells /data/app/~~apklayer/<pkg>-apklayer
 * (paths.c own_apk_path and its reverse); getcwd and get_current_dir_name would otherwise name the host's path. The real directory is unchanged: relative opens still
 * resolve in it, and chdir back to the spelled name maps there. In place (the spelling is never longer than the host path). */
char *getcwd(char *buf, size_t size)
{
    char *r = ((char *(*)(char *, size_t))REAL(getcwd))(buf, size);
    return own_spelled(r, buf ? size : 0, buf == NULL);
}
char *get_current_dir_name(void)
{
    return own_spelled(((char *(*)(void))REAL(get_current_dir_name))(), 0, 1);
}

/* A resolved path below the storage directory is spelled as Android's again (/storage/...): callers compare it with the volume paths. */
char *realpath(const char *path, char *resolved)
{
    MAP(m, path);
    char *r = ((char *(*)(const char *, char *))REAL(realpath))(m, resolved);
    const char *storage = getenv("APKLAYER_STORAGE"), *data = getenv("APKLAYER_DATA");
    size_t n = storage ? strlen(storage) : 0, d = data ? strlen(data) : 0;
    r = own_spelled(r, resolved ? PATH_MAX : 0, resolved == NULL);  /* the app's own directories as /data/user/0/<pkg>, /data/app/~~... */
    if (r && d >= 5 && apklayer_own_data_env() && !strncmp(r, data, d) && (r[d] == 0 || r[d] == '/')) { memcpy(r, "/data", 5); memmove(r + 5, r + d, strlen(r + d) + 1); }  /* an app's: the instance's /data */
    else if (r && n >= 8 && !strncmp(r, storage, n) && (r[n] == 0 || r[n] == '/')) { memcpy(r, "/storage", 8); memmove(r + 8, r + n, strlen(r + n) + 1); }
    else if (r && n >= 8 && path) r = drive_spelling(path, storage, n, r, resolved);
    DONE(m);
    return r;
}
char *__realpath_chk(const char *path, char *resolved, size_t n) { (void)n; return realpath(path, resolved); }  /* the JDK's libjava and libnio are built with fortify */
int renameat(int fd1, const char *from, int fd2, const char *to) {
    MAP(a, from && from[0] == '/' ? from : NULL); MAP(b, to && to[0] == '/' ? to : NULL);
    int r = ((int (*)(int, const char *, int, const char *))REAL(renameat))(fd1, a ? a : from, fd2, b ? b : to);
    r = apklayer_broker_change("rename", fd1, a ? a : from, fd2, b ? b : to, 0, r); DONE(a); DONE(b); return r;
}

/* The rest that bionic code and the JDK reach by name and glibc does not route through the functions above (bionic_translation hands an unwrapped
 * libc symbol to glibc's): the other *at forms, creat and mknod, extended attributes, inotify (FileObserver), and the glibc functions that open
 * through internal calls (mkstemp family, scandir, freopen). */
#include <sys/inotify.h>
#include <sys/xattr.h>
WRAP(int, creat, (const char *path, mode_t mode), (const char *, mode_t), m, mode)
WRAP(int, creat64, (const char *path, mode_t mode), (const char *, mode_t), m, mode)
WRAP(int, mkfifo, (const char *path, mode_t mode), (const char *, mode_t), m, mode)
int mknod(const char *path, mode_t mode, dev_t dev) { return mknodat(AT_FDCWD, path, mode, dev); }
WRAPAT(int, mkfifoat, (int dirfd, const char *path, mode_t mode), (int, const char *, mode_t), dirfd, use, mode)
int mknodat(int dirfd, const char *path, mode_t mode, dev_t dev) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path; void *f = REAL(mknodat);
    int r = f ? ((int (*)(int, const char *, mode_t, dev_t))f)(dirfd, use, mode, dev) : (int)SYSCALL(SYS_mknodat, (long)dirfd, (long)use, (long)mode, (long)dev); DONE(m); return r; }
WRAPAT(int, fchownat, (int dirfd, const char *path, uid_t u, gid_t g, int flags), (int, const char *, uid_t, gid_t, int), dirfd, use, u, g, flags)
ssize_t readlinkat(int dirfd, const char *path, char *buf, size_t n) { PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path;
    ssize_t r = apklayer_virtual_readlink(m, buf, n); if (r == -2) r = link_text(dirfd, use, buf, n); DONE(m); return proc_link(path, buf, r, n); }
/* the fortified spellings (Android code built with FORTIFY: Berberis's guest readlink): the buffer is at least n here */
ssize_t __readlinkat_chk(int dirfd, const char *path, char *buf, size_t n, size_t buflen) { if (n > buflen) abort(); return readlinkat(dirfd, path, buf, n); }
ssize_t __readlink_chk(const char *path, char *buf, size_t n, size_t buflen) { if (n > buflen) abort(); return readlink(path, buf, n); }
int symlinkat(const char *target, int dirfd, const char *path) { char host[PATH_MAX]; apklayer_note_symlink(dirfd == AT_FDCWD ? path : NULL); target = apklayer_link_target(dirfd == AT_FDCWD ? path : NULL, target, host); if (apklayer_proc_hidden_at(AT_FDCWD, target)) { errno = ENOENT; return -1; } PROC_GONE(dirfd, path); MAP(m, path && path[0] == '/' ? path : NULL); const char *use = m ? m : path; int r = ((int (*)(const char *, int, const char *))REAL(symlinkat))(target, dirfd, use); DONE(m); return r; }
/* extended attributes: refused to the app's uid on the user's files in the granted home (user.* needs the file's permissions): apklayerd does them */
#define XSET(name, nf) int name(const char *path, const char *n, const void *v, size_t sz, int f) { MAP(m, path); \
    int r = ((int (*)(const char *, const char *, const void *, size_t, int))REAL(name))(m, n, v, sz, f); r = (int)apklayer_broker_xattr("setxattr", m, n, v, NULL, sz, f, nf, r); DONE(m); return r; }
#define XGET(name, nf) ssize_t name(const char *path, const char *n, void *v, size_t sz) { MAP(m, path); \
    ssize_t r = ((ssize_t (*)(const char *, const char *, void *, size_t))REAL(name))(m, n, v, sz); r = apklayer_broker_xattr("getxattr", m, n, NULL, v, sz, 0, nf, r); DONE(m); return r; }
#define XLIST(name, nf) ssize_t name(const char *path, char *list, size_t sz) { MAP(m, path); \
    ssize_t r = ((ssize_t (*)(const char *, char *, size_t))REAL(name))(m, list, sz); r = apklayer_broker_xattr("listxattr", m, NULL, NULL, list, sz, 0, nf, r); DONE(m); return r; }
#define XREMOVE(name, nf) int name(const char *path, const char *n) { MAP(m, path); \
    int r = ((int (*)(const char *, const char *))REAL(name))(m, n); r = (int)apklayer_broker_xattr("removexattr", m, n, NULL, NULL, 0, 0, nf, r); DONE(m); return r; }
XSET(setxattr, 0) XSET(lsetxattr, 1) XGET(getxattr, 0) XGET(lgetxattr, 1) XLIST(listxattr, 0) XLIST(llistxattr, 1) XREMOVE(removexattr, 0) XREMOVE(lremovexattr, 1)
/* the fd forms (java.nio's UserDefinedFileAttributeView): by the path the fd names */
#define FPATH(r_, call) char p_[4096]; if (r_ < 0 && (errno == EACCES || errno == EPERM) && apklayer_broker_fdpath(fd, p_, sizeof p_)) r_ = call
int fsetxattr(int fd, const char *n, const void *v, size_t sz, int f) { int r = ((int (*)(int, const char *, const void *, size_t, int))REAL(fsetxattr))(fd, n, v, sz, f);
    FPATH(r, (int)apklayer_broker_xattr("setxattr", p_, n, v, NULL, sz, f, 0, r)); return r; }
ssize_t fgetxattr(int fd, const char *n, void *v, size_t sz) { ssize_t r = ((ssize_t (*)(int, const char *, void *, size_t))REAL(fgetxattr))(fd, n, v, sz);
    FPATH(r, apklayer_broker_xattr("getxattr", p_, n, NULL, v, sz, 0, 0, r)); return r; }
ssize_t flistxattr(int fd, char *list, size_t sz) { ssize_t r = ((ssize_t (*)(int, char *, size_t))REAL(flistxattr))(fd, list, sz);
    FPATH(r, apklayer_broker_xattr("listxattr", p_, NULL, NULL, list, sz, 0, 0, r)); return r; }
int fremovexattr(int fd, const char *n) { int r = ((int (*)(int, const char *))REAL(fremovexattr))(fd, n);
    FPATH(r, (int)apklayer_broker_xattr("removexattr", p_, n, NULL, NULL, 0, 0, 0, r)); return r; }
int inotify_add_watch(int fd, const char *path, uint32_t mask) { MAP(m, path); int r = ((int (*)(int, const char *, uint32_t))REAL(inotify_add_watch))(fd, m, mask); DONE(m); return r; }
int linkat(int fd1, const char *from, int fd2, const char *to, int flags) {
    AT(a, from); AT(b, to); int r = ((int (*)(int, const char *, int, const char *, int))REAL(linkat))(fd1, a_use, fd2, b_use, flags); DONE(a); DONE(b); return r;
}
int renameat2(int fd1, const char *from, int fd2, const char *to, unsigned int flags) {
    AT(a, from); AT(b, to); int r = ((int (*)(int, const char *, int, const char *, unsigned int))REAL(renameat2))(fd1, a_use, fd2, b_use, flags);
    r = apklayer_broker_change("rename", fd1, a_use, fd2, b_use, (int)flags, r);  /* RENAME_NOREPLACE and RENAME_EXCHANGE too */
    DONE(a); DONE(b); return r;
}
FILE *freopen(const char *path, const char *mode, FILE *f) { MAP(m, path); FILE *r = ((FILE * (*)(const char *, const char *, FILE *))REAL(freopen))(m, mode, f); DONE(m); return apklayer_proc_file(r); }
FILE *freopen64(const char *path, const char *mode, FILE *f) { MAP(m, path); FILE *r = ((FILE * (*)(const char *, const char *, FILE *))REAL(freopen64))(m, mode, f); DONE(m); return apklayer_proc_file(r); }
/* A folder of the granted home the app's uid may not read: scandir's own opendir is glibc-internal, so the list is made here from the broker's fd
 * (struct dirent and dirent64 are one layout on 64-bit). */
static int broker_scandir(const char *m, struct dirent64 ***list, int (*filter)(const struct dirent64 *), int (*compare)(const struct dirent64 **, const struct dirent64 **))
{
    int fd = apklayer_broker_open(m, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0, -1);
    DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
    if (!d) { if (fd >= 0) close(fd); return -1; }
    struct dirent64 **v = NULL, *e;
    size_t n = 0, cap = 0;
    while ((e = readdir64(d))) {
        if (filter && !filter(e)) continue;
        struct dirent64 *c = malloc(e->d_reclen > sizeof *e ? e->d_reclen : sizeof *e);
        void *grown = n == cap ? realloc(v, (cap ? cap * 2 : 16) * sizeof *v) : v;
        if (grown && n == cap) { v = grown; cap = cap ? cap * 2 : 16; }
        if (!c || !grown) { free(c); while (n) free(v[--n]); free(v); closedir(d); errno = ENOMEM; return -1; }
        memcpy(c, e, e->d_reclen > sizeof *e ? e->d_reclen : sizeof *e);
        v[n++] = c;
    }
    closedir(d);
    if (compare && n) qsort(v, n, sizeof *v, (int (*)(const void *, const void *))compare);
    *list = v;
    return (int)n;
}
/* mkstemp and mkdtemp in such a folder: glibc's names are random too, so the same is made here (mapped path t, its last suffix + 6 characters the template) */
static int broker_template(char *t, size_t suffix, int flags, int dir)
{
    size_t len = strlen(t);
    if (len < suffix + 6) { errno = EINVAL; return -1; }  /* glibc checked the X's before it failed on the folder, and left random ones */
    static const char set[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    static unsigned seed;
    if (!seed) seed = (unsigned)getpid() * 2654435761u ^ (unsigned)time(NULL);
    for (int tries = 0; tries < 100; tries++) {
        for (int i = 0; i < 6; i++) t[len - suffix - 6 + i] = set[rand_r(&seed) % (sizeof set - 1)];
        errno = EACCES;
        int fd = dir ? apklayer_broker_change("mkdir", AT_FDCWD, t, AT_FDCWD, NULL, 0700, -1)
                     : apklayer_broker_open(t, ((flags & ~O_ACCMODE) | O_RDWR | O_CREAT | O_EXCL), 0600, -1);
        if (fd >= 0) return fd;
        if (errno != EEXIST) return -1;
    }
    errno = EEXIST;
    return -1;
}
/* scandir reads the directory inside glibc, past the readdir above: the pids of other cgroups (and, in /data/data, other packages) leave the list.
 * The kept entries are moved to the front in order and the rest freed; the count shrinks, the array keeps its allocation (the caller frees the array and each kept entry). */
static int proc_dir_path(const char *path) { return path && (!strcmp(path, "/proc") || !strcmp(path, "/proc/")); }
#define SCANDIR_FILTER(list, r, proc, data) do { int k_ = 0; \
    for (int i_ = 0; i_ < (r); i_++) { const char *n_ = (*(list))[i_]->d_name; \
        if ((data) ? apklayer_data_entry_hidden(n_) : ((proc) && n_[0] >= '0' && n_[0] <= '9' && apklayer_proc_pid_hidden(n_))) free((*(list))[i_]); \
        else (*(list))[k_++] = (*(list))[i_]; } \
    (r) = k_; } while (0)
int scandir(const char *path, struct dirent ***list, int (*filter)(const struct dirent *), int (*compare)(const struct dirent **, const struct dirent **)) {
    MAP(m, path); int proc = proc_dir_path(path), data = apklayer_is_data_root(path);
    int r = ((int (*)(const char *, struct dirent ***, void *, void *))REAL(scandir))(m, list, filter, compare);
    if (r < 0 && errno == EACCES) r = broker_scandir(m, (struct dirent64 ***)list, (void *)filter, (void *)compare);
    if (r > 0 && (proc || data)) SCANDIR_FILTER(list, r, proc, data);
    DONE(m); return r;
}
int scandir64(const char *path, struct dirent64 ***list, int (*filter)(const struct dirent64 *), int (*compare)(const struct dirent64 **, const struct dirent64 **)) {
    MAP(m, path); int proc = proc_dir_path(path), data = apklayer_is_data_root(path);
    int r = ((int (*)(const char *, struct dirent64 ***, void *, void *))REAL(scandir64))(m, list, filter, compare);
    if (r < 0 && errno == EACCES) r = broker_scandir(m, list, (void *)filter, (void *)compare);
    if (r > 0 && (proc || data)) SCANDIR_FILTER(list, r, proc, data);
    DONE(m); return r;
}
/* The mkstemp family fills the template's last characters in: the mapped copy differs only in its prefix, so its tail is the caller's name. */
#define TEMPLATE(ret, name, params, types, tail, fl, ...) ret name params { \
    MAP(m, path); ret r = ((ret (*) types)REAL(name))(__VA_ARGS__); \
    if (r < 0 && errno == EACCES) r = broker_template(m, (tail) - 6, fl, 0); \
    if (m_alloc) { size_t n_ = (tail), lp_ = strlen(path), lm_ = strlen(m); if (n_ <= lp_ && n_ <= lm_) memcpy(path + lp_ - n_, m + lm_ - n_, n_); free(m); } \
    return r; }
TEMPLATE(int, mkstemp, (char *path), (char *), 6, 0, m)
TEMPLATE(int, mkstemp64, (char *path), (char *), 6, 0, m)
TEMPLATE(int, mkostemp, (char *path, int flags), (char *, int), 6, flags, m, flags)
TEMPLATE(int, mkostemp64, (char *path, int flags), (char *, int), 6, flags, m, flags)
TEMPLATE(int, mkstemps, (char *path, int suffix), (char *, int), 6 + (size_t)suffix, 0, m, suffix)
TEMPLATE(int, mkostemps, (char *path, int suffix, int flags), (char *, int, int), 6 + (size_t)suffix, flags, m, suffix, flags)
TEMPLATE(int, mkstemps64, (char *path, int suffix), (char *, int), 6 + (size_t)suffix, 0, m, suffix)
TEMPLATE(int, mkostemps64, (char *path, int suffix, int flags), (char *, int, int), 6 + (size_t)suffix, flags, m, suffix, flags)
char *mkdtemp(char *path) {
    MAP(m, path); char *r = ((char *(*)(char *))REAL(mkdtemp))(m);
    if (!r && errno == EACCES && broker_template(m, 0, 0, 1) == 0) r = m;
    if (m_alloc) { size_t lp = strlen(path), lm = strlen(m); if (lp >= 6 && lm >= 6) memcpy(path + lp - 6, m + lm - 6, 6); free(m); }
    return r ? path : NULL;
}

/* An AF_UNIX address with a file path goes through the path layer as open() does (apklayer patch: an app's LocalSocket in /data/data/<pkg>/cache,
 * OpenVPN's management socket, WireGuard's UAPI socket). True with `out` and `len` set when the path was an Android one that maps (and fits). */
bool apklayer_unix_address(const struct sockaddr *a, socklen_t *len, struct sockaddr_un *out)
{
    size_t head = offsetof(struct sockaddr_un, sun_path);
    if (!a || *len <= head + 1 || a->sa_family != AF_UNIX || ((const struct sockaddr_un *)a)->sun_path[0] != '/') return false;
    char path[sizeof out->sun_path + 1], *m = path;
    size_t n = strnlen(((const struct sockaddr_un *)a)->sun_path, *len - head);
    if (n >= sizeof path) return false;
    memcpy(path, ((const struct sockaddr_un *)a)->sun_path, n);
    path[n] = 0;
    bool alloc = apklayer_apply_path_overrides(&m), ok = strlen(m) < sizeof out->sun_path;
    if (ok) { memset(out, 0, sizeof *out); out->sun_family = AF_UNIX; strcpy(out->sun_path, m); *len = (socklen_t)(head + strlen(m) + 1); }
    if (alloc) free(m);
    return ok;
}
int bind(int fd, const struct sockaddr *a, socklen_t len) { struct sockaddr_un u; if (apklayer_unix_address(a, &len, &u)) a = (const struct sockaddr *)&u; return ((int (*)(int, const struct sockaddr *, socklen_t))REAL(bind))(fd, a, len); }
int connect(int fd, const struct sockaddr *a, socklen_t len) { struct sockaddr_un u; if (apklayer_unix_address(a, &len, &u)) a = (const struct sockaddr *)&u; return ((int (*)(int, const struct sockaddr *, socklen_t))REAL(connect))(fd, a, len); }

/* Raw syscall() with a path: a native bridge's kernel emulation (Berberis) runs a guest's stat, access, readlink ... as the host syscall, so a
 * translated library's Android paths (its linker's /system/etc/ld.config.arm64.txt) reach the path layer only here. The *at forms with an
 * absolute path; the argument stays the caller's for any other number. */
#include <sys/syscall.h>
#ifndef SYS_statx  /* kernel headers before 4.11 (Sailfish OS 5.0's are 3.18); the kernel may still have it */
#if defined(__aarch64__)
#define SYS_statx 291
#elif defined(__x86_64__)
#define SYS_statx 332
#endif
#endif
#if !defined(SYS_newfstatat) && defined(SYS_fstatat64)
#define SYS_newfstatat SYS_fstatat64  /* its 32-bit name (the 32-bit app process) */
#endif
long syscall(long nr, ...)
{
    va_list ap;
    va_start(ap, nr);
    long a[6];
    for (int i = 0; i < 6; i++) a[i] = va_arg(ap, long);
    va_end(ap);
    if (nr == SYS_getdents64) return apklayer_proc_getdents64((int)a[0], (void *)a[1], (size_t)a[2]);
    long seq;
    if (apklayer_seq_syscall(nr, a, &seq)) return seq;  /* seq_read.c: the served maps/mounts memfds read like seq_files */
    int at = nr == SYS_openat || nr == SYS_newfstatat || nr == SYS_faccessat || nr == SYS_readlinkat || nr == SYS_statx || nr == SYS_mkdirat ||
             nr == SYS_unlinkat || nr == SYS_fchmodat || nr == SYS_fchownat || nr == SYS_utimensat || nr == SYS_mknodat ||
             nr == SYS_renameat || nr == SYS_renameat2 || nr == SYS_linkat
#ifdef SYS_faccessat2
             || nr == SYS_faccessat2
#endif
             ;
    int two = nr == SYS_renameat || nr == SYS_renameat2 || nr == SYS_linkat;  /* (fd, path, fd, path, ...) */
    /* the other spellings (a translated Gecko's profile lock is symlinkat(target, fd, "<profile>/lock"), ENOENT on a host without /data/data): the
     * link's own path is argument 3, its target text is the caller's; truncate, statfs and chdir take the path first */
    int link = nr == SYS_symlinkat, first = nr == SYS_truncate || nr == SYS_statfs || nr == SYS_chdir;
    const char *path = at ? (const char *)a[1] : link ? (const char *)a[2] : first ? (const char *)a[0] : NULL, *path2 = two ? (const char *)a[3] : NULL;
    char host[PATH_MAX];
    if (at) PROC_GONE((int)a[0], path);
    if (link) { apklayer_note_symlink((int)a[1] == AT_FDCWD ? path : NULL); PROC_GONE((int)a[1], path); a[0] = (long)apklayer_link_target((int)a[1] == AT_FDCWD ? path : NULL, (const char *)a[0], host); }
    if (two) PROC_GONE((int)a[2], path2);
    char *m = (path && path[0] == '/') ? (char *)path : NULL;  /* raw syscalls come from a native bridge's guest: Android's view */
    bool m_alloc = m && apklayer_guest_path_overrides(&m);
    MAP(m2, path2 && path2[0] == '/' ? path2 : NULL);
    if (m) a[link ? 2 : first ? 0 : 1] = (long)m;
    if (m2) a[3] = (long)m2;
    long r = nr == SYS_readlinkat && m ? apklayer_virtual_readlink(m, (char *)a[2], (size_t)a[3]) : -2;
    if (r == -2 && nr == SYS_readlinkat && a[1]) r = link_text((int)a[0], (const char *)a[1], (char *)a[2], (size_t)a[3]);
    else if (r == -2) r = ((long (*)(long, ...))REAL(syscall))(nr, a[0], a[1], a[2], a[3], a[4], a[5]);
    DONE(m);
    DONE(m2);
    if (nr == SYS_openat
#ifdef SYS_open
        || nr == SYS_open
#endif
    ) { apklayer_seq_new_fd(r); return apklayer_proc_fd((int)r); }
    if (nr == SYS_prctl) { long v; if (r >= 0 && apklayer_proc_prctl_view((int)a[0], &v)) return v; }
    /* the raw getcwd syscall (bionic's getcwd in translated code ends here, not in glibc's): the directory under its Android name when it fits the caller's buffer.
     * The kernel's answer is the length including the NUL */
    if (nr == SYS_getcwd && r > 0 && a[0]) {
        long len = r - 1, spelled = apklayer_android_spelling_own_data((char *)a[0], len, (long)a[1] - 1);
        if (spelled != len) { ((char *)a[0])[spelled] = 0; return spelled + 1; }
    }
    return nr == SYS_readlinkat ? proc_link(path, (char *)a[2], r, (size_t)a[3]) : r;
}

/* What an Android app's prctl answers about its own security state (proc_task.c: not dumpable, no_new_privs, a seccomp filter); the real process keeps its
 * attributes. The JVM's own prctl calls (thread names, PR_SET_VMA) are not queries of these. */
int prctl(int option, ...)
{
    va_list ap;
    va_start(ap, option);
    unsigned long a2 = va_arg(ap, unsigned long), a3 = va_arg(ap, unsigned long), a4 = va_arg(ap, unsigned long), a5 = va_arg(ap, unsigned long);
    va_end(ap);
    int r = (int)((long (*)(long, ...))REAL(syscall))(SYS_prctl, (long)option, a2, a3, a4, a5);
    long v;
    if (r >= 0 && apklayer_proc_prctl_view(option, &v)) return (int)v;
    return r;
}
