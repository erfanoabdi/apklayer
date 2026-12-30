/* The render filter's slow work off the main thread (sharpen.h): one worker thread for setups and teardowns, and an instance with frame generation made ahead,
 * at an app's launch, for the window that comes seconds later. */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include "sharpen_int.h"

#define KEEP_S 60  /* an instance no window took goes after so long */

/* The worker: jobs one after the other. It never ends: a thread's first use of GL and its end cost NVIDIA's driver 20 to 90 ms each, under the lock every other
 * thread's GL calls take */
struct job { void (*fn)(void *); void *arg; struct job *next; };
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
static struct job *first, **last = &first;
static int started, left;
static __thread int on_worker;

static void *worker(void *arg)
{
    (void)arg;
    on_worker = 1;
    pthread_mutex_lock(&mu);
    for (;;) {
        while (!first) pthread_cond_wait(&cv, &mu);
        struct job *j = first;
        if (!(first = j->next)) last = &first;
        pthread_mutex_unlock(&mu);
        j->fn(j->arg);
        free(j);
        pthread_mutex_lock(&mu);
        left--;
    }
    return NULL;
}

void sharpen_job(void (*fn)(void *), void *arg)
{
    struct job *j = malloc(sizeof *j);
    pthread_t t;
    pthread_mutex_lock(&mu);
    if (!started && pthread_create(&t, NULL, worker, NULL) == 0) { pthread_detach(t); started = 1; }
    if (!started || !j) { pthread_mutex_unlock(&mu); free(j); fn(arg); return; }
    *j = (struct job){ fn, arg, NULL };
    *last = j;
    last = &j->next;
    left++;
    pthread_cond_signal(&cv);
    pthread_mutex_unlock(&mu);
}

int sharpen_jobs(void)
{
    pthread_mutex_lock(&mu);
    int n = left;
    pthread_mutex_unlock(&mu);
    return n;
}

static void close_job(void *s) { sharpen_close(s); }
void sharpen_close_later(struct sharpen *s) { if (s) sharpen_job(close_job, s); }

/* A thread's first use of any GL context takes NVIDIA's driver 30 to 130 ms. The main thread's was the switch to the first filtered picture; now it is the moment
 * the first context exists, before the compiler runs, which would hold the main thread for longer: the worker lends it the context and waits */
static pthread_mutex_t tmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t tcv = PTHREAD_COND_INITIALIZER;
static struct sharpen *lent;         /* tmu */
static int main_used;                /* tmu */
static void (*wake)(void);

void sharpen_main_wake(void (*fn)(void)) { wake = fn; }

void sh_context_new(struct sharpen *s)
{
    if (!on_worker || !wake) return;
    pthread_mutex_lock(&tmu);
    if (!main_used) {
        struct timespec t;
        clock_gettime(CLOCK_REALTIME, &t);
        t.tv_sec += 1;
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        lent = s;
        wake();
        while (!main_used && pthread_cond_timedwait(&tcv, &tmu, &t) == 0) {}
        lent = NULL;
        eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx);
    }
    pthread_mutex_unlock(&tmu);
}

