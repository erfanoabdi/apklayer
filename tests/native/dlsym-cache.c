/* bionic dlsym's result cache (bionic_translation 0087, misses since 0090): a cached miss must not outlive a host library that brings the
 * symbol into glibc's global scope (dlopen RTLD_GLOBAL), and a cached hit must not outlive its library's dlclose. */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>

/* bionic_translation's verbose log goes here (as the preload's android_platform.c answers it): quiet */
int __android_log_vprint(int prio, const char *tag, const char *fmt, va_list ap) { (void)prio; (void)tag; (void)fmt; (void)ap; return 0; }

int main(int argc, char **argv)
{
    assert(argc == 3);
    void *dl = dlopen(argv[1], RTLD_NOW);
    assert(dl);
    void *(*bionic_dlsym)(void *, const char *) = (void *(*)(void *, const char *))dlsym(dl, "bionic_dlsym");
    assert(bionic_dlsym);
    const char *name = "apklayer_dlsym_cache_probe";
    for (int i = 0; i < 3; i++) assert(!bionic_dlsym(RTLD_DEFAULT, name));  /* a miss, then cached */
    void *probe = dlopen(argv[2], RTLD_NOW | RTLD_GLOBAL);
    assert(probe);
    void *found = bionic_dlsym(RTLD_DEFAULT, name);
    assert(found && found == dlsym(probe, name));
    assert(bionic_dlsym(RTLD_DEFAULT, name) == found);  /* the cached hit */
    assert(dlclose(probe) == 0);
    Dl_info info;
    if (!dladdr(found, &info)) assert(!bionic_dlsym(RTLD_DEFAULT, name));  /* unloaded: no stale hit */
    puts("PASS bionic dlsym cache follows host dlopen/dlclose");
    return 0;
}
