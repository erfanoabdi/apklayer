/* liblog's variadic functions: formatted in the guest, written by the host's (arm32 trial; the others are generated) */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
int __android_log_write(int, const char *, const char *);
int __android_log_buf_write(int, int, const char *, const char *);
int __android_log_vprint(int p, const char *t, const char *f, va_list a) { char b[4096]; vsnprintf(b, sizeof b, f, a); return __android_log_write(p, t, b); }
int __android_log_print(int p, const char *t, const char *f, ...) { va_list a; va_start(a, f); int r = __android_log_vprint(p, t, f, a); va_end(a); return r; }
int __android_log_buf_print(int i, int p, const char *t, const char *f, ...) { char b[4096]; va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); return __android_log_buf_write(i, p, t, b); }
void __android_log_assert(const char *cond, const char *t, const char *f, ...)
{
    char b[4096];
    if (f) { va_list a; va_start(a, f); vsnprintf(b, sizeof b, f, a); va_end(a); }
    else snprintf(b, sizeof b, "Assertion failed: %s", cond ? cond : "?");
    __android_log_write(7, t, b);
    abort();
}
