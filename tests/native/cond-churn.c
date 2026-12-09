/* One-waiter signals through bionic_translation's condition variable with the object churn of HWUI's futures (CommonPool::async: a heap
 * shared state with its own std::mutex and std::condition_variable per task, zeroed, set up on first use, destroyed and freed once both
 * sides let go, so the wrapper's native pages are mapped and unmapped all the time and their addresses come back for other objects).
 * Clients post tasks to a CommonPool-style pool (two workers, HWUI's notify rule) and wait for each; a worker marks the state ready and
 * signals one waiter, half the time after unlocking (the client may then return, and the last reference destroys). A third of the states
 * have two waiting clients, signalled one by one. A watchdog fails the run when nothing completes for 5 s (a lost wakeup).
 * Usage: cond-churn-test <libc_bio> [tasks per client]; APKLAYER_COND_SIGNAL=1 for one-waiter signals. */
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
typedef struct { _Alignas(8) int32_t words[10]; } android_mutex;
typedef struct { _Alignas(8) int32_t words[12]; } android_cond;
static int (*lock_mutex)(android_mutex *), (*unlock_mutex)(android_mutex *), (*destroy_mutex)(android_mutex *);
static int (*signal_cond)(android_cond *), (*wait_cond)(android_cond *, android_mutex *), (*destroy_cond)(android_cond *);

struct state { android_mutex lock; android_cond cond; int ready, waiters; atomic_int refs; };
static void unref(struct state *s)
{
    if (atomic_fetch_sub(&s->refs, 1) != 1) return;
    destroy_cond(&s->cond);
    destroy_mutex(&s->lock);
    free(s);
}

enum { WORKERS = 2, CLIENTS = 4, QUEUE = 128 };
static android_mutex pool_lock;  /* zeroed statics, as CommonPool's members */
static android_cond pool_cond;
static struct state *queue[QUEUE];
static int head, tail, waiting;
static atomic_ulong completed;

static void run(struct state *s, unsigned long n)
{
    lock_mutex(&s->lock);
    s->ready += s->waiters;  /* one per waiting client, each woken by its own signal */
    int signals = s->waiters, after = n & 1;
    if (!after) for (int i = 0; i < signals; i++) signal_cond(&s->cond);
    unlock_mutex(&s->lock);
    if (after) for (int i = 0; i < signals; i++) signal_cond(&s->cond);
    unref(s);
}

static void *worker(void *unused)
{
    (void)unused;
    unsigned long n = 0;
    lock_mutex(&pool_lock);
    for (;;) {
        if (head == tail) { waiting++; wait_cond(&pool_cond, &pool_lock); waiting--; }
        while (head != tail) {
            struct state *s = queue[tail];
            tail = (tail + 1) % QUEUE;
            unlock_mutex(&pool_lock);
            run(s, n++);
            lock_mutex(&pool_lock);
        }
    }
    return NULL;
}

static void post(struct state *s)
{
    lock_mutex(&pool_lock);
    while ((head + 1) % QUEUE == tail) { unlock_mutex(&pool_lock); usleep(100); lock_mutex(&pool_lock); }
    queue[head] = s;
    head = (head + 1) % QUEUE;
    int size = (head - tail + QUEUE) % QUEUE;
    if (waiting == WORKERS || (waiting > 0 && size > 1)) signal_cond(&pool_cond);
    unlock_mutex(&pool_lock);
}

static void await(struct state *s)
{
    lock_mutex(&s->lock);
    while (!s->ready) wait_cond(&s->cond, &s->lock);
    s->ready--;
    unlock_mutex(&s->lock);
    unref(s);
    atomic_fetch_add(&completed, 1);
}

static unsigned long tasks;
static struct state *shared_slot[CLIENTS / 2];
static pthread_barrier_t pair[CLIENTS / 2];

static void *client(void *arg)
{
    int id = (int)(intptr_t)arg;
    for (unsigned long i = 0; i < tasks; i++) {
        if (i % 3 == 0) {  /* a state two clients wait on: the even one makes it, both wait, one signal each */
            if (!(id & 1)) {
                struct state *s = calloc(1, sizeof(*s));
                s->waiters = 2;
                atomic_store(&s->refs, 3);
                shared_slot[id / 2] = s;
            }
            pthread_barrier_wait(&pair[id / 2]);
            struct state *s = shared_slot[id / 2];
            pthread_barrier_wait(&pair[id / 2]);
            if (!(id & 1)) post(s);
            await(s);
        } else {
            struct state *s = calloc(1, sizeof(*s));
            s->waiters = 1;
            atomic_store(&s->refs, 2);
            post(s);
            await(s);
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    lock_mutex = dlsym(lib, "bionic_pthread_mutex_lock");
    unlock_mutex = dlsym(lib, "bionic_pthread_mutex_unlock");
    destroy_mutex = dlsym(lib, "bionic_pthread_mutex_destroy");
    signal_cond = dlsym(lib, "bionic_pthread_cond_signal");
    wait_cond = dlsym(lib, "bionic_pthread_cond_wait");
    destroy_cond = dlsym(lib, "bionic_pthread_cond_destroy");
    assert(lock_mutex && unlock_mutex && destroy_mutex && signal_cond && wait_cond && destroy_cond);
    tasks = argc > 2 ? strtoul(argv[2], NULL, 10) : 50000;
    for (int i = 0; i < CLIENTS / 2; i++) pthread_barrier_init(&pair[i], NULL, 2);
    pthread_t t;
    for (int i = 0; i < WORKERS; i++) { assert(pthread_create(&t, NULL, worker, NULL) == 0); pthread_detach(t); }
    pthread_t c[CLIENTS];
    for (int i = 0; i < CLIENTS; i++) assert(pthread_create(&c[i], NULL, client, (void *)(intptr_t)i) == 0);
    unsigned long want = CLIENTS * tasks, last = 0;
    int still = 0;
    while (atomic_load(&completed) < want) {
        struct timespec ms = { 0, 100000000 };
        nanosleep(&ms, NULL);
        unsigned long now = atomic_load(&completed);
        if (now != last) { last = now; still = 0; continue; }
        if (++still == 50) {
            fprintf(stderr, "FAIL: no wait completed for 5 s, %lu of %lu done, pool: %d queued, %d of %d workers waiting\n", now, want,
                    (head - tail + QUEUE) % QUEUE, waiting, WORKERS);
            return 1;
        }
    }
    for (int i = 0; i < CLIENTS; i++) pthread_join(c[i], NULL);
    printf("PASS %lu waits on churned states, no lost wakeup\n", want);
    return 0;
}
