/* A NativeActivity library without native_app_glue: ANativeActivity_onCreate sets the callbacks, the InputQueue is attached to the main thread's
 * looper, keys and touches are read from it and logged; the key R, left to Java, recreates the activity (its state saved), which then reads on a thread; a touch
 * at 100,100 ends it with ANativeActivity_finish. */
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "hello-nativeactivity", __VA_ARGS__)
static ANativeActivity *self;

static int resumed_state;  /* the second activity (its state was saved): events are read on a thread of their own, by ident, as native_app_glue does */
static ALooper *thread_looper;
static AInputQueue *thread_queue;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;

static int64_t now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000LL + t.tv_nsec; }
static const char *sane(int64_t event, int64_t down) { int64_t t = now(); return event <= t && t - event < 5000000000LL && down <= event ? "ok" : "WRONG"; }
static int on_event(const AInputEvent *event)
{
    if (AInputEvent_getType(event) == AINPUT_EVENT_TYPE_KEY) {
        LOG("input key action=%d code=%d meta=0x%x repeat=%d time %s", AKeyEvent_getAction(event), AKeyEvent_getKeyCode(event), AKeyEvent_getMetaState(event),
            AKeyEvent_getRepeatCount(event), sane(AKeyEvent_getEventTime(event), AKeyEvent_getDownTime(event)));
        return AKeyEvent_getKeyCode(event) != AKEYCODE_R;  /* not handled: Java's onKeyDown gets it */
    }
    int action = AMotionEvent_getAction(event);
    char text[256];
    int n = 0, x = (int)AMotionEvent_getX(event, 0), y = (int)AMotionEvent_getY(event, 0);
    for (size_t i = 0; i < AMotionEvent_getPointerCount(event) && n < 200; i++)
        n += snprintf(text + n, sizeof text - n, " %d:%d,%d/%d", AMotionEvent_getPointerId(event, i), (int)AMotionEvent_getX(event, i), (int)AMotionEvent_getAxisValue(event, AMOTION_EVENT_AXIS_Y, i),
            (int)(AMotionEvent_getPressure(event, i) * 100));
    size_t h = AMotionEvent_getHistorySize(event);
    LOG("input motion action=%d index=%d source=0x%x tool=%d%s history=%zu time %s", action & 0xff, action >> 8, AInputEvent_getSource(event), AMotionEvent_getToolType(event, 0), text, h,
        sane(AMotionEvent_getEventTime(event), AMotionEvent_getDownTime(event)));
    if (h) LOG("history first %d,%d time %s", (int)AMotionEvent_getHistoricalX(event, 0, 0), (int)AMotionEvent_getHistoricalY(event, 0, 0),
        AMotionEvent_getHistoricalEventTime(event, 0) <= AMotionEvent_getEventTime(event) ? "ok" : "WRONG");
    if ((action & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_DOWN && x == 100 && y == 100) { LOG("input touch down %d,%d", x, y); ANativeActivity_finish(self); }
    return 1;
}
static int on_input(int fd, int events, void *data)
{
    AInputQueue *queue = data;
    AInputEvent *event;
    while (AInputQueue_getEvent(queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, event)) continue;
        AInputQueue_finishEvent(queue, event, on_event(event));
    }
    return 1;
}
static void *reader(void *arg)
{
    pthread_mutex_lock(&lock);
    AInputQueue *queue = thread_queue;
    thread_looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
    AInputQueue_attachLooper(queue, thread_looper, 7, NULL, queue);
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    for (;;) {
        void *data = NULL;
        int ident = ALooper_pollOnce(-1, NULL, NULL, &data);
        pthread_mutex_lock(&lock);
        int stop = !thread_queue;
        pthread_mutex_unlock(&lock);
        if (stop) break;
        if (ident == 7) on_input(0, 0, data);
    }
    AInputQueue_detachLooper(queue);
    pthread_mutex_lock(&lock);
    thread_looper = NULL;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&lock);
    return arg;
}
static void on_queue_created(ANativeActivity *activity, AInputQueue *queue)
{
    LOG("input queue created%s", resumed_state ? ", read on a thread" : "");
    if (!resumed_state) { AInputQueue_attachLooper(queue, ALooper_forThread(), 1, on_input, queue); return; }
    pthread_t t;
    pthread_mutex_lock(&lock);
    thread_queue = queue;
    pthread_create(&t, NULL, reader, NULL);
    pthread_detach(t);
    while (!thread_looper) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
}
static void on_queue_destroyed(ANativeActivity *activity, AInputQueue *queue)
{
    if (!thread_queue) AInputQueue_detachLooper(queue);
    else {
        pthread_mutex_lock(&lock);
        thread_queue = NULL;
        ALooper_wake(thread_looper);
        while (thread_looper) pthread_cond_wait(&changed, &lock);
        pthread_mutex_unlock(&lock);
    }
    LOG("input queue destroyed");
}
static void *on_save(ANativeActivity *activity, size_t *size) { *size = 6; return memcpy(malloc(6), "saved", 6); }
static void on_focus(ANativeActivity *activity, int focus) { LOG("focus %d", focus); }
static void on_window_created(ANativeActivity *activity, ANativeWindow *window)
{
    LOG("window created %dx%d", ANativeWindow_getWidth(window), ANativeWindow_getHeight(window));
    ANativeWindow_Buffer buffer;
    ANativeWindow_setBuffersGeometry(window, 0, 0, WINDOW_FORMAT_RGBA_8888);
    int rc = ANativeWindow_lock(window, &buffer, NULL);
    LOG("window lock rc=%d format=%d stride=%d", rc, rc ? 0 : buffer.format, rc ? 0 : buffer.stride);
    if (rc == 0) {
        for (int y = 0; y < buffer.height; ++y) memset((char *)buffer.bits + (size_t)y * buffer.stride * 4, 0x80, (size_t)buffer.width * 4);
        ANativeWindow_unlockAndPost(window);
        LOG("window drawn");
    }
}
static void on_resume(ANativeActivity *activity) { LOG("resumed"); }
static void on_destroy(ANativeActivity *activity) { LOG("destroyed"); }

void ANativeActivity_onCreate(ANativeActivity *activity, void *state, size_t size)
{
    self = activity;
    resumed_state = size == 6 && !strcmp(state, "saved");
    LOG("onCreate sdk=%d state=%zu%s", activity->sdkVersion, size, resumed_state ? " restored" : "");
    activity->callbacks->onInputQueueCreated = on_queue_created;
    activity->callbacks->onInputQueueDestroyed = on_queue_destroyed;
    activity->callbacks->onNativeWindowCreated = on_window_created;
    activity->callbacks->onSaveInstanceState = on_save;
    activity->callbacks->onWindowFocusChanged = on_focus;
    activity->callbacks->onResume = on_resume;
    activity->callbacks->onDestroy = on_destroy;
}
