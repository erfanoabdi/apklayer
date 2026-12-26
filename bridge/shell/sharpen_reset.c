/* GPU resets (a hang, a driver fault, another program's): every GL object of the render filter is gone then and its draws do nothing, so its windows stood still or
 * went black. The context asks to be told (EGL_EXT_create_context_robustness; without that a driver may also end the whole process), each public call looks at the
 * reset status before it lets go of the context, and once it says so the instance only answers "nothing drawn": sharpen_win.c makes a new one. Apklayer patch.
 *   APKLAYER_GPU_RESET_TEST=<n>[,<times>][,silent] (a test knob): the n-th look finds the context's objects gone, and every n-th after it, so many times in all (1);
 *   silent: gone but not reported: only the plain context's number (below) can tell. Nothing happens to the GPU. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <GLES3/gl3.h>
#include "sharpen_int.h"

#define ROBUST "EGL_EXT_create_context_robustness"

/* an ES major.minor context that reports resets where the driver can, else a plain one. Not on NVIDIA: behind a full GPU such a context gets far fewer turns (RTX 5060 Ti,
 * 620.70.10, another program's 8 ms passes: 60 -> 14 pictures/s; behind a game that fills it 24 -> 10): sh_reset_mark there */
EGLContext sh_context(EGLDisplay dpy, int major, int minor)
{
    const EGLint at[] = { EGL_CONTEXT_MAJOR_VERSION, major, EGL_CONTEXT_MINOR_VERSION, minor, EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT, EGL_LOSE_CONTEXT_ON_RESET_EXT, EGL_NONE };
    const EGLint es2[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE }, es3[] = { EGL_CONTEXT_MAJOR_VERSION, major, EGL_CONTEXT_MINOR_VERSION, minor, EGL_NONE };
    const char *ext = eglQueryString(dpy, EGL_EXTENSIONS), *vendor = eglQueryString(dpy, EGL_VENDOR);
    EGLContext c = ext && strstr(ext, ROBUST) && !(vendor && strstr(vendor, "NVIDIA")) ? eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, at) : EGL_NO_CONTEXT;
    return c != EGL_NO_CONTEXT ? c : eglCreateContext(dpy, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT, major > 2 ? es3 : es2);
}

/* the new context is current: how it tells of a reset (gl: its extensions) */
void sh_reset_open(struct sharpen *s, const char *gl)
{
    s->reset_status = strstr(gl, "GL_KHR_robustness") ? (void *)eglGetProcAddress("glGetGraphicsResetStatusKHR")
                    : strstr(gl, "GL_EXT_robustness") ? (void *)eglGetProcAddress("glGetGraphicsResetStatusEXT") : NULL;
    GLint major = 0, told = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);  /* an ES 2 context: GL_INVALID_ENUM, 0 */
    if (s->reset_status) glGetIntegerv(GL_RESET_NOTIFICATION_STRATEGY_KHR, &told);
    sh_errors_clear();
    s->mark.on = major >= 3 && told != GL_LOSE_CONTEXT_ON_RESET_KHR;
}

/* A plain context is not told of a reset, so it asks for a sign of life: every MARK_S the GPU copies a new number between two small buffers, in the same submission as
 * a picture (one of its own would take a turn on a full GPU), and the CPU reads it once its fence signals. Another number, no buffer, or no signal: the context is dead */
#define MARK_S 0.5
#define MARK_DEAD_S 10  /* far more than a full GPU makes a picture wait */
void sh_reset_mark(struct sharpen *s)
{
    if (!s->mark.on || s->mark.sync || sh_now() - s->mark.t < MARK_S) return;
    int first = !s->mark.buf[0];
    if (first) glGenBuffers(2, s->mark.buf);
    s->mark.n++;
    glBindBuffer(GL_COPY_READ_BUFFER, s->mark.buf[0]);
    glBindBuffer(GL_COPY_WRITE_BUFFER, s->mark.buf[1]);
    if (first) glBufferData(GL_COPY_READ_BUFFER, sizeof s->mark.n, NULL, GL_DYNAMIC_DRAW);
    if (first) glBufferData(GL_COPY_WRITE_BUFFER, sizeof s->mark.n, NULL, GL_STREAM_READ);
    glBufferSubData(GL_COPY_READ_BUFFER, 0, sizeof s->mark.n, &s->mark.n);
    glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, sizeof s->mark.n);
    s->mark.sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    s->mark.t = sh_now();
}

