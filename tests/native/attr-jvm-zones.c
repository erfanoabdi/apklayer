/* A thread with a stack size the app chose gets HotSpot's zones on top (bionic_translation 0093): the JVM keeps 24 pages of guard and
 * shadow zones inside a thread's stack, and YouTube's 48 KiB threads could not attach (AttachCurrentThread returned JNI_ERR). The app
 * reads back the size it set (at least the host's minimum). */
#define _GNU_SOURCE  /* pthread_getattr_np */
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
typedef struct { uint32_t flags; void *stack_base; size_t stack_size; size_t guard_size; int32_t sched_policy, sched_priority; char reserved[16]; } android_attr;
static void *stack_size_of_self(void *unused)
{
    (void)unused;
    pthread_attr_t attr;
    size_t size = 0;
    assert(pthread_getattr_np(pthread_self(), &attr) == 0);
    assert(pthread_attr_getstacksize(&attr, &size) == 0);
    pthread_attr_destroy(&attr);
    return (void *)size;
}
int main(int argc, char **argv)
{
    assert(argc == 2);
    void *lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { fprintf(stderr, "%s\n", dlerror()); return 1; }
    int (*attr_init)(android_attr *) = dlsym(lib, "bionic_pthread_attr_init");
    int (*attr_destroy)(android_attr *) = dlsym(lib, "bionic_pthread_attr_destroy");
    int (*attr_setstacksize)(android_attr *, size_t) = dlsym(lib, "bionic_pthread_attr_setstacksize");
    int (*attr_getstacksize)(const android_attr *, size_t *) = dlsym(lib, "bionic_pthread_attr_getstacksize");
    int (*create)(pthread_t *, const android_attr *, void *(*)(void *), void *) = dlsym(lib, "bionic_pthread_create");
    assert(attr_init && attr_destroy && attr_setstacksize && attr_getstacksize && create);
    const size_t asked = 48 * 1024, zones = 24 * (size_t)sysconf(_SC_PAGESIZE);
    android_attr attr;
    assert(attr_init(&attr) == 0 && attr_setstacksize(&attr, asked) == 0);
    pthread_t thread;
    void *size = NULL;
    assert(create(&thread, &attr, stack_size_of_self, NULL) == 0);
    assert(pthread_join(thread, &size) == 0);
    assert((size_t)size >= asked + zones);
    size_t read_back = 0, min = (size_t)sysconf(_SC_THREAD_STACK_MIN), expected = asked < min ? min : asked;  /* glibc raises a size below its minimum (128 KiB on aarch64) */
    int got = attr_getstacksize(&attr, &read_back);
    if (got != 0 || read_back != expected) fprintf(stderr, "getstacksize returned %d, size %zu, expected %zu\n", got, read_back, expected);
    assert(got == 0 && read_back == expected);
    assert(attr_destroy(&attr) == 0);
    printf("PASS a 48 KiB thread has %zu bytes of stack (the JVM's zones: %zu)\n", (size_t)size, zones);
    dlclose(lib);
    return 0;
}
