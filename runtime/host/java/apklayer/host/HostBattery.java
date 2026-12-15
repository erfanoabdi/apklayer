package apklayer.host;

import android.app.Application;
import android.content.Intent;
import android.os.BatteryManager;
import java.io.BufferedReader;
import java.io.File;
import java.io.IOException;
import java.io.InputStreamReader;
import java.nio.file.Files;
import java.nio.file.Path;
import org.robolectric.Shadows;

/**
 * The host's power supplies for BatteryManager and the sticky ACTION_BATTERY_CHANGED: the battery and mains entries of /sys/class/power_supply, or "no battery,
 * powered" (what a desktop is) without one. Changes arrive as the kernel's uevents (HostNetlink; `udevadm monitor` without it) (events, no polling).
 */
final class HostBattery {
    private HostBattery() {}

    record State(boolean present, int level, int status, int plugged, int voltageMv, int tempTenthsC) {}

    private static String read(File dir, String name) {
        try { return Files.readString(Path.of(dir.getPath(), name)).trim(); } catch (IOException none) { return null; }
    }

    static State read() {
        boolean present = false, mains = false, usb = false;
        int level = 100, status = BatteryManager.BATTERY_STATUS_UNKNOWN, voltage = 0, temp = 0;
        File[] supplies = new File("/sys/class/power_supply").listFiles();
        if (supplies != null) for (File supply : supplies) {
            String type = read(supply, "type");
            // a peripheral's battery (scope=Device: a wireless mouse, keyboard, headset, controller) is not the machine's power: reading one as the system
            // battery makes a desktop look like it runs on a discharging battery, and Play services then throttles its background sync to save "battery"
            if ("Battery".equals(type) && !"Device".equals(read(supply, "scope")) && !"0".equals(read(supply, "present"))) {
                present = true;
                String capacity = read(supply, "capacity"), state = read(supply, "status"), volts = read(supply, "voltage_now"), t = read(supply, "temp");
                if (capacity != null) level = Integer.parseInt(capacity);
                if (volts != null) voltage = (int) (Long.parseLong(volts) / 1000);
                if (t != null) temp = Integer.parseInt(t);
                status = state == null ? status : switch (state) {
                    case "Charging" -> BatteryManager.BATTERY_STATUS_CHARGING;
                    case "Discharging" -> BatteryManager.BATTERY_STATUS_DISCHARGING;
                    case "Full" -> BatteryManager.BATTERY_STATUS_FULL;
                    case "Not charging" -> BatteryManager.BATTERY_STATUS_NOT_CHARGING;
                    default -> BatteryManager.BATTERY_STATUS_UNKNOWN;
                };
            } else if ("Mains".equals(type) && "1".equals(read(supply, "online"))) mains = true;
            else if ("USB".equals(type) && "1".equals(read(supply, "online"))) usb = true;
        }
        int plugged = mains ? BatteryManager.BATTERY_PLUGGED_AC : usb ? BatteryManager.BATTERY_PLUGGED_USB : 0;
        if (!present) { plugged = BatteryManager.BATTERY_PLUGGED_AC; status = BatteryManager.BATTERY_STATUS_FULL; }  // a machine without a battery runs on mains, always full
        return new State(present, level, status, plugged, voltage, temp);
    }

    private static State current;

    /** Per app JVM: BatteryManager's properties follow the host (the sticky broadcast is the hub's, see installHub). */
    static void install(Application app) {
        applyProperties(app, read());
        watch(() -> applyProperties(app, read()), "apklayer-battery");
    }

    /** In the hub: the sticky ACTION_BATTERY_CHANGED every app's registerReceiver(null, filter) gets, and the power connected / disconnected broadcasts. */
    static void installHub(java.util.function.BiConsumer<Intent, Boolean> send) {
        publish(send, read());
        watch(() -> publish(send, read()), "apklayer-hub-battery");
    }

    private static void watch(Runnable changed, String name) {
        // on its own thread: a process launch in the app JVM takes ~1.1 s, which was on the start-up path
        Thread thread = new Thread(() -> {
            HostNetlink uevents = HostNetlink.open(HostNetlink.KOBJECT_UEVENT, HostNetlink.UEVENT_KERNEL);  // the kernel's uevents in this JVM: no `udevadm monitor` child
            if (uevents != null) {
                changed.run();  // a change while the socket was opening
                for (String event; (event = uevents.next()) != null; ) if (event.isEmpty() || event.contains("SUBSYSTEM=power_supply")) changed.run();
                return;
            }
            Process monitor;
            try { monitor = new ProcessBuilder(HostProcess.dying("udevadm", "monitor", "--udev", "--subsystem-match=power_supply")).redirectErrorStream(true).start(); }
            catch (IOException noUdev) { System.out.println("[apklayer] battery: no udevadm, the state is read once"); return; }
            try { Runtime.getRuntime().addShutdownHook(new Thread(monitor::destroy)); } catch (IllegalStateException shuttingDown) { monitor.destroy(); return; }
            changed.run();  // a change while the monitor was starting
            try (BufferedReader in = new BufferedReader(new InputStreamReader(monitor.getInputStream()))) {
                for (String line; (line = in.readLine()) != null; ) if (line.contains("power_supply")) changed.run();
            } catch (IOException ended) { /* stopped with the JVM */ }
        }, name);
        thread.setDaemon(true);
        thread.start();
    }

    private static synchronized void applyProperties(Application app, State next) {
        BatteryManager manager = app.getSystemService(BatteryManager.class);
        org.robolectric.shadows.ShadowBatteryManager shadow = Shadows.shadowOf(manager);
        shadow.setIntProperty(BatteryManager.BATTERY_PROPERTY_CAPACITY, next.level());
        shadow.setIsCharging(next.plugged() != 0 || next.status() == BatteryManager.BATTERY_STATUS_CHARGING || next.status() == BatteryManager.BATTERY_STATUS_FULL);
    }

    private static synchronized void publish(java.util.function.BiConsumer<Intent, Boolean> send, State next) {
        State previous = current;
        if (next.equals(previous)) return;
        current = next;
        send.accept(new Intent(Intent.ACTION_BATTERY_CHANGED).putExtra(BatteryManager.EXTRA_PRESENT, next.present()).putExtra(BatteryManager.EXTRA_LEVEL, next.level())
                .putExtra(BatteryManager.EXTRA_SCALE, 100).putExtra(BatteryManager.EXTRA_STATUS, next.status()).putExtra(BatteryManager.EXTRA_PLUGGED, next.plugged())
                .putExtra(BatteryManager.EXTRA_VOLTAGE, next.voltageMv()).putExtra(BatteryManager.EXTRA_TEMPERATURE, next.tempTenthsC())
                .putExtra(BatteryManager.EXTRA_HEALTH, BatteryManager.BATTERY_HEALTH_GOOD).putExtra(BatteryManager.EXTRA_TECHNOLOGY, "Li-ion"), true);
        if (previous != null && previous.plugged() == 0 && next.plugged() != 0) send.accept(new Intent(Intent.ACTION_POWER_CONNECTED), false);
        if (previous != null && previous.plugged() != 0 && next.plugged() == 0) send.accept(new Intent(Intent.ACTION_POWER_DISCONNECTED), false);
    }
}
