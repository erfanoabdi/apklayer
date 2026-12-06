/* Micro-benchmark of the path layer (bridge/native/paths*.c, proc_view.c, seq_read.c): ns per open/stat/readdir/getdents and per plain syscall,
 * once raw and once under the preload as an app process. Run by tests/native/path-bench.sh (it makes the directories and sets the environment).
 * $BENCH_LIBJVM: a libjvm.so to load first, so that the maps view sees a JVM process as in an app (its JDK root found).
 * Usage: path-bench <host data dir of the app> <android spelling of it or "-"> [iterations]. Prints one line per operation: name ns/op. */
#define _GNU_SOURCE
#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
static const char *only;  /* $BENCH_ONLY: run only the operations whose name holds it */
#define BENCH(name, n, body) do { if (only && !strstr(name, only)) break; double t0_ = now(); for (long i_ = 0; i_ < (n); i_++) { body; } printf("%-28s %8.0f ns\n", name, (now() - t0_) / (n)); } while (0)

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: %s HOSTDIR ANDROIDDIR|- [N]\n", argv[0]); return 2; }
    const char *host = argv[1], *android = strcmp(argv[2], "-") ? argv[2] : argv[1];
    if (getenv("BENCH_LIBJVM") && !dlopen(getenv("BENCH_LIBJVM"), RTLD_NOW)) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    only = getenv("BENCH_ONLY");
    long n = argc > 3 ? atol(argv[3]) : 200000;
    char hfile[4096], afile[4096], hdir[4096], adir[4096];
    snprintf(hdir, sizeof hdir, "%s/files/dir", host);
    snprintf(adir, sizeof adir, "%s/files/dir", android);
    snprintf(hfile, sizeof hfile, "%s/files/f", host);
    snprintf(afile, sizeof afile, "%s/files/f", android);
    int fd = open(hfile, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0 || write(fd, "x", 1) != 1) { perror(hfile); return 1; }
    close(fd);
    mkdir(hdir, 0755);
    for (int i = 0; i < 100; i++) { char p[4200]; snprintf(p, sizeof p, "%s/entry-%03d", hdir, i); close(open(p, O_WRONLY | O_CREAT | O_CLOEXEC, 0644)); }
    struct stat st;
    char buf[8192];
    BENCH("open+close host path", n, close(open(hfile, O_RDONLY | O_CLOEXEC)));
    BENCH("open+close android path", n, close(open(afile, O_RDONLY | O_CLOEXEC)));
    BENCH("stat host path", n, stat(hfile, &st));
    BENCH("stat android path", n, stat(afile, &st));
    BENCH("stat missing /system file", n, stat("/system/etc/apklayer-bench-none", &st));
    BENCH("syscall openat android", n, close((int)syscall(SYS_openat, AT_FDCWD, afile, O_RDONLY | O_CLOEXEC)));
    BENCH("syscall newfstatat android", n, syscall(SYS_newfstatat, AT_FDCWD, afile, &st, 0));
    fd = open(hfile, O_RDONLY | O_CLOEXEC);
    BENCH("syscall pread (1 byte)", n, syscall(SYS_pread64, fd, buf, 1, 0));
    BENCH("pread (1 byte)", n, pread(fd, buf, 1, 0));
    close(fd);
    long m = n / 20 ? n / 20 : 1;
    BENCH("opendir+readdir 100+close", m, { DIR *d = opendir(adir); while (readdir(d)) ; closedir(d); });
    fd = open(hdir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    BENCH("syscall getdents64 100", m, { lseek(fd, 0, SEEK_SET); while (syscall(SYS_getdents64, fd, buf, sizeof buf) > 0) ; });
    close(fd);
    BENCH("open+read+close /proc/self/comm", m, { int f = open("/proc/self/comm", O_RDONLY | O_CLOEXEC); while (read(f, buf, sizeof buf) > 0) ; close(f); });
    BENCH("open+read+close /proc/self/stat", m, { int f = open("/proc/self/stat", O_RDONLY | O_CLOEXEC); while (read(f, buf, sizeof buf) > 0) ; close(f); });
    long k = m / 10 ? m / 10 : 1;
    BENCH("open+read+close /proc/self/maps", k, { int f = open("/proc/self/maps", O_RDONLY | O_CLOEXEC); while (read(f, buf, sizeof buf) > 0) ; close(f); });
    return 0;
}
