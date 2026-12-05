package apklayer.host;

import android.view.DisplayEventReceiver;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.res.android.NativeObjRegistry;
import org.robolectric.shadows.ShadowDisplayEventReceiver;
import org.robolectric.util.ReflectionHelpers;

/**
 * A scheduled vsync (a Choreographer of any thread) is delivered by the clock advance that passes it: the run loop learns when (LoopWake). The one
 * shared next-vsync time of ShadowChoreographer loses receivers when another one's vsync is delivered (patches/robolectric 0024).
 */
@Implements(value = DisplayEventReceiver.class, isInAndroidSdk = false)
public class ShadowHostDisplayEventReceiver extends ShadowDisplayEventReceiver {
    @Implementation protected static void nativeScheduleVsync(long ptr) {
        ShadowDisplayEventReceiver.nativeScheduleVsync(ptr);
        NativeObjRegistry<?> receivers = ReflectionHelpers.getStaticField(ShadowDisplayEventReceiver.class, "nativeObjRegistry");
        long at = ReflectionHelpers.getField(receivers.getNativeObject(ptr), "vsyncAt");  // patches/robolectric 0024
        if (at != 0) { android.os.Looper main = android.os.Looper.getMainLooper(); LoopWake.vsync(ptr, at, main == null || main.isCurrentThread()); }
    }
}
