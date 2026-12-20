/* tests/native/bti-thunks.sh: the host of the BTI check. Built with -mbranch-protection=standard -z force-bti, it dlopens the libart build
 * (libart_jni.c + libart_symbols.c), hands over the tables as the runtime does (APKLAYER_ART_TABLES), and calls a JNI thunk and an ART stub
 * through function pointers (blr): without a landing pad (hint #34) at the entry a BTI-enforcing CPU raises SIGILL. */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

struct art_tables { void *vm; void **jni; void **invoke; unsigned long jni_entries; void *jni_copy, *invoke_copy; unsigned long arena; };
static void *jni[233], *invoke[8];

static long version(void *env) { (void)env; return 0x10006; }  /* the JVM's own GetVersion */

int main(int argc, char **argv)
{
    struct art_tables t = { .vm = 0, .jni = jni, .invoke = invoke, .jni_entries = 233 };
    char hex[32];
    (void)argc;
    jni[4] = (void *)version;  /* slot 4: GetVersion; the thunk must jump to it */
    snprintf(hex, sizeof hex, "%lx", (unsigned long)&t);
    setenv("APKLAYER_ART_TABLES", hex, 1);
    void *lib = dlopen(argv[1], RTLD_NOW);
    assert(lib);
    long (*thunk)(void *) = (long (*)(void *))jni[4];  /* now the library's thunk */
    assert((void *)thunk != (void *)version);
    assert(thunk(0) == 0x10006);  /* blr to the thunk, br to the slot */
    void *(*stub)(void) = dlsym(lib, "_ZN3art6Thread14CurrentFromGdbEv");
    assert(stub && stub() == 0);  /* blr to a libart_symbols.c stub */
    puts("bti-thunks ok");
    return 0;
}
