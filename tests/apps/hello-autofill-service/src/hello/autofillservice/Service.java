package hello.autofillservice;

import android.app.assist.AssistStructure;
import android.os.CancellationSignal;
import android.service.autofill.AutofillService;
import android.service.autofill.Dataset;
import android.service.autofill.FillCallback;
import android.service.autofill.FillContext;
import android.service.autofill.FillRequest;
import android.service.autofill.FillResponse;
import android.service.autofill.SaveCallback;
import android.service.autofill.SaveRequest;
import android.view.autofill.AutofillId;
import android.view.autofill.AutofillValue;
import android.widget.RemoteViews;
import java.util.List;

/** A tiny password manager for the autofill test (tests/vm/autofill.py): two accounts for any form whose fields carry the username and password hints. */
public class Service extends AutofillService {
    private AutofillId user, password;

    private void scan(AssistStructure.ViewNode node) {
        String[] hints = node.getAutofillHints();
        if (hints != null) for (String hint : hints) {
            if ("username".equals(hint)) user = node.getAutofillId();
            if ("password".equals(hint)) password = node.getAutofillId();
        }
        for (int i = 0; i < node.getChildCount(); i++) scan(node.getChildAt(i));
    }

    private Dataset account(String name, String secret) {
        RemoteViews row = new RemoteViews(getPackageName(), android.R.layout.simple_list_item_1);
        row.setTextViewText(android.R.id.text1, name + " account");
        return new Dataset.Builder().setValue(user, AutofillValue.forText(name), row).setValue(password, AutofillValue.forText(secret), row).build();
    }

    @Override public void onFillRequest(FillRequest request, CancellationSignal cancel, FillCallback callback) {
        List<FillContext> contexts = request.getFillContexts();
        AssistStructure structure = contexts.get(contexts.size() - 1).getStructure();
        user = password = null;
        for (int i = 0; i < structure.getWindowNodeCount(); i++) scan(structure.getWindowNodeAt(i).getRootViewNode());
        System.out.println("[afs] request from " + structure.getActivityComponent().getPackageName() + " user=" + (user != null) + " password=" + (password != null));
        if (user == null || password == null) { callback.onSuccess(null); return; }
        callback.onSuccess(new FillResponse.Builder().addDataset(account("alice", "s3cret!")).addDataset(account("bob", "hunter2")).build());
    }

    @Override public void onSaveRequest(SaveRequest request, SaveCallback callback) { callback.onSuccess(); }
}
