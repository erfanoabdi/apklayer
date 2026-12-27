/* A GL implementation's current context in bionic's TLS_SLOT_OPENGL (fs:0x18) survives glibc's use of those bytes on x86_64 (a bundled ANGLE;
 * bionic_translation 0099): glibc's multiple_threads and gscope_flag are not written by the library, and glibc does not write the context. */
#include <assert.h>
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

static uint64_t glibc_word(void) { uint64_t v; __asm__ volatile("mov %%fs:0x18,%0" : "=r"(v)); return v; }

static void *check(void *library)
{
    void *(*sym)(void *, const char *) = dlsym(library, "bionic_dlsym");
    assert(sym);
    void *(*open_)(const char *, int) = dlsym(library, "bionic_dlopen");
    void *lib = open_("libgl-tls-slot-lib.so", RTLD_NOW);
    assert(lib);
    void (*set)(void *) = sym(lib, "slot_set");
    void (*clear)(void) = sym(lib, "slot_clear");
    void *(*get)(void) = sym(lib, "slot_get");
    void **(*address)(void) = sym(lib, "slot_address");
    void *(*other)(void **) = sym(lib, "other_get");
    assert(set && clear && get && address && other);

    void *context = (void *)0x7f2080d6a400;
    uint64_t before = glibc_word();
    set(context);
    assert(glibc_word() == before);
    /* glibc's lazy binding and dlopen set and clear gscope_flag */
    void *m = dlopen("libm.so.6", RTLD_LAZY);
    assert(m && dlsym(m, "cos"));
    assert(get() == context && *address() == context);
    clear();
    assert(!get() && glibc_word() == before);
    void *words[4] = {0, 0, 0, context};
    assert(other(words) == context);
    return library;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL);
    if (!library) fprintf(stderr, "%s\n", dlerror());
    assert(library);
    check(library);
    pthread_t t;
    void *r = NULL;
    assert(!pthread_create(&t, NULL, check, library) && !pthread_join(t, &r) && r == library);
    puts("PASS gl-tls-slot");
    return 0;
}
