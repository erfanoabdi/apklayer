package apklayer.host;

import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.PackageParser;
import android.content.res.XmlResourceParser;
import android.hardware.usb.AccessoryFilter;
import android.hardware.usb.IUsbSerialReader;
import android.hardware.usb.UsbAccessory;
import android.hardware.usb.UsbManager;
import android.os.ParcelFileDescriptor;
import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.StandardProtocolFamily;
import java.net.UnixDomainSocketAddress;
import java.nio.ByteBuffer;
import java.nio.channels.Channels;
import java.nio.channels.SocketChannel;
import java.nio.charset.StandardCharsets;
import java.nio.file.FileSystems;
import java.nio.file.Path;
import java.nio.file.StandardWatchEventKinds;
import java.nio.file.WatchKey;
import java.nio.file.WatchService;
import java.util.ArrayList;
import java.util.List;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import org.xmlpull.v1.XmlPullParser;

/**
 * USB accessory mode (docs/ANDROID-AUTO.md "Wired"): this machine is the accessory, a car or other USB host the master. What UsbService does for it on a device:
 * the accessory (the host's six AOA strings, from apklayer-aoa's events connection on $XDG_RUNTIME_DIR/apklayer-aoa-<instance>.sock) with per package permissions,
 * ACTION_USB_ACCESSORY_ATTACHED/DETACHED broadcasts, on an attach the activity whose filter and accessory_filter meta-data match (after the person confirms), and
 * openAccessory: a socket pair whose hub end the hub relays to a data connection of the daemon (the bulk endpoints), the app end handed to the app.
 */
