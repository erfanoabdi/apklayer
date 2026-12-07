/* HWUI's CommonPool pattern (frameworks/base/libs/hwui/thread/CommonPool.cpp) through bionic_translation's condition variable: two workers
 * wait on a statically initialized (zeroed) condition, the producer notifies one only when both wait or more than one task is queued, and
 * waits for each burst to finish. A lost wakeup leaves a task queued with both workers asleep: the producer's wait for it times out.
 * Run with APKLAYER_COND_SIGNAL=1 (one waiter per signal) and without (patch 0015's broadcast). */
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
typedef struct { _Alignas(8) int32_t words[10]; } android_mutex;
typedef struct { _Alignas(8) int32_t words[12]; } android_cond;
static int (*lock_mutex)(android_mutex *), (*unlock_mutex)(android_mutex *);
static int (*signal_cond)(android_cond *), (*wait_cond)(android_cond *, android_mutex *);
static android_mutex lock;  /* zeroed: as std::mutex / std::condition_variable statics */
static android_cond cond;
enum { THREADS = 2, QUEUE = 64 };
static int queued, waiting;
static unsigned long done;
static pthread_mutex_t done_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t done_cond = PTHREAD_COND_INITIALIZER;

static void *worker(void *unused)
{
    (void)unused;
    lock_mutex(&lock);
    for (;;) {
        if (!queued) { waiting++; wait_cond(&cond, &lock); waiting--; }
        while (queued) {
            queued--;
            unlock_mutex(&lock);
            pthread_mutex_lock(&done_lock);
            done++;
            pthread_cond_signal(&done_cond);
            pthread_mutex_unlock(&done_lock);
            lock_mutex(&lock);
        }
    }
    return NULL;
}

static void enqueue(void)
{
    lock_mutex(&lock);
    queued++;
    if (waiting == THREADS || (waiting > 0 && queued > 1)) signal_cond(&cond);
    unlock_mutex(&lock);
}

int main(int argc, char **argv)
{
    assert(argc >= 2);  /* libc_bio [rounds] */
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    lock_mutex = dlsym(lib, "bionic_pthread_mutex_lock");
    unlock_mutex = dlsym(lib, "bionic_pthread_mutex_unlock");
    signal_cond = dlsym(lib, "bionic_pthread_cond_signal");
    wait_cond = dlsym(lib, "bionic_pthread_cond_wait");
    assert(lock_mutex && unlock_mutex && signal_cond && wait_cond);
    pthread_t t[THREADS];
    for (int i = 0; i < THREADS; i++) assert(pthread_create(&t[i], NULL, worker, NULL) == 0);
    unsigned long sent = 0, rounds = argc > 2 ? strtoul(argv[2], NULL, 10) : 100000;
    for (unsigned long r = 0; r < rounds; r++) {
        int burst = 1 + (int)(r % 3);
        for (int i = 0; i < burst; i++) enqueue();
        sent += burst;
        pthread_mutex_lock(&done_lock);
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 2;
        while (done < sent)
            if (pthread_cond_timedwait(&done_cond, &done_lock, &until)) {
                fprintf(stderr, "FAIL round %lu: %lu of %lu tasks done, a task left queued with %d of %d workers waiting\n", r, done, sent, waiting, THREADS);
                return 1;
            }
        pthread_mutex_unlock(&done_lock);
    }
    printf("PASS CommonPool pattern: %lu tasks in %lu bursts, no lost wakeup\n", sent, rounds);
    return 0;
}
