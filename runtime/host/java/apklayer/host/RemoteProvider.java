package apklayer.host;

import android.content.AttributionSource;
import android.content.ContentProvider;
import android.content.ContentProviderOperation;
import android.content.ContentProviderResult;
import android.content.ContentResolver;
import android.content.ContentValues;
import android.content.Context;
import android.content.IContentProvider;
import android.content.OperationApplicationException;
import android.content.res.AssetFileDescriptor;
import android.database.Cursor;
import android.net.Uri;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.os.DeadObjectException;
import android.os.IBinder;
import android.os.ICancellationSignal;
import android.os.ParcelFileDescriptor;
import android.os.RemoteException;
import java.io.FileNotFoundException;
import java.util.ArrayList;
import org.robolectric.util.ReflectionHelpers;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * A provider of another app, as this app's ContentResolver sees it: registered under the authority, every call goes to the real IContentProvider (the provider's own
 * ContentProvider.Transport in its own process, fetched through the hub, which starts that process when it is not running). The calls are the ones ContentProviderClient
 * makes; the class itself is not used because Robolectric replaces its methods with calls to an in-process provider.
 */
final class RemoteProvider extends ContentProvider {
    private interface Op<T> { T run(IContentProvider provider, AttributionSource source) throws RemoteException, FileNotFoundException, OperationApplicationException; }

    private final Context context;
    private final String authority;
    private final String readPermission, writePermission;
    private IContentProvider provider;

    private final java.util.function.Supplier<IBinder> source;  // the provider's binder: from the hub (an app), or the hub's own registry (the hub, HubBootSettings)

    RemoteProvider(Context context, String authority, String readPermission, String writePermission) {
        this(context, authority, readPermission, writePermission,
                () -> HubProtocol.call(HubClient.current().binder(), HubProtocol.DESCRIPTOR, HubProtocol.GET_PROVIDER, request -> request.writeString(authority), reply -> reply.readStrongBinder()));
    }

    RemoteProvider(Context context, String authority, String readPermission, String writePermission, java.util.function.Supplier<IBinder> source) {
        this.context = context; this.authority = authority; this.readPermission = readPermission; this.writePermission = writePermission; this.source = source;
        ReflectionHelpers.setField(ContentProvider.class, this, "mContext", context);
        ReflectionHelpers.setField(ContentProvider.class, this, "mCallingAttributionSource", new ThreadLocal<AttributionSource>());
        ReflectionHelpers.setField(ContentProvider.class, this, "mAuthority", authority);
        ReflectionHelpers.setField(ContentProvider.class, this, "mMyUid", android.os.Process.myUid());  // as attachInfo sets it: this app's own calls pass its Transport; the provider's app checks them
        ReflectionHelpers.setField(ContentProvider.class, this, "mAuthorities", new String[] {authority});  // the Transport of the resolver's side validates uris against it
    }

    /**
     * Every app JVM runs as the same Linux uid, so the provider's own check ("the caller has my uid") always passes: the calling app's grants are checked here, as
     * ContentProvider.Transport would for another uid (through the hub: it knows permissions other apps declare). In Transport's order: the permission first
     * (this app's answer kept, see held), then a uri grant (asked each time: grants come and go with intents).
     */
    private void enforce(String permission, boolean write, Uri uri) {
        if (permission == null || held(permission) || (uri != null && HubClient.current().uriGranted(uri, write ? 2 : 1))) return;
        throw new SecurityException("Permission Denial: " + (write ? "writing " : "reading ") + authority + " requires " + permission + ", or grantUriPermission()");
    }

    // Whether this app holds a permission, as the hub answered (each answer was a hub call per query). What the answer depends on: the installed packages
    // (their declarations and requests: packagesChanged, from the hub's ENDPOINT_PACKAGE_CHANGED before the package broadcasts) and the runtime permission
    // files (the prompt's answers, the manager's grant and revoke, the end of a one-time grant: their stamp); kept until one of them changes.
    private static final java.util.Map<String, Boolean> HELD = new java.util.concurrent.ConcurrentHashMap<>();
    private static final java.util.concurrent.atomic.AtomicLong generation = new java.util.concurrent.atomic.AtomicLong();
    private static volatile String heldStamp;

