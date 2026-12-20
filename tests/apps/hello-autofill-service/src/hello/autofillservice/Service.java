package hello.autofillservice;

import android.app.PendingIntent;
import android.app.assist.AssistStructure;
import android.content.Intent;
import android.content.IntentSender;
import android.os.Bundle;
import android.os.CancellationSignal;
import android.service.autofill.AutofillService;
import android.service.autofill.Dataset;
import android.service.autofill.FillCallback;
import android.service.autofill.FillContext;
import android.service.autofill.FillRequest;
import android.service.autofill.FillResponse;
import android.service.autofill.SaveCallback;
import android.service.autofill.SaveInfo;
import android.service.autofill.SaveRequest;
import android.view.autofill.AutofillId;
import android.view.autofill.AutofillValue;
import android.widget.RemoteViews;
import java.util.List;

/**
 * A tiny password manager for the autofill test (tests/vm/autofill.py): two accounts for any form whose fields carry the username and password hints.
 * The username field's hint carries the mode the test wants ("username locked": the whole response needs the unlock screen, "username dsauth": bob's
 * dataset does, "username save": no datasets, only SaveInfo); other hints: the plain two datasets (with SaveInfo, so a commit after the person typed
 * something else is offered back as a SaveRequest). It prints what it was sent: the number of nodes, the mode.
 */
public class Service extends AutofillService {
    /** The ids of the username and password fields, their text and the mode word of a structure. */
    static final class Form {
        AutofillId user, password;
        String mode = "", userText, passwordText;
        int nodes;
        void scan(AssistStructure.ViewNode node) {
            nodes++;
            String[] hints = node.getAutofillHints();
            if (hints != null) for (String hint : hints) {
                if ("username".equals(hint)) { user = node.getAutofillId(); if (node.getHint() != null) mode = node.getHint().toString(); userText = text(node); }
                if ("password".equals(hint)) { password = node.getAutofillId(); passwordText = text(node); }
            }
            for (int i = 0; i < node.getChildCount(); i++) scan(node.getChildAt(i));
        }
        private static String text(AssistStructure.ViewNode node) { AutofillValue v = node.getAutofillValue(); return v != null && v.isText() ? v.getTextValue().toString() : ""; }
        static Form of(AssistStructure structure) {
            Form form = new Form();
            for (int i = 0; i < structure.getWindowNodeCount(); i++) form.scan(structure.getWindowNodeAt(i).getRootViewNode());
            return form;
        }
        boolean mode(String word) { return mode.contains(word); }
    }

    static RemoteViews row(android.content.Context context, String text) {
        RemoteViews row = new RemoteViews(context.getPackageName(), android.R.layout.simple_list_item_1);
        row.setTextViewText(android.R.id.text1, text);
        return row;
    }

    static Dataset account(android.content.Context context, Form form, String name, String secret) {
        RemoteViews row = row(context, name + " account");
        return new Dataset.Builder().setValue(form.user, AutofillValue.forText(name), row).setValue(form.password, AutofillValue.forText(secret), row).build();
    }

    private IntentSender unlock(String kind) {
        Intent intent = new Intent(this, Unlock.class).putExtra("kind", kind);
        return PendingIntent.getActivity(this, kind.hashCode(), intent, PendingIntent.FLAG_MUTABLE | PendingIntent.FLAG_CANCEL_CURRENT).getIntentSender();
    }

    @Override public void onFillRequest(FillRequest request, CancellationSignal cancel, FillCallback callback) {
        List<FillContext> contexts = request.getFillContexts();
        AssistStructure structure = contexts.get(contexts.size() - 1).getStructure();
        Form form = Form.of(structure);
        System.out.println("[afs] request from " + structure.getActivityComponent().getPackageName() + " user=" + (form.user != null) + " password=" + (form.password != null)
                + " mode=" + form.mode + " nodes=" + form.nodes);
        if (form.user == null || form.password == null) { callback.onSuccess(null); return; }
        Bundle state = new Bundle();
        state.putString("session", "s1");
        FillResponse.Builder response = new FillResponse.Builder().setClientState(state)
                .setSaveInfo(new SaveInfo.Builder(SaveInfo.SAVE_DATA_TYPE_USERNAME | SaveInfo.SAVE_DATA_TYPE_PASSWORD, new AutofillId[] {form.user, form.password}).build());
        if (form.mode("save")) { callback.onSuccess(response.build()); return; }
        if (form.mode("locked")) {
            response.setAuthentication(new AutofillId[] {form.user, form.password}, unlock("response"), row(this, "Unlock autofill-service"));
        } else {
            response.addDataset(account(this, form, "alice", "s3cret!"));
            if (form.mode("dsauth"))
                response.addDataset(new Dataset.Builder(row(this, "bob account (locked)")).setValue(form.user, null).setValue(form.password, null).setAuthentication(unlock("dataset")).build());
            else response.addDataset(account(this, form, "bob", "hunter2"));
        }
        callback.onSuccess(response.build());
    }

    @Override public void onSaveRequest(SaveRequest request, SaveCallback callback) {
        List<FillContext> contexts = request.getFillContexts();
        Form form = Form.of(contexts.get(contexts.size() - 1).getStructure());
        Bundle state = request.getClientState();
        System.out.println("[afs] SAVE user=" + form.userText + " password=" + form.passwordText + " state=" + (state == null ? null : state.getString("session")));
        callback.onSuccess();
    }
}
