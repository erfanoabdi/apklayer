package apklayer.host;

import android.app.PendingIntent;
import android.app.slice.Slice;
import android.app.slice.SliceItem;
import android.content.ComponentName;
import android.content.Intent;
import android.content.pm.SigningInfo;
import android.credentials.CreateCredentialRequest;
import android.credentials.CreateCredentialResponse;
import android.credentials.GetCredentialRequest;
import android.credentials.GetCredentialResponse;
import android.credentials.ICreateCredentialCallback;
import android.credentials.ICredentialManager;
import android.credentials.IGetCredentialCallback;
import android.os.Binder;
import android.os.ICancellationSignal;
import android.service.credentials.Action;
import android.service.credentials.BeginCreateCredentialRequest;
import android.service.credentials.BeginCreateCredentialResponse;
import android.service.credentials.BeginGetCredentialOption;
import android.service.credentials.BeginGetCredentialRequest;
import android.service.credentials.BeginGetCredentialResponse;
import android.service.credentials.CallingAppInfo;
import android.service.credentials.CreateEntry;
import android.service.credentials.CredentialEntry;
import android.service.credentials.CredentialProviderService;
import android.service.credentials.IBeginCreateCredentialCallback;
import android.service.credentials.IBeginGetCredentialCallback;
import android.service.credentials.ICredentialProviderService;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;

/**
 * The instance's "credential" service (CredentialManagerService): the framework's CredentialManager in each app runs unchanged over this ICredentialManager.
 * The provider is the one package the person chose (`apklayer settings set credential-provider <package>[/<class>]`, a CredentialProviderService behind
 * BIND_CREDENTIAL_PROVIDER_SERVICE), bound as HubAutofill binds its service. A request becomes a Begin request with the caller's CallingAppInfo (registered
 * package and its signing certificate); the provider's entries (slices that carry a title and a PendingIntent) are shown in the hub's dialog outside the app
 * (HubInstallDialog); the picked entry's PendingIntent is started for a result through the hub with the provider request as extra, and its answer
 * (EXTRA_GET_CREDENTIAL_RESPONSE, EXTRA_CREATE_CREDENTIAL_RESPONSE, or an authentication action's BeginGetCredentialResponse) goes back to the app.
 * shortcut: one provider, no remote entries, no prepare/candidate calls, no credential descriptions.
 */
final class HubCredentials extends ICredentialManager.Stub {
    static final String SERVICE = "credential", ACTION = CredentialProviderService.SERVICE_INTERFACE, PERMISSION = "android.permission.BIND_CREDENTIAL_PROVIDER_SERVICE";
    private static final long WAIT_S = 45;
    private static final String GET_CANCELED = "android.credentials.GetCredentialException.TYPE_USER_CANCELED", GET_NONE = "android.credentials.GetCredentialException.TYPE_NO_CREDENTIAL",
            CREATE_CANCELED = "android.credentials.CreateCredentialException.TYPE_USER_CANCELED", CREATE_NONE = "android.credentials.CreateCredentialException.TYPE_NO_CREATE_OPTIONS";

    private final HubDirectory directory;
    private final HubAutofill autofill;

    private HubCredentials(HubDirectory directory, HubAutofill autofill) { this.directory = directory; this.autofill = autofill; }

    static void publish(HubDirectory directory) {
        if (!RealBinder.publish(SERVICE, new HubCredentials(directory, directory.autofill()))) System.out.println("[apklayer-hub] cannot publish " + SERVICE);
    }

    private ComponentName provider() { return autofill.resolve(HubHostSettings.setting("credential-provider"), ACTION, PERMISSION); }

    private CallingAppInfo info(HubDirectory.Peer caller, String origin) {
        android.content.pm.SigningDetails details = HostCertificate.details(caller.name());
        SigningInfo signing = new SigningInfo();  // Robolectric's shadow of SigningInfo keeps the signers and parcels them itself (ShadowHostPackageManager)
        org.robolectric.Shadows.shadowOf(signing).setSignatures(details.getSignatures());
        org.robolectric.Shadows.shadowOf(signing).setPastSigningCertificates(details.getPastSigningCertificates());
        return new CallingAppInfo(caller.name(), signing, origin);
    }

