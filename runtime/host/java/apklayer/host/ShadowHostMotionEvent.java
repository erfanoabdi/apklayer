package apklayer.host;

import android.view.InputDevice;
import android.view.MotionEvent;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadows.ShadowMotionEvent;

/**
 * InputEvent.getDevice() is the device of the event's id, as on Android (see ShadowHostKeyEvent). A mouse event's cursor position is its
 * pointer's, as InputReader gives it: a ViewGroup finds the child under a mouse by it, and the shadow answered 0,0 (the wheel, hover and
 * buttons reached only what lay in the window's corner).
 */
@Implements(MotionEvent.class)
public class ShadowHostMotionEvent extends ShadowMotionEvent {
    @RealObject private MotionEvent hostMotionEvent;

    @Implementation
    protected InputDevice getDevice() {
        return InputDevice.getDevice(hostMotionEvent.getDeviceId());
    }

    @Implementation
    protected float getXCursorPosition() {
        return hostMotionEvent.getSource() == InputDevice.SOURCE_MOUSE ? hostMotionEvent.getX(0) : Float.NaN;
    }

    @Implementation
    protected float getYCursorPosition() {
        return hostMotionEvent.getSource() == InputDevice.SOURCE_MOUSE ? hostMotionEvent.getY(0) : Float.NaN;
    }
}
