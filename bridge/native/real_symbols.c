/* The real functions of the preload library's wrappers, resolved once (real_symbols.h says why). */
#define _GNU_SOURCE
#include <dlfcn.h>
#include "real_symbols.h"

#define APKLAYER_REAL_DEFINE(name) void *apklayer_real_##name;
APKLAYER_REAL_SYMBOLS(APKLAYER_REAL_DEFINE)
char apklayer_real_missing;

void *apklayer_real_lookup(void **slot, const char *name)
{
    void *f = dlsym(RTLD_NEXT, name);  /* RTLD_NEXT: the next object after this library, as each wrapper's own lookup was */
    if (!f) f = &apklayer_real_missing;
    __atomic_store_n(slot, f, __ATOMIC_RELEASE);
    return f;
}

/* priority 101: before the library's other constructors (proc_view_init, the path layer's), which already call wrappers */
#define APKLAYER_REAL_RESOLVE(name) if (!apklayer_real_##name) apklayer_real_lookup(&apklayer_real_##name, #name);
__attribute__((constructor(101))) static void apklayer_real_resolve(void)
{
    APKLAYER_REAL_SYMBOLS(APKLAYER_REAL_RESOLVE)
}