    static void packagesChanged() { generation.incrementAndGet(); HELD.clear(); }

    private static boolean held(String permission) {
        String stamp = permissionFiles();
        long before = generation.get();
        if (stamp != null && stamp.equals(heldStamp)) { Boolean known = HELD.get(permission); if (known != null) return known; }
        boolean answer = HubClient.current().checkPermission(android.os.Process.myPid(), android.os.Process.myUid(), permission) == android.content.pm.PackageManager.PERMISSION_GRANTED;
        if (stamp == null) return answer;
        synchronized (HELD) {
            if (!stamp.equals(heldStamp)) { HELD.clear(); heldStamp = stamp; }
            if (generation.get() == before && stamp.equals(permissionFiles())) HELD.put(permission, answer);  // nothing changed while the hub answered
        }
        return answer;
    }

    /** Modification time, size and inode of the runtime permission files (HostRuntimePermissions writes each anew); null when they cannot be seen. */
    private static String permissionFiles() {
        StringBuilder stamp = new StringBuilder();
        for (String name : new String[] {HostRuntimePermissions.GRANTED_FILE, HostRuntimePermissions.REVOKED_FILE, HostRuntimePermissions.ONCE_FILE}) {
            java.nio.file.Path file = HostRuntimePermissions.file(name);
            if (file == null) return null;
            try {
                var a = java.nio.file.Files.readAttributes(file, java.nio.file.attribute.BasicFileAttributes.class);
                stamp.append(a.lastModifiedTime().to(java.util.concurrent.TimeUnit.NANOSECONDS)).append('/').append(a.size()).append('/').append(a.fileKey()).append(';');
            } catch (java.nio.file.NoSuchFileException none) { stamp.append("-;"); }
            catch (java.io.IOException | SecurityException unseen) { return null; }
        }
        return stamp.toString();
    }

    private synchronized IContentProvider provider(boolean fresh) {
        if (provider != null && !fresh) return provider;
        IBinder binder = source.get();
        if (binder == null) throw new IllegalArgumentException("Unknown provider " + authority);
        provider = android.content.ContentProviderNative.asInterface(binder);
        return provider;
    }

    /** One try, and one more with a fresh connection when the provider's process died in between (the hub starts it again). */
    private <T> T call(Op<T> operation) throws FileNotFoundException, OperationApplicationException {
        for (int attempt = 0; ; attempt++) {
            try { return operation.run(provider(attempt > 0), context.getAttributionSource()); }
            catch (DeadObjectException dead) { if (attempt > 0) throw new IllegalStateException("Provider " + authority + " died", dead); }
            catch (RemoteException failure) { throw new IllegalStateException("Provider " + authority + " failed", failure); }
        }
    }

    private <T> T plain(Op<T> operation) {
        try { return call(operation); }
        catch (FileNotFoundException | OperationApplicationException checked) { throw new IllegalStateException(checked); }
    }

    private static Bundle sql(String selection, String[] args, String sort) {
        return ReflectionHelpers.callStaticMethod(ContentResolver.class, "createSqlQueryBundle", ClassParameter.from(String.class, selection),
                ClassParameter.from(String[].class, args), ClassParameter.from(String.class, sort));
    }

