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
 * shortcut: no SaveRequest, no authentication (a response or dataset that needs the service's own unlock activity is dropped), no inline suggestions;
 * the picker shows a dataset's text, not its RemoteViews layout.
 */
final class HubAutofill {
    static final String ACTION = "android.service.autofill.AutofillService", PERMISSION = "android.permission.BIND_AUTOFILL_SERVICE";
    private static final long WAIT_S = 15;

    record Pick(AutofillId id, AutofillValue value) {}

    private final HubServiceBindings bindings;
    private final HubPackages packages;
    private final ExecutorService dialogs = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "hub-autofill-dialogs"); t.setDaemon(true); return t; });  // one picker at a time

    HubAutofill(HubServiceBindings bindings, HubPackages packages) { this.bindings = bindings; this.packages = packages; }

    /** The service component the setting names (a package: its first autofill service), null when it is not installed or not one. */
    ComponentName resolve(String setting) {
        if (setting == null) return null;
        int slash = setting.indexOf('/');
        String name = slash < 0 ? setting : setting.substring(0, slash);
        PackageParser.Package pkg;
        try { pkg = packages.get(name); } catch (RuntimeException unreadable) { return null; }
        if (pkg == null) return null;
        ComponentName wanted = slash < 0 ? null : ComponentName.unflattenFromString(setting);
        for (PackageParser.Service service : pkg.services) {
            if (!PERMISSION.equals(service.info.permission) || service.intents.stream().noneMatch(filter -> filter.hasAction(ACTION))) continue;
            ComponentName found = new ComponentName(name, service.info.name);
            if (wanted == null || wanted.equals(found)) return found;
        }
        return null;
    }

    /** The values of the dataset the person picked for the caller's field; empty for none (no service, no dataset, "Don't fill", a failure). */
    List<Pick> fill(HubDirectory.Peer caller, AssistStructure structure, AutofillId focused) {
        ComponentName service = resolve(HubHostSettings.autofillService());
        if (service == null || structure == null) return List.of();
        ComponentName asking = structure.getActivityComponent();
        if (asking == null || !asking.getPackageName().equals(caller.name())) {  // the structure is the app's own word; the request is for the package that registered
            System.out.println("[apklayer-hub] autofill: " + caller.name() + " sent a structure of " + asking + ": refused");
            return List.of();
        }
        IServiceConnection.Stub[] connection = new IServiceConnection.Stub[1];
        CompletableFuture<IBinder> bound = new CompletableFuture<>();
        connection[0] = new IServiceConnection.Stub() {
            @Override public void connected(ComponentName name, IBinder binder, android.app.IBinderSession session, boolean dead) { if (binder != null) bound.complete(binder); }
        };
        if (!bindings.bind(HubInputMethods.SYSTEM, new Intent(ACTION).setComponent(service), connection[0], Context.BIND_AUTO_CREATE | Context.BIND_NOT_VISIBLE, null)) {
            System.out.println("[apklayer-hub] autofill: cannot bind " + service.flattenToShortString());
            return List.of();
        }
        try {
            structure.ensureData();  // the window's nodes come over the app's channel now, while it is bound
            IAutoFillService autofill = IAutoFillService.Stub.asInterface(bound.get(WAIT_S, TimeUnit.SECONDS));
            CompletableFuture<FillResponse> answer = new CompletableFuture<>();
            autofill.onConnectedStateChanged(true);
            autofill.onFillRequest(new FillRequest(1, List.of(new FillContext(1, structure, focused)), new ArrayList<>(), new Bundle(), 0, null, null), new IFillCallback.Stub() {
                @Override public void onCancellable(android.os.ICancellationSignal signal) {}
                @Override public void onSuccess(FillResponse response) { answer.complete(response); }
                @Override public void onFailure(int requestId, CharSequence message) { System.out.println("[apklayer-hub] autofill service failed: " + message); answer.complete(null); }
            });
            FillResponse response = answer.get(WAIT_S, TimeUnit.SECONDS);
            try { autofill.onConnectedStateChanged(false); } catch (android.os.RemoteException gone) { /* the service ended */ }
            return response == null ? List.of() : choose(caller, service, response);
        } catch (Exception failure) {
            System.out.println("[apklayer-hub] autofill for " + caller.name() + ": " + failure);
            return List.of();
        } finally {
            try { bindings.unbind(HubInputMethods.SYSTEM, connection[0].asBinder()); } catch (RuntimeException unbound) { /* the service's process is gone */ }
        }
    }

    private List<Pick> choose(HubDirectory.Peer caller, ComponentName service, FillResponse response) throws Exception {
        if (response.getAuthentication() != null) System.out.println("[apklayer-hub] autofill: the response needs the service's unlock screen: not supported yet");
        List<Dataset> usable = new ArrayList<>();
        List<String> labels = new ArrayList<>();
        List<Dataset> sets = response.getDatasets() == null ? List.of() : response.getDatasets();
        for (Dataset set : sets) {
            if (set.getAuthentication() != null || set.getFieldIds() == null || set.getFieldIds().isEmpty()) continue;
            usable.add(set);
            labels.add(label(set, usable.size()));
        }
        if (usable.isEmpty()) return List.of();
        String app = HubInstaller.labelOf(caller.name(), caller.name()), provider = HubInstaller.labelOf(service.getPackageName(), service.getPackageName());
        int[] picked = {0};
        int button = dialogs.submit(() -> HubInstallDialog.choose("Fill " + app + " with " + provider + "?", "Asked by " + caller.name() + " (" + caller.appUid() + "). The app does not see this list.",
                labels.toArray(new String[0]), picked, new String[] {"Fill", "Don't fill"}, new String[] {"yes", "no"})).get();
        System.out.println("[apklayer-hub] autofill for " + caller.name() + ": " + usable.size() + " datasets, " + (button == 0 ? "picked " + labels.get(picked[0]) : "none picked"));
        if (button != 0) return List.of();
        Dataset set = usable.get(picked[0]);
        List<Pick> out = new ArrayList<>();
        for (int i = 0; i < set.getFieldIds().size(); i++) if (set.getFieldValues().get(i) != null) out.add(new Pick(set.getFieldIds().get(i), set.getFieldValues().get(i)));
        return out;
    }

    /** What the dataset's presentation says (the text of its RemoteViews' setText calls); "Dataset n" for one without. */
    private static String label(Dataset set, int n) {
        StringBuilder text = new StringBuilder();
        try {
            RemoteViews views = set.getFieldPresentation(0);
            List<?> actions = views == null ? null : ReflectionHelpers.getField(views, "mActions");
            if (actions != null) for (Object action : actions)
                if (action.getClass().getSimpleName().equals("ReflectionAction") && "setText".equals(ReflectionHelpers.getField(action, "mMethodName"))
                        && ReflectionHelpers.getField(action, "mValue") instanceof CharSequence value) text.append(text.length() == 0 ? "" : " ").append(value);
        } catch (RuntimeException | LinkageError unreadable) { /* a layout without readable actions: the number */ }
        return text.length() == 0 ? "Dataset " + n : text.toString();
    }
}
