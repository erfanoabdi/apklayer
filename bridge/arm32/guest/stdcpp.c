/* bionic's libstdc++.so: operator new and delete (bionic/libc/bionic/new.cpp), for libraries linked to it */
#include <stdlib.h>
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
