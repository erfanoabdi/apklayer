package apklayer.host;

import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.os.Handler;
import android.os.Looper;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadows.ShadowConnectivityManager;

/**
 * Network callbacks that fire (PLAN archive P5.4). Robolectric registers a NetworkCallback and never calls it, so an app that
 * waits for onAvailable believes it is offline. The desktop's connection is announced to every new callback as
 * the host's real connection (HostNetwork); changes reach registered callbacks from there.
 */
@Implements(ConnectivityManager.class)
public class ShadowHostConnectivityManager extends ShadowConnectivityManager {
    @RealObject private ConnectivityManager real;

    private void announce(ConnectivityManager.NetworkCallback callback) {
        new Handler(Looper.getMainLooper()).post(() -> {
            Network network = real.getActiveNetwork();
            HostNetwork.State state = HostNetwork.current();
            if (network == null || state == null) return;
            NetworkCapabilities caps = HostNetwork.capabilities(state);
            callback.onAvailable(network);
            callback.onCapabilitiesChanged(network, caps);
            callback.onLinkPropertiesChanged(network, state.link());
            callback.onBlockedStatusChanged(network, false);  // the service's initial burst ends with it; WorkManager's network constraint waits for it (isBlocked=null: every download cancelled)
        });
    }

    @Implementation protected void registerNetworkCallback(NetworkRequest request, ConnectivityManager.NetworkCallback cb, Handler handler) {
        super.registerNetworkCallback(request, cb, handler);
        announce(cb);
    }

    /** A Wi-Fi specifier's request joins that network on the host (HostWifi); the timeout is the hub's own (nmcli's); any other request is Robolectric's. */
    @Implementation protected void requestNetwork(NetworkRequest request, ConnectivityManager.NetworkCallback cb, int timeoutMs) {
        if (!HostWifi.request(this, request, cb)) super.requestNetwork(request, cb, timeoutMs);
    }

    @Implementation protected void requestNetwork(NetworkRequest request, ConnectivityManager.NetworkCallback cb) {
        if (!HostWifi.request(this, request, cb)) super.requestNetwork(request, cb);
    }

    @Implementation protected void requestNetwork(NetworkRequest request, ConnectivityManager.NetworkCallback cb, Handler handler) {
        if (!HostWifi.request(this, request, cb)) super.requestNetwork(request, cb, handler);
    }

    @Implementation protected void unregisterNetworkCallback(ConnectivityManager.NetworkCallback cb) {
        HostWifi.unregistered(cb);
        super.unregisterNetworkCallback(cb);
    }

    @Implementation protected void registerDefaultNetworkCallback(ConnectivityManager.NetworkCallback cb) {
        super.registerDefaultNetworkCallback(cb);
        announce(cb);
    }

    @Implementation protected void registerDefaultNetworkCallback(ConnectivityManager.NetworkCallback cb, Handler handler) {
        super.registerDefaultNetworkCallback(cb, handler);
        announce(cb);
    }
}
