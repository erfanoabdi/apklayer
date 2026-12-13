/* The app's views of its own process beyond maps and ids (bridge/native/proc_task.c): task comm names (JVM and apklayer threads under ART's names, the same in
 * comm, stat and status), the cgroup line, the security state (status and prctl), fd links of host runtime jars, and the cmdline of a named process (zygote64's
 * 99-byte argument area, not the JVM's long one: Bilibili's libmsaoaidsec.so fscanf("%s")s it into 2000 bytes, issue #10).
 * Run with APKLAYER_OWN_DATA ("app"): the views; with APKLAYER_PROC_VIEW=host ("host") and without it ("service"): the kernel's values. */
#define _GNU_SOURCE
#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

static void *named(void *name)
{
    prctl(PR_SET_NAME, (const char *)name, 0, 0, 0);
    sleep(3);
    return NULL;
}

static char *slurp(const char *path)
{
    static char text[16384];
    FILE *f = fopen(path, "r");
    assert(f);
    size_t n = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    text[n] = 0;
    return text;
}

static void line_of(const char *text, const char *key, char *out, size_t size)
{
    const char *at = strstr(text, key);
    assert(at);
    at += strlen(key);
    while (*at == ' ' || *at == '\t') at++;
    snprintf(out, size, "%.*s", (int)strcspn(at, "\n"), at);
}

/* the comm of thread `tid` as comm, stat (field 2) and status (Name) show it: all three agree */
static void comm_of(long tid, char *out, size_t size)
{
    char path[96], a[64], b[64], c[64], *text;
    snprintf(path, sizeof path, "/proc/self/task/%ld/comm", tid);
    text = slurp(path);
    snprintf(a, sizeof a, "%.*s", (int)strcspn(text, "\n"), text);
    snprintf(path, sizeof path, "/proc/self/task/%ld/stat", tid);
    text = slurp(path);
    char *open_paren = strchr(text, '('), *close_paren = strrchr(text, ')');
    assert(open_paren && close_paren > open_paren);
    snprintf(b, sizeof b, "%.*s", (int)(close_paren - open_paren - 1), open_paren + 1);
    snprintf(path, sizeof path, "/proc/self/task/%ld/status", tid);
    line_of(slurp(path), "Name:", c, sizeof c);
    assert(!strcmp(a, b) && !strcmp(a, c));
    snprintf(out, size, "%s", a);
}

struct probe { const char *thread, *app_name; pthread_t id; long tid; };

