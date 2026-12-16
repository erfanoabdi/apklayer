package apklayer.host;

import android.widget.VideoView;
import org.robolectric.annotation.Implements;

/** apklayer patch: VideoView's own code (MediaPlayer on its SurfaceView), not Robolectric's ShadowVideoView that only records the URI. */
@Implements(value = VideoView.class, callNativeMethodsByDefault = true)
public class ShadowHostRealVideoView extends ShadowHostNativeSurfaceView {}