    @Override public boolean onCreate() { return true; }
    @Override public Cursor query(Uri uri, String[] projection, String selection, String[] selectionArgs, String sortOrder) {
        return query(uri, projection, sql(selection, selectionArgs, sortOrder), null);
    }
    @Override public Cursor query(Uri uri, String[] projection, Bundle queryArgs, CancellationSignal signal) {
        enforce(readPermission, false, uri);
        return plain((p, source) -> {
            ICancellationSignal remote = null;
            if (signal != null) { signal.throwIfCanceled(); remote = p.createCancellationSignal(); signal.setRemote(remote); }
            return p.query(source, uri, projection, queryArgs, remote);
        });
    }
    @Override public String getType(Uri uri) { enforce(readPermission, false, uri); return plain((p, source) -> p.getType(source, uri)); }
    @Override public Uri insert(Uri uri, ContentValues values) { enforce(writePermission, true, uri); return plain((p, source) -> p.insert(source, uri, values, null)); }
    @Override public int bulkInsert(Uri uri, ContentValues[] values) { enforce(writePermission, true, uri); return plain((p, source) -> p.bulkInsert(source, uri, values)); }
    @Override public int delete(Uri uri, String selection, String[] selectionArgs) { enforce(writePermission, true, uri); return plain((p, source) -> p.delete(source, uri, sql(selection, selectionArgs, null))); }
    @Override public int update(Uri uri, ContentValues values, String selection, String[] selectionArgs) {
        enforce(writePermission, true, uri);
        return plain((p, source) -> p.update(source, uri, values, sql(selection, selectionArgs, null)));
    }
    @Override public Bundle call(String method, String arg, Bundle extras) { return call(authority, method, arg, extras); }
    @Override public Bundle call(String authority, String method, String arg, Bundle extras) { return plain((p, source) -> p.call(source, authority, method, arg, extras)); }
    @Override public ParcelFileDescriptor openFile(Uri uri, String mode) throws FileNotFoundException {
        enforce(mode.contains("w") ? writePermission : readPermission, mode.contains("w"), uri);
        try { return call((p, source) -> p.openFile(source, uri, mode, null)); } catch (OperationApplicationException impossible) { throw new IllegalStateException(impossible); }
    }
    @Override public AssetFileDescriptor openAssetFile(Uri uri, String mode) throws FileNotFoundException {
        enforce(mode.contains("w") ? writePermission : readPermission, mode.contains("w"), uri);
        try { return call((p, source) -> p.openAssetFile(source, uri, mode, null)); } catch (OperationApplicationException impossible) { throw new IllegalStateException(impossible); }
    }
    @Override public String[] getStreamTypes(Uri uri, String mimeTypeFilter) { return plain((p, source) -> p.getStreamTypes(source, uri, mimeTypeFilter)); }
    @Override public ContentProviderResult[] applyBatch(ArrayList<ContentProviderOperation> operations) throws OperationApplicationException {
        try { return call((p, source) -> p.applyBatch(source, authority, operations)); } catch (FileNotFoundException impossible) { throw new IllegalStateException(impossible); }
    }
    // oneway with a callback, as ContentResolver.canonicalize/uncanonicalize call them
    @Override public Uri canonicalize(Uri url) { return async((p, source, callback) -> p.canonicalizeAsync(source, url, callback)); }
    @Override public Uri uncanonicalize(Uri url) { return async((p, source, callback) -> p.uncanonicalizeAsync(source, url, callback)); }

    private interface AsyncOp { void run(IContentProvider provider, AttributionSource source, android.os.RemoteCallback callback) throws RemoteException; }

    private Uri async(AsyncOp operation) {
        java.util.concurrent.CompletableFuture<Bundle> answer = new java.util.concurrent.CompletableFuture<>();
        plain((p, source) -> { operation.run(p, source, new android.os.RemoteCallback(answer::complete)); return null; });
        Bundle result;
        try { result = answer.get(20, java.util.concurrent.TimeUnit.SECONDS); }  // ContentResolver.CONTENT_PROVIDER_TIMEOUT_MILLIS
        catch (java.util.concurrent.TimeoutException | InterruptedException | java.util.concurrent.ExecutionException failure) { throw new IllegalStateException("Provider " + authority + " did not answer", failure); }
        android.os.ParcelableException error = result.getParcelable(ContentResolver.REMOTE_CALLBACK_ERROR, android.os.ParcelableException.class);
        if (error != null && error.getCause() instanceof RuntimeException thrown) throw thrown;
        if (error != null) throw new IllegalStateException(error.getCause());
        return result.getParcelable(ContentResolver.REMOTE_CALLBACK_RESULT, Uri.class);
    }
}
