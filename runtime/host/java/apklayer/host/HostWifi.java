package apklayer.host;

import android.net.ConnectivityManager;
import android.net.LinkAddress;
import android.net.LinkProperties;
import android.net.MacAddress;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.NetworkRequest;
import android.net.NetworkSpecifier;
import android.net.wifi.WifiNetworkSpecifier;
import android.os.Handler;
import android.os.Looper;
import java.net.InetAddress;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.atomic.AtomicInteger;
import org.robolectric.shadows.ShadowConnectivityManager;
import org.robolectric.shadows.ShadowNetwork;

/**
 * ConnectivityManager.requestNetwork with a WifiNetworkSpecifier (wireless Android Auto joins the car's access point with it): the hub joins the network on
 * the host (HubWifi: NetworkManager, or a labelled test mode) and the app gets a Network whose LinkProperties carry the address the host has on it, then
 * onAvailable and onLinkPropertiesChanged on the main thread, as the connectivity service answers; onUnavailable when the join fails. Sockets made by that
 * Network's factory are the host's ordinary ones (the host's routing sends them over the joined network).
 */
final class HostWifi {
    private static final Map<ConnectivityManager.NetworkCallback, String> JOINED = new ConcurrentHashMap<>();  // callback -> the ssid it joined
    private static final AtomicInteger NET_ID = new AtomicInteger(200);

    /** Whether the host can join a network (WifiManager.isWifiEnabled): a Wi-Fi interface, or the test mode. */
    static boolean available() { return HubWifi.testMode() || HubWifi.interfaceName() != null; }

    /** True when this was a Wi-Fi request, which is being joined; false: some other request, the caller's. */
    static boolean request(ShadowConnectivityManager shadow, NetworkRequest request, ConnectivityManager.NetworkCallback callback) {
        NetworkSpecifier specifier = request.getNetworkSpecifier();
        if (!(specifier instanceof WifiNetworkSpecifier wifi) || wifi.ssidPatternMatcher == null || wifi.wifiConfiguration == null) return false;
        String ssid = wifi.ssidPatternMatcher.getPath(), key = wifi.wifiConfiguration.preSharedKey;
        if (key != null && key.length() > 1 && key.startsWith("\"") && key.endsWith("\"")) key = key.substring(1, key.length() - 1);
        MacAddress bssid = wifi.bssidPatternMatcher == null ? null : wifi.bssidPatternMatcher.first;
        String wanted = bssid == null || bssid.equals(MacAddress.fromString("00:00:00:00:00:00")) ? null : bssid.toString();
        String password = key;
        Thread joiner = new Thread(() -> {
            Handler main = new Handler(Looper.getMainLooper());
            try {
                String[] joined = HubClient.current().wifi("join", ssid, wanted, password).split("\t");
                Network network = ShadowNetwork.newInstance(NET_ID.getAndIncrement());
                LinkProperties link = new LinkProperties();
                link.setInterfaceName(joined[0]);
                link.addLinkAddress(new LinkAddress(InetAddress.getByName(joined[1]), 24));
                shadow.addNetwork(network, HostNetwork.connected(ConnectivityManager.TYPE_WIFI));
                shadow.setNetworkCapabilities(network, HostNetwork.capabilities(NetworkCapabilities.TRANSPORT_WIFI));
                shadow.setLinkProperties(network, link);
                JOINED.put(callback, ssid);
                System.out.println("[apklayer] wifi: joined " + ssid + " on " + joined[0] + " as " + joined[1]);
                main.post(() -> { callback.onAvailable(network); callback.onLinkPropertiesChanged(network, link); });
            } catch (Exception failure) {
                System.out.println("[apklayer] wifi: " + ssid + " not joined: " + failure);
                main.post(callback::onUnavailable);
            }
        }, "apklayer-wifi-join");
        joiner.setDaemon(true);
        joiner.start();
        return true;
    }

    /** The callback of a joined network is unregistered: the network goes (the host's connection is taken down). */
    static void unregistered(ConnectivityManager.NetworkCallback callback) {
        String ssid = JOINED.remove(callback);
        if (ssid == null) return;
        Thread leaver = new Thread(() -> {
            try { HubClient.current().wifi("leave", ssid, null, null); } catch (RuntimeException failure) { System.out.println("[apklayer] wifi: " + ssid + " not left: " + failure); }
        }, "apklayer-wifi-leave");
        leaver.setDaemon(true);
        leaver.start();
    }
}
