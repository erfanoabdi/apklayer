/* The preload library's real functions (glibc's, past its own wrappers), looked up once in the library's first constructor (real_symbols.c), while
 * the process is still single-threaded. REAL(name) used to call dlsym(RTLD_NEXT) on a wrapper's first use, from whatever thread called it: dlsym
 * takes glibc's loader lock, so a thread making its first connect() while another thread was inside dlopen waited for that dlopen to end. When
 * the dlopen ran a constructor that waited for the first thread (liblttng-ust, which libcamera's GStreamer plugin loads: its listener thread
 * holds the ust mutex while it connects), neither ever went on: the codec2 service's GStreamer plugin scan hung, and every MediaCodecList
 * caller with it (CHANGELOG 2026-12-20). A wrapper not in this list does not compile: REAL(x) names apklayer_real_x. */
#pragma once

#define APKLAYER_REAL_SYMBOLS(X) \
    X(access) X(bind) X(chdir) X(chmod) X(chown) X(closedir) X(connect) X(creat) X(creat64) X(execve) X(execvpe) X(faccessat) X(fchmodat) \
    X(fchownat) X(fgetxattr) X(flistxattr) X(fopen) X(fopen64) X(fremovexattr) X(freopen) X(freopen64) X(fsetxattr) X(fstatat) X(fstatat64) \
    X(futimens) X(__fxstatat) X(__fxstatat64) X(get_current_dir_name) X(getcwd) X(getxattr) X(inotify_add_watch) X(lchown) X(lgetxattr) \
    X(link) X(linkat) X(listxattr) X(llistxattr) X(lremovexattr) X(lsetxattr) X(lstat) X(lstat64) X(lutimes) X(__lxstat) X(__lxstat64) \
    X(mkdir) X(mkdirat) X(mkdtemp) X(mkfifo) X(mkfifoat) X(mknodat) X(mkostemp) X(mkostemp64) X(mkostemps) X(mkostemps64) X(mkstemp) \
    X(mkstemp64) X(mkstemps) X(mkstemps64) X(open) X(open64) X(openat) X(openat64) X(opendir) X(posix_spawn) X(posix_spawnp) X(readdir) \
    X(readdir64) X(readlink) X(readlinkat) X(realpath) X(remove) X(removexattr) X(rename) X(renameat) X(renameat2) X(rmdir) X(scandir) \
    X(scandir64) X(setxattr) X(sigaction) X(stat) X(stat64) X(statfs) X(statfs64) X(statvfs) X(statvfs64) X(statx) X(symlink) X(symlinkat) \
    X(syscall) X(truncate) X(truncate64) X(unlink) X(unlinkat) X(utimensat) X(utimes) X(__xstat) X(__xstat64)

#define APKLAYER_REAL_HIDDEN __attribute__((visibility("hidden")))  /* the preload's own: never exported, never another library's */
#define APKLAYER_REAL_DECLARE(name) extern APKLAYER_REAL_HIDDEN void *apklayer_real_##name;
APKLAYER_REAL_SYMBOLS(APKLAYER_REAL_DECLARE)

extern APKLAYER_REAL_HIDDEN char apklayer_real_missing;  /* a function this glibc does not have (the compat __xstat family, fstatat64 on some): looked up, not there */
APKLAYER_REAL_HIDDEN void *apklayer_real_lookup(void **slot, const char *name);  /* before the constructor ran (another library's constructor calling a wrapper) */

static inline void *apklayer_real(void **slot, const char *name)
{
    void *f = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (!f) f = apklayer_real_lookup(slot, name);
    return f == (void *)&apklayer_real_missing ? (void *)0 : f;
}
#define REAL(name) apklayer_real(&apklayer_real_##name, #name)
