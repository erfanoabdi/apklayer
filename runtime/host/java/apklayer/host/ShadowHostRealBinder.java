package apklayer.host;

import android.os.Binder;
import android.os.Parcel;
import android.os.Process;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadow.api.Shadow;

/**
 * The framework's own Binder (transact, linkToDeath, calling identity) over the real binder JNI, not Robolectric's in-process stand-in. Every process has the desktop
 * user's Linux uid, so the calling uid is the app uid of the calling process: this one's for a local call, the hub's record for another app's pid, the uid in
 * the request header for a oneway call (no pid), the system uid (native services, libbinder patch 0007) for a pid the hub does not know.
 */
@Implements(value = Binder.class, callNativeMethodsByDefault = true, isInAndroidSdk = false)
public class ShadowHostRealBinder {
    private static final ThreadLocal<Boolean> RESOLVING = new ThreadLocal<>();
    private static final ThreadLocal<Integer> HEADER_UID = new ThreadLocal<>();
    private static final Map<Integer, Integer> APP_UIDS = new ConcurrentHashMap<>();
    private static final int SYST = 0x53595354, VNDR = 0x564e4452;  // libbinder's interface-token header words (Parcel.cpp kHeader)

    @RealObject private Binder real;

    @Implementation protected static int getCallingUid() {
        int pid = Binder.getCallingPid();
        if (pid == Process.myPid()) return Process.myUid();
        if (SANDBOXED) return kernelCallingUid();  // every process runs as its own uid (the hub and the services as 1000): the kernel's word, oneway calls too
        if (HubClient.connected() && pid == HubClient.current().hubPid()) return android.os.Process.SYSTEM_UID;  // the hub JVM stands for system_server
        if (pid == 0) {  // oneway: the kernel gives no calling pid; the sender's uid came in the request header (ShadowHostRealParcel)
            Integer sender = HEADER_UID.get();
            if (sender != null) return sender;
            // no header (a raw parcel, grpc-binder, native code): the app uid the sender gave the userspace binder (RealBinder.setSenderUid), else
            // nobody, not the desktop user's uid, which can be 1000, the system's
            int kernel = kernelCallingUid();
            return kernel >= Process.FIRST_APPLICATION_UID && kernel <= Process.LAST_APPLICATION_UID && kernel != linuxUid() ? kernel : Process.NOBODY_UID;
        }
        Integer known = APP_UIDS.get(pid);
        if (known != null) return known;
        int kernel = kernelUid(pid);
        if (kernel >= Process.FIRST_APPLICATION_UID && kernel <= Process.LAST_APPLICATION_UID && kernel != linuxUid()) { APP_UIDS.put(pid, kernel); return kernel; }  // never cache the shared desktop uid as an app identity
        if (Boolean.TRUE.equals(RESOLVING.get())) return ShadowHostProcess.ownUid();  // the hub call below went through a proxy transaction listener (MediaProvider's) that asks the calling uid again
        RESOLVING.set(true);
        int uid;
        try { uid = HubClient.connected() ? HubClient.current().uidOf(pid) : -1; }
        finally { RESOLVING.remove(); }
        if (uid < 0) return ShadowHostProcess.ownUid();
        APP_UIDS.put(pid, uid);
        return uid;
    }

    private static volatile int linuxUid = -1;
    /** This JVM's Linux uid (the desktop user's when unsandboxed): /proc/self's owner, not Os.getuid (Android's view). */
    private static int linuxUid() {
        if (linuxUid < 0) {
            try { linuxUid = (Integer) java.nio.file.Files.getAttribute(java.nio.file.Path.of("/proc/self"), "unix:uid"); }
            catch (java.io.IOException | RuntimeException unknown) { return -2; }
        }
        return linuxUid;
    }

    private static final boolean SANDBOXED = "1".equals(System.getenv("APKLAYER_SANDBOX"));

    /** The binder driver's sender euid of the current transaction (libbinder's calling identity, packed into the clearCallingIdentity token: uid in bits 32-62). */
    static int kernelCallingUid() {
        long token = Binder.clearCallingIdentity();
        Binder.restoreCallingIdentity(token);
        return (int) ((token >>> 32) & 0x7fffffffL);
    }

