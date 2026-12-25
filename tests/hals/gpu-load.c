/* A load on the GPU of its own process, for tests/vm/framegen-load.py: it keeps the GPU busy to a share of the time, offscreen (no window).
 *   gpu-load rate                                        prints "rate <iterations a millisecond>": to be run on an idle GPU
 *   gpu-load <rate> <share %> <draw ms> <seconds> [low]   passes of <draw ms> each. Under 100 %: a burst of the share of every 16.7 ms, as a game at 60 fps;
 *                                                        100 %: always two such frames queued. low: at the priority an app's own context has
 *   gpu-load probe <seconds> [low|high]                 the wait behind such a load: a tiny pass every 8 ms, "probe <priority> <median> <p95> <worst>" (ms, submit to done)
 *   gpu-load scene <ms>...                              the work of a game's frame (gpu-scene.h) of so many ms: "scene <ms> <k> <measured ms>" each and its passes' times; on an idle GPU
 *   gpu-load scene-vk <ms>...                           the same for the Vulkan one (gpu-scene-vk.h), without the passes' times
 * FG_FLUSH=n: every n passes are a submission of their own (gpu-burn.h).
 * At most 45 s. Output: "priority <what the driver gave>", at the end "load <ms of work a second it got done> <a frame's time from submit to done: mean, worst, ms>" */
#include "gpu-burn.h"
#include "gpu-scene.h"
#ifdef HAVE_SCENE_VK
#include "gpu-scene-vk.h"
#endif

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define FRAME 0.0166667
static volatile sig_atomic_t stop;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static int cmp(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }
static void on_term(int s) { (void)s; stop = 1; }

int main(int argc, char **argv)
{
    int rate_only = argc == 2 && !strcmp(argv[1], "rate"), probe = argc > 2 && !strcmp(argv[1], "probe"), fit = argc > 2 && !strcmp(argv[1], "scene");
    if (!rate_only && !probe && !fit && argc < 5) { fprintf(stderr, "usage: gpu-load rate | gpu-load probe <seconds> [low|high] | gpu-load <rate> <share %%> <draw ms> <seconds> [low]\n"); return 2; }
    const char *prio = probe && argc > 3 ? argv[3] : !probe && !fit && argc > 5 ? argv[5] : "";
#ifdef HAVE_SCENE_VK
    if (argc > 2 && !strcmp(argv[1], "scene-vk")) {
        static struct vkscene v;
        alarm(50);
        if (vks_init(&v)) return 2;
        for (int i = 2; i < argc; i++) { double k = scene_fit(vks_time, &v, atof(argv[i])); printf("scene %s %.2f %.1f\n", argv[i], k, vks_time(&v, k)); }
        return 0;
    }
#endif
    alarm(50);  /* whatever happens, no load is left behind */
    signal(SIGTERM, on_term);
    EGLDeviceEXT dev[8];
    EGLint n = 0, got = 0;
    PFNEGLQUERYDEVICESEXTPROC devices = (PFNEGLQUERYDEVICESEXTPROC)eglGetProcAddress("eglQueryDevicesEXT");
    PFNEGLGETPLATFORMDISPLAYEXTPROC getpd = (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
    if (!devices || !getpd || !devices(8, dev, &n) || n < 1) { printf("error no EGL device\n"); return 2; }
    EGLDisplay dpy = getpd(EGL_PLATFORM_DEVICE_EXT, dev[0], NULL);
    EGLConfig config;
    if (!eglInitialize(dpy, NULL, NULL) || !eglBindAPI(EGL_OPENGL_ES_API)
        || !eglChooseConfig(dpy, (EGLint[]){ EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, 0, EGL_NONE }, &config, 1, &n) || n < 1) { printf("error EGL\n"); return 2; }
    EGLContext ctx = burn_context(dpy, config, !strcmp(prio, "low") ? EGL_CONTEXT_PRIORITY_LOW_IMG : !strcmp(prio, "high") ? EGL_CONTEXT_PRIORITY_HIGH_IMG : 0, &got);
    struct burn b;
    if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx) || burn_init(&b)) { printf("error GL\n"); return 2; }
    if (rate_only) {  /* half a second of short passes first: the clock is up then */
        double t = 0, t0 = now(), best = 0;
        int it = 200;
        while (now() - t0 < 0.5) { double a = now(); burn_draw(&b, it, 1); glFinish(); t = now() - a; if (t < 0.004) it = it * 5 / 4 + 1; }
        for (int i = 0; i < 20; i++) { double a = now(); burn_draw(&b, it, 4); glFinish(); t = now() - a; if (!best || t < best) best = t; }
        printf("rate %.1f\n", 4.0 * it / (best * 1000));
        return 0;
    }
    if (fit) {
        struct scene sc;
        if (scene_init(&sc)) { printf("error scene\n"); return 2; }
        for (int i = 2; i < argc; i++) {
            double k = scene_fit(scene_time, &sc, atof(argv[i])), pass[SC_PASSES];
            printf("scene %s %.2f %.1f:", argv[i], k, scene_time(&sc, k));
            scene_draw(&sc, k, 0, pass);
            for (int j = 0; j < SC_PASSES; j++) printf(" %s %.2f", scene_pass_name[j], pass[j]);
            printf("\n");
        }
        return glGetError() == GL_NO_ERROR ? 0 : 2;
    }
    if (probe) {
        static double v[8192];
        int c = 0;
        for (double t0 = now(), secs = atof(argv[2]); !stop && c < 8192 && now() - t0 < (secs < 45 ? secs : 45); c++) {
            double a = now();
            burn_draw(&b, 10, 1);
            glFinish();
            v[c] = (now() - a) * 1000;
            nanosleep(&(struct timespec){ 0, 8000000 }, NULL);
        }
        qsort(v, (size_t)c, sizeof *v, cmp);
        if (c) printf("probe 0x%x %.2f %.2f %.2f\n", got, v[c / 2], v[c * 95 / 100], v[c - 1]);
        return 0;
    }
    const double rate = atof(argv[1]), share = atof(argv[2]) / 100, ms = atof(argv[3]), secs = atof(argv[4]) > 45 ? 45 : atof(argv[4]);
    if (rate <= 0 || share <= 0 || ms <= 0) return 2;
    /* whole passes a frame; one longer than its share: a frame is as much longer */
    int draws = (int)(share * FRAME * 1000 / ms + 0.5);
    if (draws < 1) draws = 1;
    const double period = draws * ms / 1000 / (share > 1 ? 1 : share);
    printf("priority 0x%x\n", got);
    fflush(stdout);
    GLsync sync[2] = { 0, 0 };
    double at[2] = { 0, 0 }, start = now(), due = start, sum = 0, worst = 0;
    long f = 0, done = 0;
    while (!stop && now() - start < secs) {
        int k = (int)(f % 2);
        if (sync[k]) {
            glClientWaitSync(sync[k], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000);
            glDeleteSync(sync[k]);
            double d = now() - at[k];  /* under 100 % seen late: an upper bound */
            sum += d; if (d > worst) worst = d;
            done++;
        }
        at[k] = now();
        burn_pieces(&b, (int)(ms * rate + 0.5), draws);
        sync[k] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        glFlush();
        f++;
        if (share < 1) {
            due += period;
            double t1 = now();
            if (due > t1) { struct timespec t = { (time_t)due, (long)((due - (double)(time_t)due) * 1e9) }; clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL); }
            else due = t1;
        }
    }
    printf("load %.0f %.1f %.1f\n", (double)done * draws * ms / (now() - start), done ? sum / (double)done * 1000 : 0, worst * 1000);
    glFinish();
    return 0;
}
