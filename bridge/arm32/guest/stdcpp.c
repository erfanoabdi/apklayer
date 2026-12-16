/* bionic's libstdc++.so: operator new and delete (bionic/libc/bionic/new.cpp), the C++ ABI's pure-virtual and static-init guards and the ARM EHABI
   helpers that older NDK libraries import from it, for libraries linked to it */
#include <stdlib.h>
#include <pthread.h>
static void *get(size_t n) { void *p = malloc(n ? n : 1); if (!p) abort(); return p; }
void *_Znwj(size_t n) { return get(n); }
void *_Znaj(size_t n) { return get(n); }
void *_ZnwjRKSt9nothrow_t(size_t n, const void *t) { (void)t; return malloc(n ? n : 1); }
void *_ZnajRKSt9nothrow_t(size_t n, const void *t) { (void)t; return malloc(n ? n : 1); }
void _ZdlPv(void *p) { free(p); }
void _ZdaPv(void *p) { free(p); }
void _ZdlPvj(void *p, size_t n) { (void)n; free(p); }
void _ZdaPvj(void *p, size_t n) { (void)n; free(p); }
void _ZdlPvRKSt9nothrow_t(void *p, const void *t) { (void)t; free(p); }
void _ZdaPvRKSt9nothrow_t(void *p, const void *t) { (void)t; free(p); }
void __cxa_pure_virtual(void) { abort(); }
/* guards: one recursive lock held during the initializer (a static's initializer may start another); the guard's first byte is the done flag */
static pthread_mutex_t guard_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
int __cxa_guard_acquire(char *g) { pthread_mutex_lock(&guard_lock); if (*g) { pthread_mutex_unlock(&guard_lock); return 0; } return 1; }
void __cxa_guard_release(char *g) { *g = 1; pthread_mutex_unlock(&guard_lock); }
void __cxa_guard_abort(char *g) { (void)g; pthread_mutex_unlock(&guard_lock); }
/* C++ exceptions are not unwound by this stub libstdc++: a throw reaching these aborts */
void __cxa_begin_cleanup(void) { abort(); }
void __cxa_call_unexpected(void) { abort(); }
int __cxa_type_match(void) { abort(); }
