package hello.autofill;

import android.app.Activity;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.view.View;
import android.view.autofill.AutofillManager;
import android.widget.EditText;
import android.widget.LinearLayout;

/**
 * A sign-in form for the autofill test (tests/vm/autofill.py): a username and a password field with autofill hints. The username field has focus at the
 * start, which asks the instance's autofill service (HubAutofill); the picker is the hub's, outside this window. Prints `[af] enabled=...` and, once both
 * fields hold a dataset's values, `[af] FILLED <user>/<password>`.
 */
public class Main extends Activity {
    private EditText user, password;
    private final Handler main = new Handler(Looper.getMainLooper());
    private boolean told;

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        LinearLayout form = new LinearLayout(this);
        form.setOrientation(LinearLayout.VERTICAL);
        user = new EditText(this);
        String mode = getIntent().getStringExtra("mode");
        user.setHint(mode == null ? "username" : "username " + mode);
        user.setAutofillHints(View.AUTOFILL_HINT_USERNAME);
        user.setInputType(InputType.TYPE_CLASS_TEXT);
        password = new EditText(this);
        password.setHint("password");
        password.setAutofillHints(View.AUTOFILL_HINT_PASSWORD);
        password.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        form.addView(user);
        form.addView(password);
        int extra = getIntent().getIntExtra("fields", 0);
        String fields = getIntent().getStringExtra("fieldcount");
        if (fields != null) extra = Integer.parseInt(fields);
        for (int i = 0; i < extra; i++) { EditText e = new EditText(this); e.setHint("extra" + i); e.setAutofillHints("name" + i); form.addView(e); }
        setContentView(form);
        String act = getIntent().getStringExtra("act");
        if ("request".equals(act)) main.postDelayed(() -> act(act), 3000);
        else if (act != null) getSystemService(AutofillManager.class).registerCallback(new AutofillManager.AutofillCallback() {
            private boolean answered;
            @Override public void onAutofillEvent(View view, int event) {  // the service's answer to the focused field: only then is there a SaveInfo to commit
                if (!answered) { answered = true; main.postDelayed(() -> act(act), 500); }
            }
        });
        user.requestFocus();
        System.out.println("[af] enabled=" + getSystemService(AutofillManager.class).isEnabled());
        main.post(this::poll);
    }

    /** "commit": type a new sign-in and commit the autofill session; "finish": the same, then finish the activity; "request": ask for a fill by AutofillManager.requestAutofill. */
    private void act(String what) {
        AutofillManager afm = getSystemService(AutofillManager.class);
        if (what.equals("request")) { afm.requestAutofill(user); System.out.println("[af] REQUESTED"); return; }
        user.setText("newuser"); password.setText("n3wpass");
        System.out.println("[af] TYPED");
        if (what.equals("commit")) { afm.commit(); System.out.println("[af] COMMITTED"); }
        else finish();
    }

    private void poll() {
        if (!told && user.getText().length() > 0 && password.getText().length() > 0) {
            told = true;
            System.out.println("[af] FILLED " + user.getText() + "/" + password.getText());
        }
        main.postDelayed(this::poll, 200);
    }
}