static void main_use(void)
{
    pthread_mutex_lock(&tmu);
    if (lent && !main_used) {
        eglBindAPI(EGL_OPENGL_ES_API);
        eglMakeCurrent(lent->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, lent->ctx);
        eglMakeCurrent(lent->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        main_used = 1;
        pthread_cond_signal(&tcv);
    }
    pthread_mutex_unlock(&tmu);
}

/* the instance made ahead */
static pthread_mutex_t amu = PTHREAD_MUTEX_INITIALIZER;
static struct sharpen *ahead;        /* amu */
static double ahead_until;           /* amu */
static int building;                 /* atomic: its job waits or runs */
struct plan { dev_t dev; int have_dev, neural, feather, n; uint64_t mods[64]; };

/* the render node of the compositor's GPU, where the apps' buffers come from; without one named, the only node there is */
static int node_open(const struct plan *p)
{
    char want[PATH_MAX] = "", at[PATH_MAX], path[300], found[300] = "";
    int nodes = 0;
    if (p->have_dev) {
        snprintf(path, sizeof path, "/sys/dev/char/%u:%u/device", major(p->dev), minor(p->dev));
        if (!realpath(path, want)) return -1;
    }
    DIR *d = opendir("/dev/dri");
    struct dirent *e;
    while (d && (e = readdir(d))) {
        struct stat st;
        if (strncmp(e->d_name, "renderD", 7)) continue;
        snprintf(path, sizeof path, "/dev/dri/%s", e->d_name);
        if (*want) {
            char sys[64];
            if (stat(path, &st) < 0) continue;
            snprintf(sys, sizeof sys, "/sys/dev/char/%u:%u/device", major(st.st_rdev), minor(st.st_rdev));
            if (!realpath(sys, at) || strcmp(at, want)) continue;
        }
        nodes++;
        snprintf(found, sizeof found, "%s", path);
    }
    if (d) closedir(d);
    return nodes == 1 ? open(found, O_RDWR | O_CLOEXEC) : -1;
}

static void build(void *arg)
{
    struct plan *p = arg;
    pthread_mutex_lock(&amu);
    int there = ahead != NULL;
    pthread_mutex_unlock(&amu);
    int node = there ? -1 : node_open(p);
    struct gbm_device *gbm = node >= 0 ? gbm_create_device(node) : NULL;
    struct gbm_bo *bo = gbm ? gbm_bo_create(gbm, 640, 360, GBM_FORMAT_XRGB8888, GBM_BO_USE_RENDERING) : NULL;
    struct sharpen *s = bo && gbm_bo_get_plane_count(bo) == 1 ? sharpen_open() : NULL;
    if (s) {
        int fd = gbm_bo_get_fd(bo), ok;
        uint32_t stride = gbm_bo_get_stride(bo), offset = gbm_bo_get_offset(bo, 0);
        uint64_t mod = gbm_bo_get_modifier(bo);
        sharpen_accept(s, p->mods, p->n);
        sharpen_set_feather(s, p->feather);
        ok = fd >= 0 && sharpen_prepare(s, GBM_FORMAT_XRGB8888, 640, 360, 1, &fd, &stride, &offset, mod) == 0;
        if (ok) {
            sharpen_set_neural(s, p->neural);
            framegen_prepare(s, GBM_FORMAT_XRGB8888, 640, 360, 1, &fd, &stride, &offset, mod, p->neural ? FRAMEGEN_SLOTS : FRAMEGEN_UP, 1280, 720, 0.87f);
        } else { sharpen_close(s); s = NULL; }
        if (fd >= 0) close(fd);
    }
    if (bo) gbm_bo_destroy(bo);
    if (gbm) gbm_device_destroy(gbm);
    if (node >= 0) close(node);
    pthread_mutex_lock(&amu);
    if (s) ahead = s;
    ahead_until = sh_now() + KEEP_S;
    pthread_mutex_unlock(&amu);
    __atomic_store_n(&building, 0, __ATOMIC_RELEASE);
    if (wake) wake();
    free(p);
}

void sharpen_ahead(const dev_t *gpu, const uint64_t *mods, int n, int neural, int feather)
{
    struct plan *p = __atomic_exchange_n(&building, 1, __ATOMIC_ACQ_REL) ? NULL : calloc(1, sizeof *p);
    if (!p) return;
    if (gpu) { p->dev = *gpu; p->have_dev = 1; }
    p->neural = neural;
    p->feather = feather;
    p->n = n < 0 ? 0 : n > 64 ? 64 : n;
    memcpy(p->mods, mods, (size_t)p->n * sizeof *mods);
    sharpen_job(build, p);
}

int sharpen_ahead_busy(void) { return __atomic_load_n(&building, __ATOMIC_ACQUIRE); }

struct sharpen *sharpen_ahead_take(void)
{
    pthread_mutex_lock(&amu);
    struct sharpen *s = ahead;
    ahead = NULL;
    pthread_mutex_unlock(&amu);
    return s;
}

int sharpen_ahead_tick(void)
{
    struct sharpen *old = NULL;
    int ms = -1;
    main_use();
    if (pthread_mutex_trylock(&amu) != 0) return 25;  /* the worker takes it, or puts it there */
    if (ahead) {
        double t = ahead_until - sh_now();
        if (t <= 0) { old = ahead; ahead = NULL; } else ms = (int)(t * 1000) + 1;
    }
    pthread_mutex_unlock(&amu);
    sharpen_close_later(old);
    return ms;
}
