package apklayer.host;

import android.app.assist.AssistStructure;
import android.content.ComponentName;
import android.content.IntentSender;
import android.os.Bundle;
import android.service.autofill.FillContext;
import android.service.autofill.FillResponse;
import android.service.autofill.ISaveCallback;
import android.service.autofill.SaveInfo;
import android.service.autofill.SaveRequest;
import android.view.autofill.AutofillId;
import android.view.autofill.AutofillValue;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.TimeUnit;

/**
 * The save half of the instance's autofill (AutofillManagerService's Session.showSaveLocked): a fill response with SaveInfo is kept per app; when the app
 * commits its session (AutofillManager.commit, or its activity finishes) with the required fields filled in by the person (not just by the dataset that
 * was picked), the hub asks in its own dialog and sends the service a SaveRequest with the window as it is now. A service that answers with an
 * IntentSender (KeePassDX: its unlock screen, then the save) gets it started through the hub's PendingIntents.
 */
final class HubAutofillSave {
    private record Session(ComponentName service, SaveInfo info, Bundle clientState, AutofillId focused, Map<AutofillId, AutofillValue> filled, List<String> datasetIds) {}

    private final HubAutofill autofill;
    private final Map<String, Session> sessions = new ConcurrentHashMap<>();

    HubAutofillSave(HubAutofill autofill) { this.autofill = autofill; }

    /** The fill's outcome: the response's SaveInfo (if any) and the values the picked dataset put in, for the app's commit. */
    void remember(String app, ComponentName service, FillResponse response, AssistStructure structure, AutofillId focused, List<HubAutofill.Pick> picks, String datasetId) {
        if (response == null || response.getSaveInfo() == null) { sessions.remove(app); return; }
        Map<AutofillId, AutofillValue> filled = new HashMap<>();
        for (HubAutofill.Pick pick : picks) filled.put(pick.id(), pick.value());
        sessions.put(app, new Session(service, response.getSaveInfo(), response.getClientState(), focused, filled, datasetId == null ? List.of() : List.of(datasetId)));
    }

    /** The app's session ended with its window as it is now ({@code now} null: canceled); asks the person and sends the service its SaveRequest. */
    void commit(HubDirectory.Peer caller, AssistStructure now) {
        Session session = sessions.remove(caller.name());
        if (session == null || now == null || !autofill.ownStructure(caller, now)) return;
        Map<AutofillId, AutofillValue> values = new HashMap<>();
        for (int i = 0; i < now.getWindowNodeCount(); i++) collect(now.getWindowNodeAt(i).getRootViewNode(), values);
        boolean changed = false;
        List<AutofillId> ids = new ArrayList<>(List.of(session.info().getRequiredIds() == null ? new AutofillId[0] : session.info().getRequiredIds()));
        for (AutofillId required : ids) {
            AutofillValue value = values.get(required);
            if (value == null || (value.isText() && value.getTextValue().length() == 0)) return;  // a required field is empty: nothing worth saving
            if (!value.equals(session.filled().get(required))) changed = true;
        }
        if (session.info().getOptionalIds() != null) for (AutofillId optional : session.info().getOptionalIds())
            if (values.get(optional) != null && !values.get(optional).equals(session.filled().get(optional))) changed = true;
        if (!changed || ids.isEmpty()) return;  // what the dataset put in, untouched: the service has it already
        String app = HubInstaller.labelOf(caller.name(), caller.name()), provider = HubInstaller.labelOf(session.service().getPackageName(), session.service().getPackageName());
        CharSequence description = session.info().getDescription();
        try {
            boolean yes = autofill.dialog(caller.name(), () -> HubInstallDialog.ask("Save to " + provider + "?", (description == null ? "The sign-in of " + app : description) + " (" + caller.name() + ")", "Save", "Not now"));
            System.out.println("[apklayer-hub] autofill save for " + caller.name() + ": " + (yes ? "saving" : "not saved"));
            if (!yes) return;
            try (HubAutofill.Link link = autofill.new Link(session.service())) {
                ArrayList<FillContext> contexts = new ArrayList<>(List.of(new FillContext(2, now, session.focused())));
                CompletableFuture<IntentSender> answer = new CompletableFuture<>();
                link.autofill.onSaveRequest(new SaveRequest(contexts, session.clientState(), new ArrayList<>(session.datasetIds())), new ISaveCallback.Stub() {
                    @Override public void onSuccess(IntentSender next) { answer.complete(next); }
                    @Override public void onFailure(CharSequence message) { System.out.println("[apklayer-hub] autofill save failed: " + message); answer.complete(null); }
                });
                IntentSender next = answer.get(15, TimeUnit.SECONDS);
                if (next != null) {  // the service's own screen finishes the save (KeePassDX: unlock, then store)
                    System.out.println("[apklayer-hub] autofill save for " + caller.name() + ": the service continues in its own screen");
                    autofill.authenticate(caller, next, now, session.clientState());
                    java.lang.ref.Reference.reachabilityFence(now);
                }
            }
        } catch (Exception failure) { System.out.println("[apklayer-hub] autofill save for " + caller.name() + ": " + failure); }
    }

    private static void collect(AssistStructure.ViewNode node, Map<AutofillId, AutofillValue> into) {
        if (node.getAutofillId() != null && node.getAutofillValue() != null) into.put(node.getAutofillId(), node.getAutofillValue());
        for (int i = 0; i < node.getChildCount(); i++) collect(node.getChildAt(i), into);
    }
}