    /** A request as its own parcel gives it back: the Bundles in it stay lazy views of the transaction's parcel, which is gone once the call returns (the work runs in a thread of its own). */
    private static <T extends android.os.Parcelable> T own(T request, android.os.Parcelable.Creator<T> creator) {
        android.os.Parcel parcel = android.os.Parcel.obtain();
        try {
            request.writeToParcel(parcel, 0);
            parcel.setDataPosition(0);
            T copy = creator.createFromParcel(parcel);
            if (copy instanceof GetCredentialRequest get) { get.getData().size(); for (android.credentials.CredentialOption o : get.getCredentialOptions()) { o.getCredentialRetrievalData().size(); o.getCandidateQueryData().size(); } }
            if (copy instanceof CreateCredentialRequest create) { create.getCredentialData().size(); create.getCandidateQueryData().size(); }
            return copy;
        } finally { parcel.recycle(); }
    }

    private static void daemon(String name, Runnable work) { Thread t = new Thread(work, name); t.setDaemon(true); t.start(); }

    @Override public ICancellationSignal executeGetCredential(GetCredentialRequest request, IGetCredentialCallback callback, String callingPackage) {
        HubDirectory.Peer caller = directory.peerByPid(Binder.getCallingPid());
        GetCredentialRequest mine = own(request, GetCredentialRequest.CREATOR);
        daemon("hub-credential-get", () -> {
            try { get(caller, mine, callback); }
            catch (Exception failed) { System.out.println("[apklayer-hub] credential get: " + failed); fail(callback, GET_NONE, String.valueOf(failed)); }
        });
        return null;
    }

    @Override public ICancellationSignal executeCreateCredential(CreateCredentialRequest request, ICreateCredentialCallback callback, String callingPackage) {
        HubDirectory.Peer caller = directory.peerByPid(Binder.getCallingPid());
        CreateCredentialRequest mine = own(request, CreateCredentialRequest.CREATOR);
        daemon("hub-credential-create", () -> {
            try { create(caller, mine, callback); }
            catch (Exception failed) { System.out.println("[apklayer-hub] credential create: " + failed); fail(callback, CREATE_NONE, String.valueOf(failed)); }
        });
        return null;
    }

    private void get(HubDirectory.Peer caller, GetCredentialRequest request, IGetCredentialCallback callback) throws Exception {
        ComponentName provider = provider();
        if (caller == null || provider == null) { fail(callback, GET_NONE, "no credential provider"); return; }
        CallingAppInfo info = info(caller, request.getOrigin());
        List<BeginGetCredentialOption> options = new ArrayList<>();
        for (android.credentials.CredentialOption option : request.getCredentialOptions())
            options.add(new BeginGetCredentialOption(String.valueOf(options.size()), option.getType(), option.getCandidateQueryData()));
        BeginGetCredentialRequest begin = new BeginGetCredentialRequest.Builder().setCallingAppInfo(info).setBeginGetCredentialOptions(options).build();
        try (HubAutofill.Link link = autofill.new Link(provider, ACTION)) {
            CompletableFuture<BeginGetCredentialResponse> answer = new CompletableFuture<>();
            ICredentialProviderService.Stub.asInterface(link.binder).onBeginGetCredential(begin, new IBeginGetCredentialCallback.Stub() {
                @Override public void onSuccess(BeginGetCredentialResponse response) { answer.complete(response); }
                @Override public void onFailure(String type, CharSequence message) { answer.complete(null); }
                @Override public void onCancellable(ICancellationSignal signal) {}
            });
            BeginGetCredentialResponse response = answer.get(WAIT_S, TimeUnit.SECONDS);
            Intent fillIn = new Intent().putExtra(CredentialProviderService.EXTRA_GET_CREDENTIAL_REQUEST, new android.service.credentials.GetCredentialRequest(info, request.getCredentialOptions()))
                    .putExtra(CredentialProviderService.EXTRA_BEGIN_GET_CREDENTIAL_REQUEST, begin);
            for (int round = 0; round < 3 && response != null; round++) {  // an authentication action answers with the entries
                List<Slice> rows = new ArrayList<>();
                for (CredentialEntry entry : response.getCredentialEntries()) rows.add(entry.getSlice());
                for (Action action : response.getActions()) rows.add(action.getSlice());
                for (Action action : response.getAuthenticationActions()) rows.add(action.getSlice());
                PendingIntent picked = pick(caller, provider, "Sign in", rows);
                if (picked == null) { fail(callback, rows.isEmpty() ? GET_NONE : GET_CANCELED, "no credential chosen"); return; }
                Intent result = autofill.sendFor(caller, picked.getTarget().asBinder(), fillIn);
                BeginGetCredentialResponse again = result == null ? null : result.getParcelableExtra(CredentialProviderService.EXTRA_BEGIN_GET_CREDENTIAL_RESPONSE, BeginGetCredentialResponse.class);
                GetCredentialResponse chosen = result == null ? null : result.getParcelableExtra(CredentialProviderService.EXTRA_GET_CREDENTIAL_RESPONSE, GetCredentialResponse.class);
                if (chosen != null) {
                    System.out.println("[apklayer-hub] credential for " + caller.name() + ": " + chosen.getCredential().getType() + " from " + provider.getPackageName());
                    callback.onResponse(chosen);
                    return;
                }
                if (again == null) { fail(callback, GET_CANCELED, "the provider gave no credential"); return; }
                response = again;
            }
            fail(callback, GET_NONE, "no credential");
        }
    }