/* 1: the number did not come back */
static int mark_dead(struct sharpen *s)
{
    GLint st = GL_UNSIGNALED;
    if (!s->mark.sync) return 0;
    if (glIsSync(s->mark.sync)) {
        glGetSynciv(s->mark.sync, GL_SYNC_STATUS, 1, NULL, &st);
        if (st != GL_SIGNALED) return sh_now() - s->mark.t > MARK_DEAD_S;
        glDeleteSync(s->mark.sync);
    }
    s->mark.sync = NULL;
    glBindBuffer(GL_COPY_WRITE_BUFFER, s->mark.buf[1]);
    const unsigned *p = glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, sizeof *p, GL_MAP_READ_BIT);
    int dead = !p || *p != s->mark.n;
    if (p) glUnmapBuffer(GL_COPY_WRITE_BUFFER);
    return dead;
}

/* the test knob: 1 now, 2 now and silent. The context is replaced by an empty one: all its objects are gone, as after a reset */
static int injected(struct sharpen *s)
{
    static int every = -1, times = 1, silent, looks, done;
    if (__atomic_load_n(&every, __ATOMIC_ACQUIRE) < 0) {
        const char *e = getenv("APKLAYER_GPU_RESET_TEST"), *c = e ? strchr(e, ',') : NULL;
        if (c && atoi(c + 1) > 0) times = atoi(c + 1);
        silent = e && strstr(e, "silent");
        __atomic_store_n(&every, e && atoi(e) > 0 ? atoi(e) : 0, __ATOMIC_RELEASE);
    }
    if (!every || __atomic_add_fetch(&looks, 1, __ATOMIC_RELAXED) % every || __atomic_add_fetch(&done, 1, __ATOMIC_RELAXED) > times) return 0;
    EGLContext old = s->ctx, c = sh_context(s->dpy, 3, 1);
    if (c == EGL_NO_CONTEXT) return 0;
    eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, c);
    eglDestroyContext(s->dpy, old);
    s->ctx = c;
    fprintf(stderr, "[sharpen] test: the GL context's objects are gone%s\n", silent ? ", not reported" : "");
    return 1 + silent;
}

/* before a public call lets go of the context */
void sh_reset_look(struct sharpen *s)
{
    if (s->lost) return;
    GLenum r = GL_NO_ERROR;
    if (eglGetCurrentContext() == s->ctx) {
        if (s->reset_status) r = s->reset_status();
        if (r == GL_NO_ERROR && (injected(s) == 1 || mark_dead(s))) r = GL_UNKNOWN_CONTEXT_RESET_KHR;
    } else if (eglGetError() == EGL_CONTEXT_LOST) r = GL_UNKNOWN_CONTEXT_RESET_KHR;  /* it could not even be bound */
    if (r == GL_NO_ERROR) return;
    __atomic_store_n(&s->lost, 1, __ATOMIC_RELEASE);
    fprintf(stderr, "[sharpen] the GPU was reset (0x%x, %s): this GL context is lost\n", r,
            r == GL_GUILTY_CONTEXT_RESET_KHR ? "by the render filter's work" : r == GL_INNOCENT_CONTEXT_RESET_KHR ? "not by the render filter" : "cause unknown");
}

int sharpen_lost(struct sharpen *s) { return s && __atomic_load_n(&s->lost, __ATOMIC_ACQUIRE); }

/* looks now: for a picture that was submitted before (never waits for the neural pass, which looks itself) */
int sharpen_check(struct sharpen *s)
{
    if (!s || pthread_mutex_trylock(&s->lock) != 0) return 0;
    if (s->ready && !s->lost) LOCKED(s, eglMakeCurrent(s->dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, s->ctx));
    pthread_mutex_unlock(&s->lock);
    return sharpen_lost(s);
}

/* a render call's result rc with output slot *slot: a picture drawn into a lost context is none */
int sh_drawn(struct sharpen *s, int rc, const int *slot)
{
    if (rc != 0 || !s->lost) return rc;
    sharpen_slot_release(s, *slot);
    return -1;
}

/* forgets GL's errors so far. Bounded: a lost context may answer GL_CONTEXT_LOST for ever */
void sh_errors_clear(void) { for (int i = 0; i < 32 && glGetError() != GL_NO_ERROR; i++) {} }
