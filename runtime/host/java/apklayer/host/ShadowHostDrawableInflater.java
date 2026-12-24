package apklayer.host;

import android.content.res.Resources;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.util.ReflectionHelpers;

/**
 * An app's own Resources (new Resources(assets, metrics, config): WhatsApp's subclasses) takes ClassLoader.getSystemClassLoader(), which
 * on Android sees the framework and here is the JDK's: drawables named by class (progress_medium_material's AnimationScaleListDrawable)
 * were not found. The app's loader instead.
 */
@Implements(className = "android.graphics.drawable.DrawableInflater", isInAndroidSdk = false)
public class ShadowHostDrawableInflater {
    @RealObject private Object real;

    @Implementation
    protected void __constructor__(Resources res, ClassLoader loader) {
        ReflectionHelpers.setField(real, "mRes", res);
        ReflectionHelpers.setField(real, "mClassLoader", loader == ClassLoader.getSystemClassLoader() && AppClassLoader.app != null ? AppClassLoader.app : loader);
    }
}
