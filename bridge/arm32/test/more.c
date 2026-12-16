/* JNI beyond hello-arm32: argument passing, strings, arrays, the V and A call forms, fields, exceptions, locks, C++-style atomics. */
#include <arpa/inet.h>
#include <jni.h>
#include <netdb.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define J(r, n) JNIEXPORT r JNICALL Java_hello_arm32_More_##n
J(jdouble, mix)(JNIEnv *e, jclass c, jint a, jlong b, jfloat f, jdouble d, jbyte y, jshort s, jchar h, jboolean z, jlong l, jfloat g, jdouble k, jdouble m, jdouble n, jdouble o, jdouble p, jdouble q, jdouble r)
{ (void)e; (void)c; return a + (double)b + f * 2 + d * 3 + y * 5 + s * 7 + h * 11 + z * 13 + (double)l * 17 + g * 19 + k * 23 + m * 29 + n * 31 + o * 37 + p * 41 + q * 43 + r * 47; }
J(jfloat, half)(JNIEnv *e, jclass c, jfloat f) { (void)e; (void)c; return f / 2; }
J(jlong, flip)(JNIEnv *e, jclass c, jlong v) { (void)e; (void)c; return ~v; }
J(jbyte, b)(JNIEnv *e, jclass c, jbyte v) { (void)e; (void)c; return (jbyte)(v - 1); }
J(jstring, text)(JNIEnv *e, jclass c, jstring s)
{
    (void)c;
    const char *u = (*e)->GetStringUTFChars(e, s, NULL);
    char out[200];
    snprintf(out, sizeof out, "<%s|%d|%.3f|%lld>", u, (int)(*e)->GetStringLength(e, s), 1.5, 1234567890123ll);
    (*e)->ReleaseStringUTFChars(e, s, u);
    return (*e)->NewStringUTF(e, out);
}
J(jlong, sum)(JNIEnv *e, jclass c, jintArray a, jdoubleArray d)
{
    (void)c;
    jint n = (*e)->GetArrayLength(e, a), *p = (*e)->GetIntArrayElements(e, a, NULL);
    jlong r = 0;
    for (jint i = 0; i < n; i++) { r += p[i]; p[i] = -p[i]; }
    (*e)->ReleaseIntArrayElements(e, a, p, 0);
    jdouble two[2];
    (*e)->GetDoubleArrayRegion(e, d, 1, 2, two);
    two[0] += 1; two[1] += 2;
    (*e)->SetDoubleArrayRegion(e, d, 1, 2, two);
    return r;
}
static jlong viaV(JNIEnv *e, jobject o, jmethodID m, ...) { va_list v; va_start(v, m); jlong r = (*e)->CallLongMethodV(e, o, m, v); va_end(v); return r; }
J(jstring, calls)(JNIEnv *e, jclass c, jobject o)
{
    jmethodID m = (*e)->GetMethodID(e, c, "all", "(IJFDZLjava/lang/String;D)J"), k = (*e)->GetMethodID(e, c, "<init>", "(I)V");
    jstring s = (*e)->NewStringUTF(e, "four");
    jlong a = (*e)->CallLongMethod(e, o, m, 1, 20000000000ll, 2.5f, 3.5, JNI_TRUE, s, 8.0), b = viaV(e, o, m, 1, 20000000000ll, 2.5f, 3.5, JNI_TRUE, s, 8.0);
    jvalue v[7] = {{.i = 1}, {.j = 20000000000ll}, {.f = 2.5f}, {.d = 3.5}, {.z = 1}, {.l = s}, {.d = 8.0}};
    jlong d = (*e)->CallLongMethodA(e, o, m, v);
    jobject n = (*e)->NewObject(e, c, k, 77);
    jfieldID f = (*e)->GetFieldID(e, c, "value", "I"), g = (*e)->GetFieldID(e, c, "wide", "D");
    (*e)->SetDoubleField(e, n, g, 6.25);
    char out[200];
    snprintf(out, sizeof out, "%lld %lld %lld %d %.2f", (long long)a, (long long)b, (long long)d, (int)(*e)->GetIntField(e, n, f), (*e)->GetDoubleField(e, n, g));
    return (*e)->NewStringUTF(e, out);
}
J(jint, caught)(JNIEnv *e, jclass c)
{
    jmethodID m = (*e)->GetStaticMethodID(e, c, "throwing", "()V");
    (*e)->CallStaticVoidMethod(e, c, m);
    if (!(*e)->ExceptionCheck(e)) return 0;
    (*e)->ExceptionClear(e);
    return (*e)->ThrowNew(e, (*e)->FindClass(e, "java/lang/IllegalStateException"), "from arm32") == 0;
}
J(jint, direct)(JNIEnv *e, jclass c, jobject b)  /* a buffer Java allocated: read, then written */
{
    (void)c;
    int *p = (*e)->GetDirectBufferAddress(e, b);
    if (!p) return -1;
    int v = p[0]; p[1] = v + 1;
    return v;
}
J(jint, helpers)(JNIEnv *e, jclass c)  /* the kernel's helper page */
{
    (void)e; (void)c;
    volatile int v = 5; long long a = 1ll << 40, b = 7, w = a;
    int ok = *(int *)0xffff0ffc == 5 && ((int (*)(int, int, volatile int *))0xffff0fc0)(5, 6, &v) == 0 && v == 6 && ((int (*)(int, int, volatile int *))0xffff0fc0)(5, 9, &v) != 0 && v == 6;
    ok = ok && ((int (*)(long long *, long long *, long long *))0xffff0f60)(&a, &b, &w) == 0 && w == 7 && ((int (*)(long long *, long long *, long long *))0xffff0f60)(&a, &b, &w) != 0;
    ((void (*)(void))0xffff0fa0)();
    return ok && ((void *(*)(void))0xffff0fe0)() == __builtin_thread_pointer();
}
J(jint, oddCompare)(JNIEnv *e, jclass c, jint a, jint b)  /* CMP's high-register form with low registers, as OpenAL Soft's atomics have it */
{
    (void)e; (void)c;
    int r;
    __asm__("mov r0, %1\n mov r1, %2\n .inst.n 0x4508\n ite eq\n moveq %0, #1\n movne %0, #0" : "=l"(r) : "l"(a), "l"(b) : "r0", "r1", "cc");
    return r;
}
J(jstring, lookup)(JNIEnv *e, jclass c)  /* names, through the libc's resolver socket */
{
    (void)c;
    struct addrinfo h = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM, .ai_flags = AI_CANONNAME | AI_NUMERICSERV}, *r = NULL;
    char out[200], a[64] = "";
    int rc = getaddrinfo("localhost", "80", &h, &r), port = 0;
    if (!rc) { struct sockaddr_in *s = (struct sockaddr_in *)r->ai_addr; inet_ntop(AF_INET, &s->sin_addr, a, sizeof a); port = ntohs(s->sin_port); }
    struct hostent *n = gethostbyname("localhost");
    struct addrinfo *none = NULL;
    snprintf(out, sizeof out, "%d %s:%d %s %s %d", rc, a, port, rc ? "" : r->ai_canonname, n ? inet_ntoa(*(struct in_addr *)n->h_addr_list[0]) : "none", getaddrinfo("no.such.invalid", NULL, &h, &none) != 0);
    if (r) freeaddrinfo(r);
    return (*e)->NewStringUTF(e, out);
}
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static int plain; static atomic_int atom; static _Atomic long long atom64;
static void *adder(void *a) { for (int i = 0; i < 20000; i++) { pthread_mutex_lock(&mutex); plain++; pthread_mutex_unlock(&mutex); atom++; atom64 += 3; void *p = malloc((size_t)(i % 500) + 1); memset(p, i, (size_t)(i % 500) + 1); free(p); } return a; }
J(jlong, threads)(JNIEnv *e, jclass c)
{
    (void)e; (void)c;
    pthread_t t[8];
    for (int i = 0; i < 8; i++) if (pthread_create(&t[i], NULL, adder, NULL)) return -1;
    for (int i = 0; i < 8; i++) pthread_join(t[i], NULL);
    return plain + atom + atom64;
}
