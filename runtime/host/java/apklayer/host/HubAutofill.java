package apklayer.host;

import android.app.IServiceConnection;
import android.app.assist.AssistStructure;
import android.content.ComponentName;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageParser;
import android.os.Bundle;
import android.os.IBinder;
import android.service.autofill.Dataset;
import android.service.autofill.FillContext;
import android.service.autofill.FillRequest;
import android.service.autofill.FillResponse;
import android.service.autofill.IAutoFillService;
import android.service.autofill.IFillCallback;
import android.view.autofill.AutofillId;
import android.view.autofill.AutofillManager;
import android.view.autofill.AutofillValue;
import android.widget.RemoteViews;
import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;
import org.robolectric.util.ReflectionHelpers;

/**
 * The instance's autofill (AutofillManagerService and its Session): the app's focused field sends its window's AssistStructure (HostAutofill); the hub
 * binds the autofill service the person chose (`apklayer settings set autofill-service`, a service for android.service.autofill.AutofillService behind
 * BIND_AUTOFILL_SERVICE), sends it a FillRequest, shows the datasets in a dialog of the hub's, outside the app (HubInstallDialog: the app cannot read or
 * click it), and returns the chosen dataset's values. The asking package is the caller's registered one, not what the structure says.
 * A response or dataset that needs the service's own unlock activity (setAuthentication) is a row of its own: picking it starts the service's IntentSender
 * through the hub's PendingIntents with the structure as extra, and its EXTRA_AUTHENTICATION_RESULT (a FillResponse or Dataset) goes on from there.
 * A response with SaveInfo keeps a session per app: the app's commit (HubAutofillSave) asks the person and sends the service its SaveRequest.
 * shortcut: no inline suggestions, no fill dialogs.
 */
final class HubAutofill {
    static final String ACTION = "android.service.autofill.AutofillService", PERMISSION = "android.permission.BIND_AUTOFILL_SERVICE";
    private static final long WAIT_S = 15, AUTH_S = 300;

    record Pick(AutofillId id, AutofillValue value) {}

    /** Whether the last fill of this thread showed a picker (AutofillCallback's SHOWN, else UNAVAILABLE). */
    final ThreadLocal<Boolean> shown = ThreadLocal.withInitial(() -> false);

