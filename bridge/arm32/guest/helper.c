/* The guest program: loaded by Android's arm32 linker, it hands the host the functions it needs and stays parked (arm32 trial, docs/ARM32.md). */
#include <dlfcn.h>
#include <pthread.h>
#include <stdlib.h>

/* svc numbers: guest.h kPark */
__attribute__((naked, target("arm"))) static void park(void *table) { __asm__("svc #0xfffffd\n bx lr"); }

static void *thread(void *arg) { park(NULL); return arg; }
static int spawn(void)  /* a guest thread for a host thread; its clone makes no host thread */
{
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_attr_setstacksize(&a, 1 << 20);
    return pthread_create(&t, &a, thread, NULL);
}

static void *table[] = {dlopen, dlsym, dlerror, malloc, free, spawn};
int main(void) { park(table); return 0; }
