/* Entries 0094 wrapped: they must unwrap bionic's object like the lock/unlock ones, not hand it to glibc (which wrote into its words). */
#include <assert.h>
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

typedef struct { _Alignas(8) int32_t words[14]; } rwlock_t;
typedef struct { _Alignas(8) int32_t words[10]; } mutex_t;
typedef struct { long word; } attr_t;
static void *lib;
#define SYM(name) ((int (*)())dlsym(lib, "bionic_pthread_" name))

static struct timespec at(clockid_t clock, long ns)
{
    struct timespec ts;
    assert(clock_gettime(clock, &ts) == 0);
    ts.tv_nsec += ns;
    if (ts.tv_nsec >= 1000000000) { ts.tv_nsec -= 1000000000; ++ts.tv_sec; }
    return ts;
}
static rwlock_t rw;
static mutex_t mx;
static void *contended(void *unused)
{
    (void)unused;
    struct timespec ts = at(CLOCK_REALTIME, 20000000), mono = at(CLOCK_MONOTONIC, 20000000);
    assert(SYM("rwlock_trywrlock")(&rw) == EBUSY);
    assert(SYM("rwlock_timedwrlock")(&rw, &ts) == ETIMEDOUT);
    assert(SYM("rwlock_clockwrlock")(&rw, CLOCK_MONOTONIC, &mono) == ETIMEDOUT);
    assert(SYM("mutex_lock_timeout_np")(&mx, 20) == ETIMEDOUT);
    mono = at(CLOCK_MONOTONIC, 20000000);
    assert(SYM("mutex_timedlock_monotonic_np")(&mx, &mono) == ETIMEDOUT);
    assert(SYM("mutex_clocklock")(&mx, CLOCK_REALTIME, &ts) == ETIMEDOUT);
    return NULL;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    /* statics start zeroed: the wrapper's default initializers make them */
    struct timespec ts = at(CLOCK_REALTIME, 20000000);
    assert(SYM("rwlock_tryrdlock")(&rw) == 0);
    pthread_t other;
    assert(pthread_create(&other, NULL, contended, NULL) == 0);
    assert(SYM("mutex_clocklock")(&mx, CLOCK_REALTIME, &ts) == 0);
    assert(pthread_join(other, NULL) == 0);
    assert(SYM("mutex_unlock")(&mx) == 0);
    assert(SYM("rwlock_unlock")(&rw) == 0);
    assert(SYM("rwlock_trywrlock")(&rw) == 0 && SYM("rwlock_unlock")(&rw) == 0);
    ts = at(CLOCK_REALTIME, 20000000);
    assert(SYM("rwlock_timedrdlock")(&rw, &ts) == 0 && SYM("rwlock_unlock")(&rw) == 0);
    ts = at(CLOCK_MONOTONIC, 20000000);
    assert(SYM("rwlock_clockrdlock")(&rw, CLOCK_MONOTONIC, &ts) == 0 && SYM("rwlock_unlock")(&rw) == 0);
    assert(SYM("mutex_lock_timeout_np")(&mx, 20) == 0 && SYM("mutex_unlock")(&mx) == 0);
    assert(SYM("mutex_timedlock_monotonic_np")(&mx, &ts) == 0 && SYM("mutex_unlock")(&mx) == 0);
    attr_t ma = {0}, ca = {0};
    int v = -1;
    clockid_t clock = -1;
    assert(SYM("mutexattr_init")(&ma) == 0);
    assert(SYM("mutexattr_setpshared")(&ma, PTHREAD_PROCESS_SHARED) == 0 && SYM("mutexattr_getpshared")(&ma, &v) == 0 && v == PTHREAD_PROCESS_SHARED);
    assert(SYM("mutexattr_settype")(&ma, PTHREAD_MUTEX_RECURSIVE) == 0 && SYM("mutexattr_gettype")(&ma, &v) == 0 && v == PTHREAD_MUTEX_RECURSIVE);
    assert(SYM("mutexattr_destroy")(&ma) == 0);
    assert(SYM("condattr_init")(&ca) == 0);
    assert(SYM("condattr_setclock")(&ca, CLOCK_MONOTONIC) == 0 && SYM("condattr_getclock")(&ca, &clock) == 0 && clock == CLOCK_MONOTONIC);
    assert(SYM("condattr_setpshared")(&ca, PTHREAD_PROCESS_SHARED) == 0 && SYM("condattr_getpshared")(&ca, &v) == 0 && v == PTHREAD_PROCESS_SHARED);
    assert(SYM("condattr_destroy")(&ca) == 0);
    puts("PASS translated pthread entries: rwlock try/timed/clock, mutex clocklock/monotonic/timeout, attr pshared/gettype/getclock");
    dlclose(lib);
    return 0;
}
