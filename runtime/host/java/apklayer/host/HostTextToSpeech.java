package apklayer.host;

import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.ServiceConnection;
import android.os.IBinder;
import android.speech.tts.ITextToSpeechManager;
import android.speech.tts.ITextToSpeechSession;
import android.speech.tts.ITextToSpeechSessionCallback;
import android.speech.tts.TextToSpeech;
import org.robolectric.RuntimeEnvironment;

/**
 * The "texttospeech" system service (system_server's TextToSpeechManagerService): TextToSpeech talks to a system engine (FLAG_SYSTEM, the one
 * org.apklayer.tts that speaks through speech-dispatcher, docs/TTS.md) through it. createSession binds the engine's service for the app (as the
 * service does for the caller's user) and hands the session and the engine's binder to the callback; disconnect unbinds.
 */
final class HostTextToSpeech extends ITextToSpeechManager.Stub {
    private static final HostTextToSpeech INSTANCE = new HostTextToSpeech();

    static IBinder binder() { return INSTANCE; }

    @Override public void createSession(String engine, ITextToSpeechSessionCallback callback) {
        Context context = RuntimeEnvironment.getApplication();
        Intent intent = new Intent(TextToSpeech.Engine.INTENT_ACTION_TTS_SERVICE).setPackage(engine);
        ServiceConnection[] connection = new ServiceConnection[1];
        connection[0] = new ServiceConnection() {
            @Override public void onServiceConnected(ComponentName name, IBinder service) {
                try {
                    callback.onConnected(new ITextToSpeechSession.Stub() {
                        @Override public void disconnect() { try { context.unbindService(connection[0]); } catch (RuntimeException gone) { /* already unbound */ } }
                    }, service);
                } catch (android.os.RemoteException ended) { /* the app's TextToSpeech is gone */ }
            }
            @Override public void onServiceDisconnected(ComponentName name) {
                try { callback.onDisconnected(); } catch (android.os.RemoteException ended) { /* gone */ }
            }
        };
        boolean bound;
        try { bound = context.bindService(intent, connection[0], Context.BIND_AUTO_CREATE); }
        catch (RuntimeException failure) { bound = false; }
        if (!bound) try { callback.onError("Failed to bind to " + engine); } catch (android.os.RemoteException ended) { /* gone */ }
    }
}