    /**
     * The effective uid of a process as this one's user namespace names it (/proc/<pid>/status), -1 if unknown. In the sandbox (cli/sandbox.cpp) every app
     * process runs as its own app uid, as the binder driver reports it: the calling pid is the kernel's, and so is its uid.
     */
    static int kernelUid(int pid) {
        try {
            for (String line : java.nio.file.Files.readAllLines(java.nio.file.Path.of("/proc/" + pid + "/status")))
                if (line.startsWith("Uid:")) return Integer.parseInt(line.split("\\s+")[2]);
        } catch (java.io.IOException | RuntimeException gone) { /* ended, or no /proc */ }
        return -1;
    }

    /**
     * Every incoming transaction (from the JNI): a oneway request's sender is read from its header here, as the kernel's sender uid is known before any code
     * runs; ActivityThread's ApplicationThread and Binder's own accounting ask getCallingUid before the stub's enforceInterface reads the work source.
     */
    @Implementation protected boolean execTransact(int code, long dataObj, long replyObj, int flags) {
        boolean use = !(real instanceof HubEndpoint && code == HubProtocol.ENDPOINT_STATUS);  // the hub asking what keeps a process is no use of it
        if (use) IN_FLIGHT.incrementAndGet();
        if (!(real instanceof HubEndpoint) && hasBinders(dataObj)) LAST_CALLBACK = System.nanoTime();
        Integer previous = HEADER_UID.get();
        HEADER_UID.set(Binder.getCallingPid() == 0 ? headerUid(dataObj) : null);
        try { return (Boolean) EXEC_TRANSACT.invoke(real, code, dataObj, replyObj, flags); }
        catch (java.lang.reflect.InvocationTargetException failed) { throw sneaky(failed.getCause()); }
        catch (IllegalAccessException impossible) { throw new IllegalStateException(impossible); }
        finally { HEADER_UID.set(previous); if (use) { LAST_TRANSACTION = System.nanoTime(); IN_FLIGHT.decrementAndGet(); } }
    }

    /** When a call to an app's own binder last carried a binder (a callback the service may answer later), and how long the process then stays after its last service ends (Services.exitIfIdle). */
    static volatile long LAST_CALLBACK = System.nanoTime() - 3_600_000_000_000L;
    static final long CALLBACK_HELD_MS = 30_000;

    private static boolean hasBinders(long dataObj) {
        Parcel data;
        try { data = (Parcel) OBTAIN.invoke(null, dataObj); }
        catch (ReflectiveOperationException failed) { throw new IllegalStateException(failed); }
        try { return data.hasBinders(); } finally { data.recycle(); }
    }

    /** Incoming transactions being served, and when the last one ended: a component host with neither for a while is idle (ComponentHost). */
    static final java.util.concurrent.atomic.AtomicInteger IN_FLIGHT = new java.util.concurrent.atomic.AtomicInteger();
    static volatile long LAST_TRANSACTION = System.nanoTime();

    // looked up once: this runs for every transaction a process gets (Shadow.directlyOn looks the method up on each call)
    private static final java.lang.reflect.Method EXEC_TRANSACT = accessible(Binder.class, Shadow.directMethodName("android.os.Binder", "execTransact"), int.class, long.class, long.class, int.class);
    private static final java.lang.reflect.Method OBTAIN = accessible(Parcel.class, "obtain", long.class);

    private static java.lang.reflect.Method accessible(Class<?> type, String name, Class<?>... parameters) {
        try { java.lang.reflect.Method method = type.getDeclaredMethod(name, parameters); method.setAccessible(true); return method; }
        catch (NoSuchMethodException missing) { throw new IllegalStateException(missing); }
    }

    @SuppressWarnings("unchecked")
    private static <T extends Throwable> RuntimeException sneaky(Throwable failure) throws T { throw (T) failure; }

    /** The work-source uid of an interface-token header (strict-mode policy, work source, header word, descriptor), or null without one. */
    private static Integer headerUid(long dataObj) {
        Parcel data;
        try { data = (Parcel) OBTAIN.invoke(null, dataObj); }
        catch (ReflectiveOperationException failed) { throw new IllegalStateException(failed); }
        int at = data.dataPosition();
        try {
            if (data.dataAvail() < 12) return null;
            data.readInt();
            int uid = data.readInt(), header = data.readInt();
            return (header == SYST || header == VNDR) && uid >= 0 ? uid : null;
        } finally { data.setDataPosition(at); data.recycle(); }
    }
}
