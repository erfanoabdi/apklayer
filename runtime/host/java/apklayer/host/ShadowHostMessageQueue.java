package apklayer.host;

import android.os.MessageQueue;
import java.lang.reflect.InvocationTargetException;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowMessageQueue;
import org.robolectric.shadows.ShadowPausedMessageQueue;

/** Select AOSP's legacy queue before Robolectric's API-36 scheduler inspects mMessages. */
@Implements(value = MessageQueue.class, isInAndroidSdk = false, shadowPicker = ShadowHostMessageQueue.Picker.class)
public class ShadowHostMessageQueue extends ShadowPausedMessageQueue {
    /** queue pointer -> the native Looper of the thread polling it, for threads where native code (Chromium's message pump) created one. */
    private static final java.util.Map<Long, Long> NATIVE_LOOPERS = new java.util.concurrent.ConcurrentHashMap<>();

    /** A thread with a native Looper waits there (its eventfds wake it for native tasks, ALooper_wake for Java messages) instead of only on Robolectric's monitor. */
    @Implementation @Override protected void nativePollOnce(long ptr, int timeoutMillis) {
        // only a real Looper.loop() polls here (Robolectric's idle and poll do not): on the main thread that is the app's own loop, which the run loop goes on in
        if (queue == android.os.Looper.getMainLooper().getQueue() && AppHost.stepInAppLoop()) return;
        long looper = NativeLooper.forThread();
        // apklayer patch: Robolectric's wait has no time of its own; every clock advance (each pass of the main loop) takes the advance off the timeout and
        // wakes the queue at zero, which an endless poll (-1) already is: every idle HandlerThread woke at the main loop's rate. The longest finite
        // timeout (24 days of advances) waits for a message's nativeWake, as Android's epoll does.
        if (looper == 0) { super.nativePollOnce(ptr, timeoutMillis < 0 ? Integer.MAX_VALUE : timeoutMillis); return; }
        NATIVE_LOOPERS.put(ptr, looper);
        NativeLooper.pollOnce(timeoutMillis);
    }

    @Implementation protected static void nativeWake(long ptr) {
        Long looper = NATIVE_LOOPERS.get(ptr);
        if (looper != null) NativeLooper.wake(looper);
        ShadowPausedMessageQueue.nativeWake(ptr);
    }

    @org.robolectric.annotation.RealObject private MessageQueue queue;

    /** File descriptor listeners: Robolectric has no native queue to watch them (HostFdEvents does). */
    @Implementation protected static void nativeSetFileDescriptorEvents(long ptr, int fd, int events) {
        org.robolectric.res.android.NativeObjRegistry<?> queues = org.robolectric.util.ReflectionHelpers.getStaticField(ShadowPausedMessageQueue.class, "nativeQueueRegistry");
        HostFdEvents.set(((ShadowHostMessageQueue) queues.getNativeObject(ptr)).queue, fd, events);
    }

    @Implementation protected static void __staticInitializer__() {
        Shadow.directInitialize(MessageQueue.class);
        try {
            MessageQueue.class.getDeclaredMethod("setUseDeliQueue", boolean.class).invoke(null, false);
        } catch (NoSuchMethodException ignored) {
            // Older frameworks have only the legacy queue.
        } catch (IllegalAccessException | InvocationTargetException failure) {
            throw new IllegalStateException("Cannot select framework message queue", failure);
        }
    }
    public static class Picker extends ShadowMessageQueue.Picker {
        @Override public Class<? extends ShadowMessageQueue> pickShadowClass() {
            Class<? extends ShadowMessageQueue> selected = super.pickShadowClass();
            return selected == ShadowPausedMessageQueue.class ? ShadowHostMessageQueue.class : selected;
        }
    }
}
