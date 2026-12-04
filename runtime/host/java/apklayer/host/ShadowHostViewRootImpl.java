package apklayer.host;

import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowViewRootImpl;

/** View.requestPointerCapture / releasePointerCapture: the root asks InputManager through its input channel, which windows here have not; HostMouse asks the shell. */
@Implements(className = "android.view.ViewRootImpl", isInAndroidSdk = false)
public class ShadowHostViewRootImpl extends ShadowViewRootImpl {
    @Implementation
    protected void requestPointerCapture(int mode) {
        HostMouse.requestCapture(realObject, mode != 0);
    }
}