int main(int argc, char **argv)
{
    int app = getenv("APKLAYER_OWN_DATA") && !getenv("APKLAYER_PROC_VIEW");
    if (argc == 1) {  /* again with a 3000-byte argument area, the size of the JVM's */
        static char pad[3000];
        memset(pad, 'x', sizeof pad - 1);
        execl("/proc/self/exe", argv[0], pad, (char *)NULL);
        assert(!"exec");
    }
    size_t area = argv[argc - 1] + strlen(argv[argc - 1]) + 1 - argv[0];
    memset(argv[0], 0, area);
    strcpy(argv[0], "hello.maps");  /* proc_title.c's rename */
    char *cmdline = slurp("/proc/self/cmdline");
    FILE *cf = fopen("/proc/self/cmdline", "r");
    size_t cmdline_size = fread(cmdline, 1, 16383, cf);
    fclose(cf);
    printf("cmdline %s: %zu bytes (area %zu)\n", cmdline, cmdline_size, area);
    assert(!strcmp(cmdline, "hello.maps") && cmdline_size == (app ? 99 : area));
    struct probe probes[] = {{"VM Thread", "HeapTaskDaemon"}, {"C2 CompilerThre", "Jit thread pool"}, {"apklayer-vsync", NULL}, {"Signal Dispatch", "Signal Catcher"},
                             {"MyGameThread", "MyGameThread"}};
    for (size_t i = 0; i < sizeof probes / sizeof *probes; i++) pthread_create(&probes[i].id, NULL, named, (void *)probes[i].thread);
    usleep(300000);
    /* no thread-stack or allocator names: they needed a pthread_create trampoline in the preload (vma_names.c, removed 2026-11-16), and the extra thread
     * start frame made Punishing: Gray Raven's anti-cheat abort the game 20-30 s after launch (native arm64 on AWS too) */
    int stacks = 0, primary = 0, secondary = 0;
    FILE *maps = fopen("/proc/self/maps", "r");
    assert(maps);
    char line[4096];
    while (fgets(line, sizeof line, maps)) {
        stacks |= strstr(line, "[anon:stack_and_tls:") != NULL;
        primary |= strstr(line, "[anon:scudo:primary]") != NULL;
        secondary |= strstr(line, "[anon:scudo:secondary]") != NULL;
    }
    fclose(maps);
    int named_vmas = 0;
    assert(stacks == named_vmas && primary == named_vmas && secondary == named_vmas);
    char names[sizeof probes / sizeof *probes][64];
    int seen = 0;
    /* every task of the process by its listing: the thread named x is found by its (projected or real) comm */
    DIR *task = opendir("/proc/self/task");
    assert(task);
    long tids[64]; int n = 0;
    for (struct dirent *e; (e = readdir(task)) && n < 64;) if (e->d_name[0] != '.') tids[n++] = atol(e->d_name);
    closedir(task);
    for (int i = 0; i < n; i++) {
        char comm[64];
        comm_of(tids[i], comm, sizeof comm);
        for (size_t j = 0; j < sizeof probes / sizeof *probes; j++) {
            char real[64];
            snprintf(real, sizeof real, "%.15s", probes[j].thread);
            if (!app && !strcmp(comm, real)) { snprintf(names[j], sizeof names[j], "%s", comm); seen++; }
            if (app && probes[j].app_name && !strcmp(comm, probes[j].app_name)) { snprintf(names[j], sizeof names[j], "%s", comm); seen++; }
            if (app && !probes[j].app_name && !strncmp(comm, "binder:", 7)) { snprintf(names[j], sizeof names[j], "%s", comm); seen++; }
        }
        if (app) { assert(strncmp(comm, "VM Thread", 9) && strncmp(comm, "C2 Compiler", 11) && strncmp(comm, "apklayer-", 9) && strcmp(comm, "Signal Dispatch")); }
    }
    printf("threads seen under the expected names: %d of %zu\n", seen, sizeof probes / sizeof *probes);
    assert(seen >= (int)(sizeof probes / sizeof *probes));

    /* security state and process lines */
    char value[128];
    char *status = slurp("/proc/self/status");
    line_of(status, "NoNewPrivs:", value, sizeof value);
    long nnp = prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0), dump = prctl(PR_GET_DUMPABLE), sec = prctl(PR_GET_SECCOMP);
    printf("status NoNewPrivs=%s prctl no_new_privs=%ld dumpable=%ld seccomp=%ld\n", value, nnp, dump, sec);
    if (app) {
        assert(!strcmp(value, "1") && nnp == 1 && dump == 0 && sec == 2);
        line_of(slurp("/proc/self/status"), "Seccomp:", value, sizeof value);
        assert(!strcmp(value, "2"));
        line_of(slurp("/proc/self/status"), "CapBnd:", value, sizeof value);
        assert(!strcmp(value, "0000000000000000"));
        char expected[96];
        snprintf(expected, sizeof expected, "0::/uid_%d/pid_%d\n", (int)getuid() /* the test's uid mapping is the app uid only through the real one */, getpid());
        char *cgroup = slurp("/proc/self/cgroup");
        printf("cgroup: %s", cgroup);
        assert(!strncmp(cgroup, "0::/uid_", 8) && strstr(cgroup, "/pid_") && !strstr(cgroup, "systemd") && !strstr(cgroup, "user.slice"));
        (void)expected;
    } else {
        assert(nnp == (strcmp(value, "0") ? 1 : 0));
        assert(!strstr(slurp("/proc/self/cgroup"), "/uid_10001/"));
    }

    /* an fd of the runtime's jar is an Android jar to the app, and any other file keeps its path */
    char dir[] = "/tmp/apklayer-proc-views-XXXXXX", jar[96], plain[96], link[PATH_MAX], target[PATH_MAX];
    assert(mkdtemp(dir));
    snprintf(jar, sizeof jar, "%s/Robolectric_all.jar", dir);
    snprintf(plain, sizeof plain, "%s/plain.txt", dir);
    int a = open(jar, O_CREAT | O_RDWR, 0600), b = open(plain, O_CREAT | O_RDWR, 0600);
    assert(a >= 0 && b >= 0);
    snprintf(link, sizeof link, "/proc/self/fd/%d", a);
    ssize_t k = readlink(link, target, sizeof target - 1);
    assert(k > 0);
    target[k] = 0;
    printf("fd %d -> %s\n", a, target);
    assert(app ? !strcmp(target, "/apex/com.android.art/javalib/core-libart.jar") : !strcmp(target, jar));
    snprintf(link, sizeof link, "/proc/self/fd/%d", b);
    k = readlink(link, target, sizeof target - 1);
    target[k > 0 ? k : 0] = 0;
    assert(!strcmp(target, plain));
    close(a); close(b); unlink(jar); unlink(plain); rmdir(dir);
    puts("proc-views ok");
    _exit(0);
}
