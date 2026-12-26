/* dlopen(RTLD_NOLOAD) of an app's library (bionic_translation 0103): NULL and not loaded while it is not, its handle once it is. */
#include <assert.h>
#include <dlfcn.h>
#include <libgen.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    assert(argc == 3);
    void *library = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL);
    if (!library) fprintf(stderr, "%s\n", dlerror());
    assert(library);
    void *(*open_)(const char *, int) = dlsym(library, "bionic_dlopen");
    const char *(*error)(void) = dlsym(library, "bionic_dlerror");
    void (*app_path)(const char *, char *) = dlsym(library, "dl_parse_app_library_path");
    assert(open_ && error && app_path);
    char dir[4096];
    snprintf(dir, sizeof dir, "%s", argv[2]);
    app_path(dirname(dir), ":");
    assert(!open_(argv[2], RTLD_NOW | RTLD_NOLOAD) && error());
    assert(!open_(argv[2], RTLD_NOLOAD));
    void *handle = open_(argv[2], RTLD_NOW);
    if (!handle) fprintf(stderr, "%s\n", error());
    assert(handle);
    assert(open_(argv[2], RTLD_NOLOAD) == handle);
    puts("PASS dlopen-noload");
    return 0;
}
