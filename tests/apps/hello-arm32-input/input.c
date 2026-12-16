/* An armeabi-v7a-only library (hello-arm32-input): the Java activity hands it every MotionEvent and KeyEvent (onTouch/onKey, called on the UI thread)
 * and the text of its field; it logs them. A second path is the SDL way: the events are queued here and the GL thread of a GLSurfaceView renderer
 * (nativeDraw) takes them out, logs them and draws with them (the clear color follows the last touch). */
#include <GLES2/gl2.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#define Q 256
static struct { int kind, a, b, c, d; } queue[Q];
static int head, tail;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static float rgb[3] = {0.2f, 0.2f, 0.2f};
static int width = 1, height = 1;

static void push(int kind, int a, int b, int c, int d)
{
    pthread_mutex_lock(&lock);
    if ((tail + 1) % Q != head) { queue[tail].kind = kind; queue[tail].a = a; queue[tail].b = b; queue[tail].c = c; queue[tail].d = d; tail = (tail + 1) % Q; }
    pthread_mutex_unlock(&lock);
}

/* x, y: the first pointer in the view, count: the pointers down, x1, y1: the second pointer (-1 without one) */
JNIEXPORT void JNICALL Java_hello_arm32input_Main_onTouch(JNIEnv *env, jclass c, jint action, jint x, jint y, jint count, jint x1, jint y1)
{
    (void)env; (void)c;
    dprintf(1, "[arm32-input] touch action=%d x=%d y=%d pointers=%d x1=%d y1=%d\n", action, x, y, count, x1, y1);
    push(0, action, x, y, count);
}

JNIEXPORT void JNICALL Java_hello_arm32input_Main_onKey(JNIEnv *env, jclass c, jint action, jint code, jint unicode, jint meta)
{
    (void)env; (void)c;
    dprintf(1, "[arm32-input] key action=%d code=%d unicode=%d meta=%d\n", action, code, unicode, meta);
    push(1, action, code, unicode, meta);
}

JNIEXPORT void JNICALL Java_hello_arm32input_Main_onText(JNIEnv *env, jclass c, jstring text)
{
    (void)c;
    const char *s = (*env)->GetStringUTFChars(env, text, 0);
    dprintf(1, "[arm32-input] text=%s\n", s);
    (*env)->ReleaseStringUTFChars(env, text, s);
}

JNIEXPORT void JNICALL Java_hello_arm32input_Main_onBack(JNIEnv *env, jclass c)
{
    (void)env; (void)c;
    dprintf(1, "[arm32-input] back pressed\n");
}

JNIEXPORT void JNICALL Java_hello_arm32input_Main_nativeSize(JNIEnv *env, jclass c, jint w, jint h)
{
    (void)env; (void)c;
    width = w > 0 ? w : 1; height = h > 0 ? h : 1;
    dprintf(1, "[arm32-input] surface %dx%d\n", w, h);
}

/* the GL thread: queued events out (logged from this thread), a clear in a color of the last touch */
JNIEXPORT void JNICALL Java_hello_arm32input_Main_nativeDraw(JNIEnv *env, jclass c)
{
    (void)env; (void)c;
    pthread_mutex_lock(&lock);
    while (head != tail) {
        int k = queue[head].kind, a = queue[head].a, b = queue[head].b, cc = queue[head].c, d = queue[head].d;
        head = (head + 1) % Q;
        if (k == 0) {
            dprintf(1, "[arm32-input] gl-thread touch action=%d x=%d y=%d pointers=%d\n", a, b, cc, d);
            if (a == 0 || a == 2) { rgb[0] = (float)b / width; rgb[1] = (float)cc / height; rgb[2] = 1.0f; }
        } else dprintf(1, "[arm32-input] gl-thread key action=%d code=%d\n", a, b);
    }
    pthread_mutex_unlock(&lock);
    glClearColor(rgb[0], rgb[1], rgb[2], 1);
    glClear(GL_COLOR_BUFFER_BIT);
}
