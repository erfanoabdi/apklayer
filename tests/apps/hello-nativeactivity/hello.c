/* A NativeActivity library without native_app_glue: ANativeActivity_onCreate sets the callbacks, the InputQueue is attached to the main thread's
 * looper, a touch is read from it (and finished), then ANativeActivity_finish ends the activity. */
#include <android/input.h>
#include <android/log.h>
#include <android/looper.h>
#include <android/native_activity.h>
#include <android/native_window.h>
#include <string.h>

#define LOG(...) __android_log_print(ANDROID_LOG_INFO, "hello-nativeactivity", __VA_ARGS__)
static ANativeActivity *self;

static int on_input(int fd, int events, void *data)
{
    AInputQueue *queue = data;
    AInputEvent *event;
    while (AInputQueue_getEvent(queue, &event) >= 0) {
        if (AInputQueue_preDispatchEvent(queue, event)) continue;
        int touch = AInputEvent_getType(event) == AINPUT_EVENT_TYPE_MOTION && (AMotionEvent_getAction(event) & AMOTION_EVENT_ACTION_MASK) == AMOTION_EVENT_ACTION_DOWN;
        if (touch) LOG("input touch down %d,%d", (int)AMotionEvent_getX(event, 0), (int)AMotionEvent_getY(event, 0));
        AInputQueue_finishEvent(queue, event, touch);
        if (touch) ANativeActivity_finish(self);
    }
    return 1;
}
static void on_queue_created(ANativeActivity *activity, AInputQueue *queue)
{
    LOG("input queue created");
    AInputQueue_attachLooper(queue, ALooper_forThread(), 1, on_input, queue);
}
static void on_queue_destroyed(ANativeActivity *activity, AInputQueue *queue)
{
    AInputQueue_detachLooper(queue);
    LOG("input queue destroyed");
}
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
    LOG("onCreate sdk=%d state=%zu", activity->sdkVersion, size);
    activity->callbacks->onInputQueueCreated = on_queue_created;
    activity->callbacks->onInputQueueDestroyed = on_queue_destroyed;
    activity->callbacks->onNativeWindowCreated = on_window_created;
    activity->callbacks->onResume = on_resume;
    activity->callbacks->onDestroy = on_destroy;
}
