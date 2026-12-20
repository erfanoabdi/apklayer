/* A wrapper's first call while another thread is inside dlopen (real_symbols.h). The library this test builds (WRAPPER_UNDER_DLOPEN_LIB) does what
 * liblttng-ust does when libcamera's GStreamer plugin loads it: its constructor starts a thread whose first act is a connect() through the preload,
 * and waits until that thread is done. When a wrapper looked glibc's function up on its first call (dlsym, the loader lock dlopen holds), the
 * thread waited for the dlopen and the dlopen for the thread: the codec2 service's GStreamer scan hung (CHANGELOG 2026-12-20). Fails by alarm. */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#ifdef WRAPPER_UNDER_DLOPEN_LIB
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t done_cond = PTHREAD_COND_INITIALIZER;
static int done;
static void *listener(void *unused)
{
    (void)unused;
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    strcpy(a.sun_path + 1, "apklayer-wrapper-under-dlopen-nobody");  /* abstract, nobody listens: connect fails at once */
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    connect(fd, (struct sockaddr *)&a, sizeof a);
    close(fd);
    pthread_mutex_lock(&lock); done = 1; pthread_cond_signal(&done_cond); pthread_mutex_unlock(&lock);
    return NULL;
}
__attribute__((constructor)) static void start(void)
{
    pthread_t t;
    if (pthread_create(&t, NULL, listener, NULL)) return;
    pthread_mutex_lock(&lock);
    while (!done) pthread_cond_wait(&done_cond, &lock);
    pthread_mutex_unlock(&lock);
    pthread_join(t, NULL);
}
#else
static void hung(int sig) { (void)sig; static const char m[] = "FAIL: dlopen hung (a wrapper's first call waited for the loader lock)\n"; write(2, m, sizeof m - 1); _exit(1); }
int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: %s <library>\n", argv[0]); return 2; }
    signal(SIGALRM, hung);
    alarm(10);
    if (!dlopen(argv[1], RTLD_NOW)) { fprintf(stderr, "FAIL: %s\n", dlerror()); return 1; }
    puts("ok: the constructor's thread connected while dlopen ran");
    return 0;
}
#endif