final class HubUsbAccessory {
    private final HubDirectory directory;
    private final HubPackages packages;
    private final java.nio.file.Path apps;
    private final Set<String> grants = ConcurrentHashMap.newKeySet();  // packages, until the accessory goes
    private final java.util.concurrent.ExecutorService dialogs = java.util.concurrent.Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "hub-accessory-dialogs"); t.setDaemon(true); return t; });
    private volatile String[] current;  // manufacturer, model, description, version, uri, serial

    HubUsbAccessory(HubDirectory directory, HubPackages packages, java.nio.file.Path apps) { this.directory = directory; this.packages = packages; this.apps = apps; }

    private static Path socket() {
        String run = System.getenv("XDG_RUNTIME_DIR"), id = System.getenv("APKLAYER_INSTANCE");
        return run == null || id == null ? null : Path.of(run, "apklayer-aoa-" + id + ".sock");  // the daemon of `apklayer --instance ID car usb on`
    }

    /** The daemon's events: connected whenever its socket exists (inotify on the runtime directory, no polling). */
    void watch() {
        Path socket = socket();
        if (socket == null) return;
        Thread thread = new Thread(() -> {
            try (WatchService created = FileSystems.getDefault().newWatchService()) {
                socket.getParent().register(created, StandardWatchEventKinds.ENTRY_CREATE);
                while (true) {
                    if (java.nio.file.Files.exists(socket)) follow(socket);  // returns when the daemon ends
                    WatchKey key = created.take();
                    key.pollEvents();
                    key.reset();
                }
            } catch (IOException | InterruptedException ended) { System.out.println("[apklayer-hub] usb accessory: no watch: " + ended); }
        }, "hub-usb-accessory");
        thread.setDaemon(true);
        thread.start();
    }

    private void follow(Path socket) {
        try (SocketChannel channel = SocketChannel.open(StandardProtocolFamily.UNIX)) {
            channel.connect(UnixDomainSocketAddress.of(socket));
            channel.write(ByteBuffer.wrap("events\n".getBytes(StandardCharsets.UTF_8)));
            BufferedReader in = new BufferedReader(new InputStreamReader(Channels.newInputStream(channel), StandardCharsets.UTF_8));
            for (String line; (line = in.readLine()) != null; ) {
                String[] parts = line.split("\t", -1);
                if (parts[0].equals("attach") && parts.length == 7) attached(java.util.Arrays.copyOfRange(parts, 1, 7));
                else if (parts[0].equals("detach")) detached();
            }
        } catch (IOException gone) { /* no daemon (yet) */ }
        detached();
    }

    /** UsbAccessory's constructor is hidden and differs between releases (the serial is a reader since Android 12): fill its parameters by type. */
    static UsbAccessory make(String[] s) {
        for (java.lang.reflect.Constructor<?> c : UsbAccessory.class.getDeclaredConstructors()) {
            Class<?>[] types = c.getParameterTypes();
            if (types.length != 6) continue;
            Object[] args = new Object[6];
            for (int i = 0; i < 6; i++) args[i] = types[i] == IUsbSerialReader.class ? new IUsbSerialReader.Stub() { @Override public String getSerial(String pkg) { return s[5]; } } : s[i];
            try { c.setAccessible(true); return (UsbAccessory) c.newInstance(args); } catch (ReflectiveOperationException failure) { /* the next one */ }
        }
        throw new IllegalStateException("no UsbAccessory constructor");
    }

    String[] get() { return current; }

    private synchronized void attached(String[] strings) {
        current = strings;
        UsbAccessory accessory = make(strings);
        System.out.println("[apklayer-hub] usb: accessory attached " + accessory);
        Intent intent = new Intent(UsbManager.ACTION_USB_ACCESSORY_ATTACHED).putExtra(UsbManager.EXTRA_ACCESSORY, accessory).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        directory.sendSystem(intent, false);
        dialogs.execute(() -> offer(accessory, intent));
    }

    private synchronized void detached() {
        String[] was = current;
        if (was == null) return;
        current = null;
        grants.clear();
        System.out.println("[apklayer-hub] usb: accessory detached");
        directory.sendSystem(new Intent(UsbManager.ACTION_USB_ACCESSORY_DETACHED).putExtra(UsbManager.EXTRA_ACCESSORY, make(was)), false);
    }

    /** hasPermission ({@code ask} false) and requestPermission ({@code ask} true: the person decides now; waits for the answer). */
    boolean permission(String pkg, boolean ask) {
        if (grants.contains(pkg)) return true;
        if (!ask || current == null) return false;
        String label = HubInstaller.labelOf(pkg, pkg);
        boolean yes;
        try { yes = dialogs.submit(() -> HubInstallDialog.forApp(pkg, () -> HubInstallDialog.ask("Allow " + label + " to access the USB accessory " + current[1] + "?", "The app gets the car's USB connection until it is unplugged.", "Allow", "Deny"))).get(); }
        catch (Exception interrupted) { return false; }
        if (yes && current != null) grants.add(pkg);
        System.out.println("[apklayer-hub] usb: " + pkg + (yes ? " may use " : " may not use ") + "the accessory");
        return yes && current != null;
    }

    /** The accessory's byte stream for a package that holds the permission: the app end of a socket pair, the hub end relayed to a data connection of the daemon; null otherwise. */
    ParcelFileDescriptor open(String pkg) {
        if (current == null || !grants.contains(pkg) || socket() == null) return null;
        try {
            SocketChannel channel = SocketChannel.open(StandardProtocolFamily.UNIX);
            channel.connect(UnixDomainSocketAddress.of(socket()));
            channel.write(ByteBuffer.wrap("data\n".getBytes(StandardCharsets.UTF_8)));
            ParcelFileDescriptor[] pair = ParcelFileDescriptor.createSocketPair();
            ParcelFileDescriptor hubEnd = pair[0];
            InputStream fromApp = new ParcelFileDescriptor.AutoCloseInputStream(hubEnd.dup());
            OutputStream toApp = new ParcelFileDescriptor.AutoCloseOutputStream(hubEnd);
            Runnable end = () -> {  // either side ends: both do (a blocked read does not wake on close, the shutdown wakes it)
                try { channel.close(); } catch (IOException ignored) { /* closing */ }
                try { android.system.Os.shutdown(hubEnd.getFileDescriptor(), android.system.OsConstants.SHUT_RDWR); } catch (Exception ignored) { /* closed already */ }
            };
            pump("hub-accessory-in", Channels.newInputStream(channel), toApp, end);
            pump("hub-accessory-out", fromApp, Channels.newOutputStream(channel), end);
            System.out.println("[apklayer-hub] usb: " + pkg + " opened the accessory");
            return pair[1];
        } catch (IOException noDaemon) { System.out.println("[apklayer-hub] usb: cannot open the accessory: " + noDaemon); return null; }
    }

    private static void pump(String name, InputStream in, OutputStream out, Runnable end) {
        Thread thread = new Thread(() -> {
            byte[] buffer = new byte[16384];
            try { for (int n; (n = in.read(buffer)) > 0; ) { out.write(buffer, 0, n); out.flush(); } } catch (IOException closed) { /* the other side went */ }
            end.run();
        }, name);
        thread.setDaemon(true);
        thread.start();
    }

    /** The activities whose USB_ACCESSORY_ATTACHED filter and accessory_filter match: one asks as UsbConfirmActivity does, several share a chooser; the pick gets the permission and the intent. */
    private void offer(UsbAccessory accessory, Intent intent) {
        List<String[]> found = new ArrayList<>();  // {package, activity class}
        for (String pkg : packages.installed()) {
            PackageParser.Package parsed;
            try { parsed = packages.get(pkg); } catch (RuntimeException unreadable) { continue; }
            if (parsed == null) continue;
            for (PackageParser.Activity activity : parsed.activities) {
                if (activity.intents.stream().noneMatch(filter -> filter.hasAction(UsbManager.ACTION_USB_ACCESSORY_ATTACHED))) continue;
                int xml = activity.metaData == null ? 0 : activity.metaData.getInt(UsbManager.ACTION_USB_ACCESSORY_ATTACHED);
                if (xml != 0 && matches(pkg, xml, accessory)) { found.add(new String[] {pkg, activity.info.name}); break; }
            }
        }
        if (found.isEmpty() || current == null) return;
        String[] pick;
        if (found.size() == 1) {
            String label = HubInstaller.labelOf(found.get(0)[0], found.get(0)[0]);
            pick = HubInstallDialog.forApp(found.get(0)[0], () -> HubInstallDialog.ask("Open " + label + " to handle " + accessory.getModel() + "?", "The app gets the car's USB connection.", "OK", "Cancel")) ? found.get(0) : null;
        } else {
            String[] labels = found.stream().map(f -> HubInstaller.labelOf(f[0], f[0])).toArray(String[]::new);
            int[] picked = {0};
            int button = HubInstallDialog.choose("Open " + accessory.getModel() + " with", "The app you pick gets the car's USB connection.", labels, picked, new String[] {"OK", "Cancel"}, new String[] {"yes", "no"});
            pick = button == 0 ? found.get(picked[0]) : null;
        }
        if (pick == null || current == null) return;
        grants.add(pick[0]);
        System.out.println("[apklayer-hub] usb: the accessory opens " + pick[0] + "/" + pick[1]);
        directory.startSystem(new Intent(intent).setComponent(new ComponentName(pick[0], pick[1])));
    }

    private boolean matches(String pkg, int xml, UsbAccessory accessory) {
        try (XmlResourceParser parser = HubUsb.xml(apps, pkg, xml)) {
            for (int event = parser.next(); event != XmlPullParser.END_DOCUMENT; event = parser.next())
                if (event == XmlPullParser.START_TAG && "usb-accessory".equals(parser.getName()) && AccessoryFilter.read(parser).matches(accessory)) return true;
        } catch (Exception unreadable) { System.out.println("[apklayer-hub] usb: accessory filter of " + pkg + " not readable: " + unreadable); }
        return false;
    }
}
