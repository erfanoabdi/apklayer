package apklayer.host;

import android.os.Binder;
import android.os.Parcel;

/**
 * The instance's "performance_hint" (system_server's HintManagerService), which supports nothing: the host's scheduler takes no hints from apps. It has to be there:
 * libandroid's APerformanceHint_getManager (and ASystemHealth) waits for the service without an end, and a game that asks for it on its main thread hangs (Starling, after
 * its second frame). Every call is refused, upon which libandroid answers NULL, as on a device whose power HAL has no hint sessions.
 */
final class HubPerformanceHint extends Binder {
    static final String SERVICE = "performance_hint";
    private static final String DESCRIPTOR = "android.os.IHintManager";

    private HubPerformanceHint() { attachInterface(null, DESCRIPTOR); }

    static void publish() {
        if (!RealBinder.publish(SERVICE, new HubPerformanceHint())) System.out.println("[apklayer-hub] cannot publish " + SERVICE);
    }

    @Override protected boolean onTransact(int code, Parcel data, Parcel reply, int flags) {
        if (code == INTERFACE_TRANSACTION) { reply.writeString(DESCRIPTOR); return true; }
        if (reply != null) reply.writeException(new UnsupportedOperationException("no performance hints"));
        return true;
    }
}
