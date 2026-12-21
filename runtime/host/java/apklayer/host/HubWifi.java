package apklayer.host;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.TimeUnit;
import java.util.regex.Pattern;

/**
 * Joining a Wi-Fi network for an app (ConnectivityManager.requestNetwork with a WifiNetworkSpecifier: wireless Android Auto joins the car's access point,
 * docs/ANDROID-AUTO.md "Wireless"). On a host with a Wi-Fi interface NetworkManager does it (`nmcli device wifi connect`, which is its D-Bus API: polkit lets an
 * active local user do it); the answer is the interface and its IPv4 address. TEST MODE (APKLAYER_WIFI=test in the hub's environment, for hosts without Wi-Fi
 * hardware): nothing is joined, the "network" is the loopback interface, so a test car on the same machine is reached over TCP; it is logged as such.
 */
final class HubWifi {
    private static final Pattern SSID = Pattern.compile("[^\\p{Cntrl}]{1,32}"), BSSID = Pattern.compile("[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}"), KEY = Pattern.compile("[^\\p{Cntrl}]{8,63}");
    private final HubDirectory directory;

    HubWifi(HubDirectory directory) { this.directory = directory; }

    static boolean testMode() { return "test".equals(System.getenv("APKLAYER_WIFI")); }

    /** The first wireless interface of the host, or null. */
    static String interfaceName() {
        File[] all = new File("/sys/class/net").listFiles(f -> new File(f, "wireless").isDirectory());
        return all == null || all.length == 0 ? null : all[0].getName();
    }

    private void require(HubDirectory.Peer caller) {
        if (!directory.packages().holds(caller.name(), "android.permission.CHANGE_NETWORK_STATE") && !directory.packages().holds(caller.name(), "android.permission.CHANGE_WIFI_STATE"))
            throw new SecurityException(caller.name() + " holds no permission to change the network");
    }

    /** "join": {interface, IPv4 address} as "iface\taddress"; "leave": the network goes again (the connection is only taken down). */
    String call(HubDirectory.Peer caller, String op, String ssid, String bssid, String key) throws IOException {
        require(caller);
        if (ssid == null || !SSID.matcher(ssid).matches() || bssid != null && !BSSID.matcher(bssid).matches() || key != null && !KEY.matcher(key).matches())
            throw new IllegalArgumentException("Bad Wi-Fi network");
        if (testMode()) {
            System.out.println("[apklayer-hub] wifi: TEST MODE (APKLAYER_WIFI=test), no network joined for " + caller.name() + " (" + op + "): ssid=" + ssid + " bssid=" + bssid
                    + " key=" + (key == null ? 0 : key.length()) + " chars; the loopback stands in");
            return "lo\t127.0.0.1";
        }
        String iface = interfaceName();
        if (iface == null) throw new IOException("no Wi-Fi interface");
        if (op.equals("leave")) { run(List.of("nmcli", "connection", "down", "id", ssid), 20); return ""; }
        List<String> join = new ArrayList<>(List.of("nmcli", "--wait", "40", "device", "wifi", "connect", ssid, "password", key, "ifname", iface));
        if (bssid != null) join.addAll(List.of("bssid", bssid));
        System.out.println("[apklayer-hub] wifi: joining " + ssid + " on " + iface + " for " + caller.name());
        run(join, 60);
        String address = run(List.of("nmcli", "-g", "IP4.ADDRESS", "device", "show", iface), 10).strip().split("[/|\\s]")[0];
        if (address.isEmpty()) throw new IOException("joined " + ssid + " but " + iface + " has no IPv4 address");
        return iface + "\t" + address;
    }

    private static String run(List<String> command, int seconds) throws IOException {
        Process process = new ProcessBuilder(command).redirectErrorStream(true).start();
        try {
            byte[] out = process.getInputStream().readAllBytes();
            if (!process.waitFor(seconds, TimeUnit.SECONDS)) { process.destroy(); throw new IOException(command.get(0) + " timed out"); }
            String text = new String(out, StandardCharsets.UTF_8);
            if (process.exitValue() != 0) throw new IOException(command.get(0) + ": " + text.strip());
            return text;
        } catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); throw new IOException(interrupted); }
    }
}