    private final HubServiceBindings bindings;
    private final HubPackages packages;
    private final HubPendingIntents pendingIntents;
    final HubAutofillSave save;
    private final ExecutorService dialogs = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "hub-autofill-dialogs"); t.setDaemon(true); return t; });  // one picker at a time

    HubAutofill(HubServiceBindings bindings, HubPackages packages, HubPendingIntents pendingIntents) {
        this.bindings = bindings; this.packages = packages; this.pendingIntents = pendingIntents;
        save = new HubAutofillSave(this);
    }

    /** The service component the setting names (a package: its first autofill service), null when it is not installed or not one. */
    ComponentName resolve(String setting) { return resolve(setting, ACTION, PERMISSION); }

    /** The same for any service interface (the credential provider's, HubCredentials). */
    ComponentName resolve(String setting, String action, String permission) {
        if (setting == null) return null;
        int slash = setting.indexOf('/');
        String name = slash < 0 ? setting : setting.substring(0, slash);
        PackageParser.Package pkg;
        try { pkg = packages.get(name); } catch (RuntimeException unreadable) { return null; }
        if (pkg == null) return null;
        ComponentName wanted = slash < 0 ? null : ComponentName.unflattenFromString(setting);
        for (PackageParser.Service service : pkg.services) {
            if (!permission.equals(service.info.permission) || service.intents.stream().noneMatch(filter -> filter.hasAction(action))) continue;
            ComponentName found = new ComponentName(name, service.info.name);
            if (wanted == null || wanted.equals(found)) return found;
        }
        return null;
    }


    /** A bound autofill service; closing unbinds it. */
    final class Link implements AutoCloseable {
        final IAutoFillService autofill;
        final IBinder binder;
        private final IServiceConnection.Stub connection;
        Link(ComponentName service) throws Exception { this(service, ACTION); }
        Link(ComponentName service, String action) throws Exception {
            CompletableFuture<IBinder> bound = new CompletableFuture<>();
            connection = new IServiceConnection.Stub() {
                @Override public void connected(ComponentName name, IBinder binder, android.app.IBinderSession session, boolean dead) { if (binder != null) bound.complete(binder); }
            };
            if (!bindings.bind(HubInputMethods.SYSTEM, new Intent(action).setComponent(service), connection, Context.BIND_AUTO_CREATE | Context.BIND_NOT_VISIBLE, null))
                throw new IllegalStateException("cannot bind " + service.flattenToShortString());
            binder = bound.get(WAIT_S, TimeUnit.SECONDS);
            autofill = IAutoFillService.Stub.asInterface(binder);
        }
        @Override public void close() {
            try { bindings.unbind(HubInputMethods.SYSTEM, connection.asBinder()); } catch (RuntimeException unbound) { /* the service's process is gone */ }
        }
    }

    /** The values of the dataset the person picked for the caller's field; empty for none (no service, no dataset, "Don't fill", a failure). */
    List<Pick> fill(HubDirectory.Peer caller, AssistStructure structure, AutofillId focused) {
        shown.set(false);
        ComponentName service = resolve(HubHostSettings.autofillService());
        if (service == null || structure == null) return List.of();
        if (service.getPackageName().equals(caller.name())) return List.of();  // the service's own screens: Android never autofills them (KeePassDX refuses too), and the request would hold a hub thread
        if (!ownStructure(caller, structure)) return List.of();
        try (Link link = new Link(service)) {
            structure.ensureData();  // the window's nodes come over the app's channel now, while it is bound
            CompletableFuture<FillResponse> answer = new CompletableFuture<>();
            link.autofill.onConnectedStateChanged(true);
            link.autofill.onFillRequest(new FillRequest(1, List.of(new FillContext(1, structure, focused)), new ArrayList<>(), new Bundle(), 0, null, null), new IFillCallback.Stub() {
                @Override public void onCancellable(android.os.ICancellationSignal signal) {}
                @Override public void onSuccess(FillResponse response) { answer.complete(response); }
                @Override public void onFailure(int requestId, CharSequence message) { System.out.println("[apklayer-hub] autofill service failed: " + message); answer.complete(null); }
            });
            FillResponse response = answer.get(WAIT_S, TimeUnit.SECONDS);
            List<Pick> picks = response == null ? List.of() : choose(caller, service, response, structure, focused);
            java.lang.ref.Reference.reachabilityFence(structure);  // the service's screens read it through a channel that holds it weakly (AssistStructure.SendChannel)
            try { link.autofill.onConnectedStateChanged(false); } catch (android.os.RemoteException gone) { /* the service ended */ }
            return picks;
        } catch (Exception failure) {
            System.out.println("[apklayer-hub] autofill for " + caller.name() + ": " + failure);
            return List.of();
        }
    }

    /** The structure is the app's own word; the request is for the package that registered. */
    boolean ownStructure(HubDirectory.Peer caller, AssistStructure structure) {
        ComponentName asking = structure.getActivityComponent();
        if (asking != null && asking.getPackageName().equals(caller.name())) return true;
        System.out.println("[apklayer-hub] autofill: " + caller.name() + " sent a structure of " + asking + ": refused");
        return false;
    }

    /** A question in the hub's dialog, one at a time. */
    <T> T dialog(String pkg, java.util.function.Supplier<T> question) throws Exception {
        return dialogs.submit(() -> HubInstallDialog.forApp(pkg, question)).get();
    }

    private List<Pick> choose(HubDirectory.Peer caller, ComponentName service, FillResponse response, AssistStructure structure, AutofillId focused) throws Exception {
        String app = HubInstaller.labelOf(caller.name(), caller.name()), provider = HubInstaller.labelOf(service.getPackageName(), service.getPackageName());
        for (int round = 0; round < 3 && response != null; round++) {  // a response that needs its unlock screen comes back as the real one
            boolean unlock = response.getAuthentication() != null;
            List<Dataset> usable = new ArrayList<>();
            List<String> labels = new ArrayList<>();
            if (unlock) labels.add(label(response.getPresentation(), "Unlock " + provider));
            else for (Dataset set : response.getDatasets() == null ? List.<Dataset>of() : response.getDatasets()) {
                if (set.getFieldIds() == null || set.getFieldIds().isEmpty()) continue;
                usable.add(set);
                labels.add(label(set.getFieldPresentation(0), "Dataset " + usable.size()));
            }
            if (labels.isEmpty()) { save.remember(caller.name(), service, response, structure, focused, List.of(), null); return List.of(); }
            int[] picked = {0};
            shown.set(true);
            int button = dialog(caller.name(), () -> HubInstallDialog.choose("Fill " + app + " with " + provider + "?", "Asked by " + caller.name() + " (" + caller.appUid() + "). The app does not see this list.",
                    labels.toArray(new String[0]), picked, new String[] {"Fill", "Don't fill"}, new String[] {"yes", "no"}));
            System.out.println("[apklayer-hub] autofill for " + caller.name() + ": " + labels.size() + (unlock ? " rows (unlock), " : " datasets, ") + (button == 0 ? "picked " + labels.get(picked[0]) : "none picked"));
            if (button != 0) { save.remember(caller.name(), service, response, structure, focused, List.of(), null); return List.of(); }
            Bundle clientState = response.getClientState();
            if (unlock) {
                Intent result = authenticate(caller, response.getAuthentication(), structure, clientState);
                android.os.Parcelable answer = null;
                try { answer = result == null ? null : result.getParcelableExtra(AutofillManager.EXTRA_AUTHENTICATION_RESULT, android.os.Parcelable.class); }
                catch (RuntimeException unreadable) { System.out.println("[apklayer-hub] autofill: the unlock's answer cannot be read: " + unreadable); }
                if (result != null && answer == null) System.out.println("[apklayer-hub] autofill: the unlock's intent has " + (result.getExtras() == null ? "no extras" : result.getExtras().keySet()));
                if (answer instanceof Dataset chosen && chosen.getFieldIds() != null) {  // the service's screen let the person pick: its dataset is the fill (KeePassDX)
                    System.out.println("[apklayer-hub] autofill for " + caller.name() + ": unlock gave a dataset with " + chosen.getFieldIds().size() + " values");
                    return picks(caller, service, response, structure, focused, chosen);
                }
                response = answer instanceof FillResponse r ? r : null;
                System.out.println("[apklayer-hub] autofill for " + caller.name() + ": unlock " + (response == null ? "gave no response" : "gave " + (response.getDatasets() == null ? 0 : response.getDatasets().size()) + " datasets"));
                continue;
            }
            Dataset set = usable.get(picked[0]);
            if (set.getAuthentication() != null) {
                Intent result = authenticate(caller, set.getAuthentication(), structure, clientState);
                set = result == null ? null : result.getParcelableExtra(AutofillManager.EXTRA_AUTHENTICATION_RESULT, Dataset.class);
                System.out.println("[apklayer-hub] autofill for " + caller.name() + ": dataset unlock " + (set == null ? "gave no dataset" : "gave " + set.getFieldIds().size() + " values"));
                if (set == null || set.getFieldIds() == null) { save.remember(caller.name(), service, response, structure, focused, List.of(), null); return List.of(); }
            }
            return picks(caller, service, response, structure, focused, set);
        }
        return List.of();
    }

    private List<Pick> picks(HubDirectory.Peer caller, ComponentName service, FillResponse response, AssistStructure structure, AutofillId focused, Dataset set) {
        List<Pick> out = new ArrayList<>();
        for (int i = 0; i < set.getFieldIds().size(); i++) if (set.getFieldValues().get(i) != null) out.add(new Pick(set.getFieldIds().get(i), set.getFieldValues().get(i)));
        save.remember(caller.name(), service, response, structure, focused, out, set.getId());
        return out;
    }

    /**
     * Starts the service's unlock activity (AutofillManagerService's Session.startAuthentication): the IntentSender through the hub's PendingIntents, for a
     * result, with the structure and the client state as extras; the intent the activity answers with (EXTRA_AUTHENTICATION_RESULT), null when it was canceled.
     */
    Intent authenticate(HubDirectory.Peer caller, android.content.IntentSender sender, AssistStructure structure, Bundle clientState) throws Exception {
        Intent fillIn = new Intent();
        if (structure != null) fillIn.putExtra(AutofillManager.EXTRA_ASSIST_STRUCTURE, structure);
        if (clientState != null) fillIn.putExtra(AutofillManager.EXTRA_CLIENT_STATE, clientState);
        return sendFor(caller, sender.getTarget().asBinder(), fillIn);
    }

    /** A PendingIntent's activity started for a result with these extras (the credential provider's entries too); the intent it answers with, null when canceled. */
    Intent sendFor(HubDirectory.Peer caller, IBinder sender, Intent fillIn) throws Exception {
        synchronized (this) { pending++; }
        try { return sendForResult(caller, sender, fillIn); }
        finally { synchronized (this) { pending--; notifyAll(); } }
    }

    private int pending;

    /**
     * Blocks while an unlock activity of a service is pending: the service's host process may hold the structure's transfer binder that its activity reads late
     * (KeePassDX puts the structure it read into the PendingIntent's intent); Android's one process per package keeps it alive, here the window process
     * replaces the headless host (HubDirectory.replaceHeadlessHost), which must wait.
     */
    synchronized void awaitAuthentications() throws InterruptedException {
        long end = System.nanoTime() + TimeUnit.SECONDS.toNanos(AUTH_S);
        for (long left; pending > 0 && (left = end - System.nanoTime()) > 0; ) TimeUnit.NANOSECONDS.timedWait(this, left);
    }

    private Intent sendForResult(HubDirectory.Peer caller, IBinder sender, Intent fillIn) throws Exception {
        CompletableFuture<Intent> done = new CompletableFuture<>();
        android.os.ResultReceiver receiver = new android.os.ResultReceiver(null) {
            @Override protected void onReceiveResult(int code, Bundle data) {
                done.complete(code == android.app.Activity.RESULT_OK && data != null ? data.getParcelable("intent", Intent.class) : null);
            }
        };
        if (pendingIntents.sendForResult(caller, null, sender, fillIn, receiver) < 0) return null;
        try { return done.get(AUTH_S, TimeUnit.SECONDS); }
        catch (java.util.concurrent.TimeoutException late) { return null; }
    }

    /** What a presentation says (the text of its RemoteViews' setText calls); the fallback for one without. */
    static String label(RemoteViews views, String fallback) {
        StringBuilder text = new StringBuilder();
        try {
            List<?> actions = views == null ? null : ReflectionHelpers.getField(views, "mActions");
            if (actions != null) for (Object action : actions)
                if (action.getClass().getSimpleName().equals("ReflectionAction") && "setText".equals(ReflectionHelpers.getField(action, "mMethodName"))
                        && ReflectionHelpers.getField(action, "mValue") instanceof CharSequence value) text.append(text.length() == 0 ? "" : " ").append(value);
        } catch (RuntimeException | LinkageError unreadable) { /* a layout without readable actions: the fallback */ }
        return text.length() == 0 ? fallback : text.toString();
    }
}
