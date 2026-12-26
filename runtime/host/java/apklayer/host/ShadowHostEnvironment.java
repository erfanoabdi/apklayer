package apklayer.host;

import android.os.Environment;
import java.io.File;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.shadows.ShadowEnvironment;

/** Robolectric's Environment, with Android's answer for a path on no storage volume (an app's data directory): "unknown", never null. */
@Implements(value = Environment.class, isInAndroidSdk = false)
public class ShadowHostEnvironment extends ShadowEnvironment {
    @Implementation
    protected static String getExternalStorageState(File path) {
        String state = ShadowEnvironment.getExternalStorageState(path);
        return state != null ? state : Environment.MEDIA_UNKNOWN;
    }

    @Implementation
    protected static String getStorageState(File path) { return getExternalStorageState(path); }
}
