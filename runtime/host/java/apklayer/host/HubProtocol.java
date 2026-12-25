package apklayer.host;

import android.os.IBinder;
import android.os.Parcel;
import android.os.RemoteException;
import java.util.function.Consumer;
import java.util.function.Function;

/** Instance-directory protocol; framework Binder interfaces remain actual Binder objects. */
final class HubProtocol {
    static final String SERVICE = "apklayer.instance", DESCRIPTOR = "apklayer.IInstanceHub";
    static final String ENDPOINT = "apklayer.IAppEndpoint";
    /** REGISTER's refusal by a hub that is ending (HubStartup then waits for the next one). */
    static final String EXITING = "Instance hub is exiting";
    static final int REGISTER = 1, STATUS = 2, BIND = 3, UNBIND = 4, START = 5, STOP = 6;
    static final int REGISTER_RECEIVER = 7, UNREGISTER_RECEIVER = 8, BROADCAST = 9, FINISH_RECEIVER = 10, UNBROADCAST = 11,
            LIST_PROVIDERS = 12, GET_PROVIDER = 13, CHECK_PERMISSION = 14, NOTIFY_CHANGE = 15, GRANT_URI = 16, CHECK_URI = 17, START_ACTIVITY = 18, TAKE_LAUNCH = 19, START_SERVICE = 20, STOP_SERVICE = 21, SERVICE_STOPPED = 22, PI_GET = 23, PI_SEND = 24, PI_CANCEL = 25, PI_INFO = 26, NOTIFY_POST = 27, NOTIFY_CANCEL = 28, UID_OF_PID = 29, LIST_PACKAGES = 30, GET_PACKAGE = 31, INPUT_METHODS = 32,
            INSTALL_COMMIT = 33, INSTALL_PREAPPROVE = 34, UNINSTALL = 35, INSTALL_SOURCE = 36,  // the package installer (HubInstaller)
            RELAUNCH = 37,
            INSTALL_SESSION = 38,  // the PackageInstaller sessions (HubInstallSessions): {op, arguments}
            RESOLVE_ACTIVITY = 39,
            START_INPUT = 40, FINISH_INPUT = 41,
            HOST_SETTINGS = 42,  // {} -> the instance's host settings Bundle (HubHostSettings), pushed again on a change (ENDPOINT_CONFIGURATION)
            SETTINGS_CHANGED = 43,  // `apklayer settings set|unset` (the CLI, through servicetool call): {} -> the hub rereads the instance's overrides  // the input method binding (HubInputMethods): {IRemoteInputConnection, EditorInfo} / {}  // {intent} -> 1 when an installed app (or the installer's confirmation) handles it: startActivity's ActivityNotFoundException
            BLUETOOTH = 44,  // {address, uuid or RFCOMM channel, service name, secure} (all null: a session; no address: a server socket's listener) -> two descriptors to a BlueZ helper (HubBluetooth)
            USB_PERMISSION = 45,  // {device name, ask} -> whether the caller may open the USB device (HubUsb); ask: the person decides now
            GNSS = 46,  // {follow} -> true: a pipe of the gps fixes from the hub's one GNSS HAL client (HubGnss); false: the caller's pipes end (null)
            PI_SEND_FOR_RESULT = 47,  // {sender, fill-in, ResultReceiver, requesting activity's class} -> status: Activity.startIntentSenderForResult (an activity PendingIntent answers the receiver)
            ALARM_SET = 48,  // {operation (a hub PendingIntent), delay ms, interval ms}: HubScheduler fires it even when no app process runs
            ALARM_CANCEL = 49,  // {operation}
            JOB_SCHEDULE = 50,  // {JobInfo, delay ms}: HubScheduler has the app run the job (ENDPOINT_JOB) when due
            JOB_CANCEL = 51,  // {job id}
            PERMISSIONS_REQUEST = 52,  // {names} -> per name HostRuntimePermissions' GRANTED, DENIED_ONCE or DENIED: Activity.requestPermissions (HubPermissionPrompt asks)
            ROLE_REQUEST = 53,  // {role} -> whether the person makes the caller the role's holder (HubPermissionPrompt)
            AUDIO_MODE = 54,  // {mode, MODE_CURRENT to read} -> the instance's audio mode (HubCallAudio)
            AUDIO_COMMUNICATION_DEVICE = 55,  // {set, AudioDeviceAttributes or null} -> the communication device in force (HubCallAudio)
            NOTIFY_CHANNELS = 56,  // {op, arguments}: the caller's package's notification channels (HubNotificationChannels)
            JOB_RETRY = 57,  // {job id, system stop}: the run ended asking to be rescheduled; HubScheduler plans it after its backoff
            CONFIRM_CREDENTIAL = 58,  // {title, description, challenge} -> whether the person confirmed with the login password (HubLockScreen.confirm)
            MICROPHONE_MUTE = 59,  // {on} -> the microphone mute after the request (HubCallAudio: AudioService.setMicrophoneMute and its broadcast)
            BLUETOOTH_PIN = 60;  // {address, name, pairing variant, key} -> the PIN or passkey the person typed for a pairing BlueZ asked about ("yes" to a comparison), null when refused (HubBluetooth.pin)
    static final int AUTOFILL_COMMIT = 73;  // {AssistStructure of the window as it is now, or null: canceled}: the app's autofill session ended; the service may be offered a SaveRequest (HubAutofillSave)
    static final int AUTOFILL_FILL = 72;  // {AssistStructure, focused AutofillId} -> count, then {AutofillId, AutofillValue} of the dataset the person chose in the hub's picker (HubAutofill)
    static final int BLUETOOTH_ADAPTER = 71;  // {} -> the adapter's last state (bluez.py's adapter event, JSON) from the hub's own BlueZ client (HubBluetooth.adapter): no helper per app for a state read
    static final int MAY_END = 70;  // {status bits, HubTrim} -> whether the caller, an unneeded component host, ends now: nothing needed binds it
    static final int WIFI = 75;  // {op, ssid, bssid, key}: "join" -> "interface\taddress" of the network joined (a WifiNetworkSpecifier request; HubWifi), "leave" -> ""
    static final int USB_ACCESSORY = 74;  // {op, ask}: "get" -> 0, or 1 and the accessory's six strings; "permission" -> whether the caller may open it (ask: the person decides now); "open" -> its byte stream (HubUsbAccessory)
    static final int USB_OPEN = 69;  // {device name} -> the device node opened read-write by the hub (as the user: an app uid of the sandbox cannot), null without the caller's permission (HubUsb.open)
    static final int VPN = 68;  // {op}: "consent" -> whether the person lets the caller set up a VPN (HubVpn; asks once per app); "protect" {socket fd} -> whether the VPN's guard bound the owner's socket to the host's own interface; "disconnect" (the CLI, the manager) -> whether a VPN ended: its owner is revoked
    static final int EJECT_VOLUME = 64;  // {volume id} -> whether the drive is unmounted: StorageManager.unmount (HubVolumes.eject: the instance's processes holding files on it end first)
    static final int AUDIO_ACTIVITY = 67;  // {on}: the caller's process has a player or recorder started (PlayerBase's trackPlayer/playerEvent for AudioService; HubCallAudio.activity)
    static final int ISOLATED_OWNER = 66;  // {isolated uid} -> the package of the process that runs as it, null for none (getPackagesForUid, getNameForUid)
    static final int TOAST_SLOT = 99;  // {duration ms}: returns when the caller's toast may go on screen (one at a time over the instance, in call order: HubDirectory.toastSlot)
    static final int DATA_SIZES = 78;  // {packages} -> {bytes, cache bytes} of each one's data directory, which a sandboxed caller does not see
    static final int RAISE_APP = 77;  // {package}: its window comes forward (a screen it opened in another app closed)
    static final int PACKAGE_OP = 76;  // {op, package, observer}: force-stop, clear-data or clear-cache of a package (HubInstaller.packageOp)
    static final int NOTIFICATION_SETTINGS = 65;  // {} -> the app's notification settings page, shown by the hub; returns when the person closed it (HubPermissionPrompt.notificationSettings)
    static final int CANCEL_CREDENTIAL = 63;  // {} -> the caller's open credential question closes (BiometricPrompt's CancellationSignal; HubLockScreen.cancel)
    static final int RESTART_ON_DEATH = 62;  // {intent}: the caller's window process is ending; the hub starts that activity in a new one once the app shows no other window (HubActivities)
    static final int RUNNING_PROCESSES = 61;  // {} -> count, then {pid, process name, headless} per running process of the caller's app (getRunningAppProcesses, killProcess)
            // RELAUNCH: `apklayer run` of a running app (the CLI, through servicetool call): {package, intent file or ""} -> 0 delivered, 1 not running
    static final int ENDPOINT_BIND = 1, ENDPOINT_UNBIND = 2, ENDPOINT_START = 3, ENDPOINT_STOP = 4, ENDPOINT_GET_PROVIDER = 5, ENDPOINT_NOTIFY = 6, ENDPOINT_START_ACTIVITY = 7, ENDPOINT_EXIT_IF_IDLE = 8, ENDPOINT_PACKAGE_CHANGED = 9, ENDPOINT_CONFIGURATION = 10, ENDPOINT_JOB = 11,
            ENDPOINT_JOB_STOP = 12,  // {job id, JobParameters stop reason}: a constraint stopped holding (HostJobs.stop)
            ENDPOINT_CALL_AUDIO = 13,  // {mode, AudioDeviceAttributes or null}: another app changed the instance's audio mode or communication device (HubCallAudio)
            ENDPOINT_VOLUME = 14,  // {VolumeInfo in its new state, old state}: a removable drive came or went (HubVolumes, ShadowHostStorageManager.changed)
            ENDPOINT_STATUS = 15,  // {} -> what keeps this process (HubTrim's bits); not a use of it (ShadowHostRealBinder)
            ENDPOINT_END = 16,  // a component host bound only among unneeded processes: it ends (HubTrim)
            ENDPOINT_UI = 17,  // {arguments, fd} -> the text answer written to fd: `apklayer ui` (HostUiAutomation) in the window process; the CLI reaches the hub through its dump (HubDirectory.dump)
            ENDPOINT_RAISE = 18;  // {} -> the window comes forward
    private HubProtocol() {}
    static <T> T call(IBinder target, String descriptor, int code, Consumer<Parcel> write, Function<Parcel, T> read) {
        Parcel request = Parcel.obtain(), reply = Parcel.obtain();
        // a call to a binder of this process (the hub's own package, HubHost) is this process's, not the binder caller's it may run for: a local
        // transact keeps the calling identity, as on Android, where system_server clears it
        boolean local = target instanceof android.os.Binder;
        long identity = local ? android.os.Binder.clearCallingIdentity() : 0;
        try {
            request.writeInterfaceToken(descriptor); write.accept(request);
            if (!target.transact(code, request, reply, 0)) throw new IllegalStateException("Unknown hub transaction " + code);
            reply.readException(); return read.apply(reply);
        } catch (RemoteException failure) {
            throw new IllegalStateException("Instance hub disconnected", failure);
        } finally { if (local) android.os.Binder.restoreCallingIdentity(identity); request.recycle(); reply.recycle(); }
    }
}
