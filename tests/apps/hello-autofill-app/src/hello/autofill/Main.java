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
        user.setHint("username");
        user.setAutofillHints(View.AUTOFILL_HINT_USERNAME);
        user.setInputType(InputType.TYPE_CLASS_TEXT);
        password = new EditText(this);
        password.setHint("password");
        password.setAutofillHints(View.AUTOFILL_HINT_PASSWORD);
        password.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        form.addView(user);
        form.addView(password);
        setContentView(form);
        user.requestFocus();
        System.out.println("[af] enabled=" + getSystemService(AutofillManager.class).isEnabled());
        main.post(this::poll);
    }

    private void poll() {
        if (!told && user.getText().length() > 0 && password.getText().length() > 0) {
            told = true;
            System.out.println("[af] FILLED " + user.getText() + "/" + password.getText());
        }
        main.postDelayed(this::poll, 200);
    }
}