    private void create(HubDirectory.Peer caller, CreateCredentialRequest request, ICreateCredentialCallback callback) throws Exception {
        ComponentName provider = provider();
        if (caller == null || provider == null) { fail(callback, CREATE_NONE, "no credential provider"); return; }
        CallingAppInfo info = info(caller, request.getOrigin());
        BeginCreateCredentialRequest begin = new BeginCreateCredentialRequest(request.getType(), request.getCandidateQueryData(), info);
        try (HubAutofill.Link link = autofill.new Link(provider, ACTION)) {
            CompletableFuture<BeginCreateCredentialResponse> answer = new CompletableFuture<>();
            ICredentialProviderService.Stub.asInterface(link.binder).onBeginCreateCredential(begin, new IBeginCreateCredentialCallback.Stub() {
                @Override public void onSuccess(BeginCreateCredentialResponse response) { answer.complete(response); }
                @Override public void onFailure(String type, CharSequence message) { answer.complete(null); }
                @Override public void onCancellable(ICancellationSignal signal) {}
            });
            BeginCreateCredentialResponse response = answer.get(WAIT_S, TimeUnit.SECONDS);
            List<Slice> rows = new ArrayList<>();
            if (response != null) for (CreateEntry entry : response.getCreateEntries()) rows.add(entry.getSlice());
            PendingIntent picked = pick(caller, provider, "Save a " + shortType(request.getType()) + " to", rows);
            if (picked == null) { fail(callback, rows.isEmpty() ? CREATE_NONE : CREATE_CANCELED, "nothing chosen"); return; }
            Intent fillIn = new Intent().putExtra(CredentialProviderService.EXTRA_CREATE_CREDENTIAL_REQUEST,
                    new android.service.credentials.CreateCredentialRequest(info, request.getType(), request.getCredentialData()));
            Intent result = autofill.sendFor(caller, picked.getTarget().asBinder(), fillIn);
            CreateCredentialResponse created = result == null ? null : result.getParcelableExtra(CredentialProviderService.EXTRA_CREATE_CREDENTIAL_RESPONSE, CreateCredentialResponse.class);
            if (created == null) { fail(callback, CREATE_CANCELED, "the provider saved nothing"); return; }
            System.out.println("[apklayer-hub] credential created for " + caller.name() + ": " + request.getType() + " in " + provider.getPackageName());
            callback.onResponse(created);
        }
    }

    private static String shortType(String type) { return type.substring(type.lastIndexOf('.') + 1).replace("TYPE_", "").replace('_', ' ').toLowerCase(); }

