package apklayer.host;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.MediaRecorder;
import android.media.projection.IMediaProjection;
import android.media.projection.MediaProjection;
import android.media.projection.MediaProjectionManager;
import android.os.Binder;
import android.os.IBinder;
import java.lang.reflect.Proxy;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.shadows.ShadowActivity;
import org.robolectric.util.ReflectionHelpers;

/**
 * Playback capture for apps that record what other apps play (AudioPlaybackCaptureConfiguration, as Android Auto's phone side AARE does; docs/ANDROID-AUTO.md "Audio"):
 * <ul>
 * <li>the screen-capture consent (SystemUI's MediaProjectionPermissionActivity, which an instance does not have) is answered RESULT_OK at once
 *     ({@link #handle}), and {@link ProjectionManager#getMediaProjection} gives a MediaProjection over a stub IMediaProjection that may project audio. No
 *     video comes from it: apps create their own VirtualDisplay (DisplayManager) as before. shortcut: no question to the person, the hub has no dialog for
 *     it; add one like HubVpn.consent when a product needs it.</li>
 * <li>{@link BuilderShadow}: an AudioRecord built with such a configuration needs AudioPolicyMix + a REMOTE_SUBMIX device, which the audio HAL does not have
 *     (the policy XML has no r_submix module). It becomes an ordinary capture of the HAL's input, which the instance points at the monitor of the sink the
 *     HAL plays to (APKLAYER_AUDIO_TARGET_IN=<the sink of APKLAYER_AUDIO_TARGET>, docs/ENV-VARS.md). shortcut: every AudioRecord of the instance reads that one
 *     source (no per-usage or per-app mix, the microphone is not separate then); a per-record HAL source would need a change in aosp/hals/audio.</li>
 * </ul>
 */
final class HostProjection {
    private HostProjection() {}

    private static final IBinder BINDER = new Binder();
    private static final IMediaProjection PROJECTION = (IMediaProjection) Proxy.newProxyInstance(IMediaProjection.class.getClassLoader(), new Class<?>[] {IMediaProjection.class},
            (proxy, method, args) -> {
                switch (method.getName()) {
                    case "asBinder": return BINDER;
                    case "canProjectAudio": case "canProjectVideo": case "isValid": return true;
                    default: return method.getReturnType() == boolean.class ? (Object) false : method.getReturnType() == int.class ? (Object) 0 : null;
                }
            });

    /** The consent activity's start (an Intent to SystemUI's MediaProjectionPermissionActivity): RESULT_OK for a requester that waits for it. */
    static boolean handle(Intent intent, Activity requester, boolean wantsResult) {
        if (intent.getComponent() == null || !intent.getComponent().getClassName().endsWith("MediaProjectionPermissionActivity")) return false;
        System.out.println("[apklayer] screen-capture consent given (audio capture only): " + intent.getComponent().flattenToShortString());
        if (wantsResult) requester.runOnUiThread(() -> { if (!requester.isDestroyed()) ((ShadowActivity) Shadow.extract(requester)).receiveResult(intent, Activity.RESULT_OK, new Intent()); });
        return true;
    }

    @Implements(MediaProjectionManager.class)
    public static class ProjectionManager {
        @Implementation public MediaProjection getMediaProjection(int resultCode, Intent resultData) {
            return resultCode == Activity.RESULT_OK ? new MediaProjection(RuntimeEnvironment.getApplication(), PROJECTION) : null;
        }
    }

    @Implements(AudioRecord.Builder.class)
    public static class BuilderShadow {
        @RealObject private AudioRecord.Builder real;

        @Implementation protected AudioRecord buildAudioPlaybackCaptureRecord() {
            AudioRecord.Builder plain = new AudioRecord.Builder().setAudioSource(MediaRecorder.AudioSource.MIC);
            AudioFormat format = ReflectionHelpers.getField(real, "mFormat");
            if (format != null) plain.setAudioFormat(format);
            int size = ReflectionHelpers.getField(real, "mBufferSizeInBytes");
            if (size > 0) plain.setBufferSizeInBytes(size);
            Context context = ReflectionHelpers.getField(real, "mContext");
            if (context != null) plain.setContext(context);
            System.out.println("[apklayer] playback capture AudioRecord: the HAL's input (APKLAYER_AUDIO_TARGET_IN)");
            return plain.build();
        }
    }
}
