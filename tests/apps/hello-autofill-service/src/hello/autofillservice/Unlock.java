package hello.autofillservice;

import android.app.Activity;
import android.app.assist.AssistStructure;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.service.autofill.FillResponse;
import android.view.autofill.AutofillManager;
import android.widget.TextView;

/** The service's unlock screen (what KeePassDX shows for a locked database): answers the hub's authentication intent with the datasets once "unlocked". */
public class Unlock extends Activity {
    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        TextView text = new TextView(this);
        text.setText("Unlocking autofill-service");
        setContentView(text);
        Intent in = getIntent();
        AssistStructure structure = in.getParcelableExtra(AutofillManager.EXTRA_ASSIST_STRUCTURE, AssistStructure.class);
        Bundle client = in.getBundleExtra(AutofillManager.EXTRA_CLIENT_STATE);
        String kind = in.getStringExtra("kind");
        Service.Form form = structure == null ? null : Service.Form.of(structure);
        System.out.println("[afs] unlock " + kind + " structure=" + (structure != null) + " user=" + (form != null && form.user != null) + " state=" + (client == null ? null : client.getString("session")));
        if (form == null || form.user == null) { setResult(RESULT_CANCELED); finish(); return; }
        Intent out = new Intent();
        if ("dataset".equals(kind)) out.putExtra(AutofillManager.EXTRA_AUTHENTICATION_RESULT, Service.account(this, form, "bob", "hunter2"));
        else out.putExtra(AutofillManager.EXTRA_AUTHENTICATION_RESULT, new FillResponse.Builder().addDataset(Service.account(this, form, "alice", "s3cret!")).addDataset(Service.account(this, form, "bob", "hunter2")).build());
        new Handler(getMainLooper()).postDelayed(() -> { setResult(RESULT_OK, out); finish(); }, 1500);
    }
}