    /** The person's choice among the provider's rows (the dialog is the hub's; the app does not see it): the row's PendingIntent, null for none. */
    private PendingIntent pick(HubDirectory.Peer caller, ComponentName provider, String verb, List<Slice> rows) throws Exception {
        List<String> labels = new ArrayList<>();
        List<PendingIntent> intents = new ArrayList<>();
        for (Slice row : rows) {
            PendingIntent intent = action(row);
            if (intent == null) continue;
            intents.add(intent);
            labels.add(text(row, new StringBuilder()).toString().trim());
        }
        if (intents.isEmpty()) return null;
        String app = HubInstaller.labelOf(caller.name(), caller.name()), name = HubInstaller.labelOf(provider.getPackageName(), provider.getPackageName());
        int[] picked = {0};
        int button = autofill.dialog(caller.name(), () -> HubInstallDialog.choose(verb + " " + app + " with " + name + "?", "Asked by " + caller.name() + " (" + caller.appUid() + "). The app does not see this list.",
                labels.toArray(new String[0]), picked, new String[] {"Continue", "Cancel"}, new String[] {"yes", "no"}));
        System.out.println("[apklayer-hub] credential for " + caller.name() + ": " + labels.size() + " rows, " + (button == 0 ? "picked " + labels.get(picked[0]) : "none picked"));
        return button == 0 ? intents.get(picked[0]) : null;
    }

    /** The PendingIntent an entry's slice carries (androidx puts it in an action item, possibly in a sub-slice). */
    private static PendingIntent action(Slice slice) {
        for (SliceItem item : slice.getItems()) {
            if (SliceItem.FORMAT_ACTION.equals(item.getFormat()) && item.getAction() != null) return item.getAction();
            PendingIntent inner = SliceItem.FORMAT_SLICE.equals(item.getFormat()) || SliceItem.FORMAT_ACTION.equals(item.getFormat()) ? action(item.getSlice()) : null;
            if (inner != null) return inner;
        }
        return null;
    }

    private static StringBuilder text(Slice slice, StringBuilder out) {
        for (SliceItem item : slice.getItems()) {
            if (SliceItem.FORMAT_TEXT.equals(item.getFormat()) && item.getText() != null && item.getText().length() > 0) out.append(out.length() == 0 ? "" : " - ").append(item.getText());
            else if (SliceItem.FORMAT_SLICE.equals(item.getFormat())) text(item.getSlice(), out);
        }
        return out;
    }

    private static void fail(IGetCredentialCallback callback, String type, String message) {
        try { callback.onError(type, message); } catch (android.os.RemoteException gone) { /* the app is gone */ }
    }

    private static void fail(ICreateCredentialCallback callback, String type, String message) {
        try { callback.onError(type, message); } catch (android.os.RemoteException gone) { /* the app is gone */ }
    }

    @Override public boolean isServiceEnabled() { return provider() != null; }
    @Override public boolean isEnabledCredentialProviderService(ComponentName component, String callingPackage) { ComponentName set = provider(); return set != null && set.equals(component); }
    @Override public List<android.credentials.CredentialProviderInfo> getCredentialProviderServices(int userId, int providerFilter) { return List.of(); }
    @Override public List<android.credentials.CredentialProviderInfo> getCredentialProviderServicesForTesting(int providerFilter) { return List.of(); }
    @Override public void setEnabledProviders(List<String> primary, List<String> providers, int userId, android.credentials.ISetEnabledProvidersCallback callback) { try { callback.onResponse(); } catch (android.os.RemoteException gone) { /* gone */ } }
    @Override public void registerCredentialDescription(android.credentials.RegisterCredentialDescriptionRequest request, String callingPackage) {}
    @Override public void unregisterCredentialDescription(android.credentials.UnregisterCredentialDescriptionRequest request, String callingPackage) {}
    @Override public ICancellationSignal clearCredentialState(android.credentials.ClearCredentialStateRequest request, android.credentials.IClearCredentialStateCallback callback, String callingPackage) {
        try { callback.onSuccess(); } catch (android.os.RemoteException gone) { /* gone */ }
        return null;
    }
    @Override public ICancellationSignal executePrepareGetCredential(GetCredentialRequest request, android.credentials.IPrepareGetCredentialCallback prepare, IGetCredentialCallback callback, String callingPackage) {
        throw new UnsupportedOperationException("prepareGetCredential");
    }
    @Override public ICancellationSignal getCandidateCredentials(GetCredentialRequest request, android.credentials.IGetCandidateCredentialsCallback callback, android.os.IBinder token, String callingPackage) {
        throw new UnsupportedOperationException("getCandidateCredentials");
    }
}
