package hello.a11y;

import android.app.Activity;
import android.os.Bundle;
import android.view.accessibility.AccessibilityManager;
import android.widget.*;

/** tests/vm/a11y.py, a11y-orca.py (docs/SCREEN-READER.md): every widget kind a screen reader reads (label, two text fields, button, check box, seek bar,
 * progress bar, a scroll view of rows, with -Dhello.dialog a dialog window) and the app's own view of the accessibility state, logged. */
public class Main extends Activity {
    private static void log(String s) { System.out.println("[hello-a11y] " + s); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        float dp = getResources().getDisplayMetrics().density;
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        TextView label = new TextView(this);
        label.setText("Your name");
        box.addView(label);
        EditText first = field("first", "Alice Smith wrote this line", 1002);
        label.setLabelFor(1002);
        box.addView(first, new LinearLayout.LayoutParams(-1, (int) (48 * dp)));
        box.addView(field("second", "second field", 1003), new LinearLayout.LayoutParams(-1, (int) (48 * dp)));
        Button button = new Button(this);
        button.setText("Press me");
        button.setOnClickListener(v -> log("click"));
        box.addView(button, new LinearLayout.LayoutParams(-1, (int) (48 * dp)));
        Button focusable = new Button(this);
        focusable.setText("Focus me");
        focusable.setFocusableInTouchMode(true);  // a screen reader can focus it (a tap on it only focuses)
        box.addView(focusable, new LinearLayout.LayoutParams(-1, (int) (48 * dp)));
        CheckBox check = new CheckBox(this);
        check.setText("Accept");
        check.setOnCheckedChangeListener((v, on) -> {
            log("checked=" + on);
            if (on && System.getProperty("hello.dialog") != null) {  // a second window (it covers the first: taps reach it)
                android.app.Dialog dialog = new android.app.Dialog(this);
                Button ok = new Button(this);
                ok.setText("Dialog OK");
                ok.setOnClickListener(x -> log("dialog click"));
                dialog.setContentView(ok);
                dialog.show();
            }
        });
        box.addView(check);
        SeekBar seek = new SeekBar(this);
        seek.setMax(100);
        seek.setProgress(30);
        seek.setContentDescription("Volume");
        seek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            public void onProgressChanged(SeekBar s, int p, boolean user) { log("seek=" + p); }
            public void onStartTrackingTouch(SeekBar s) {}
            public void onStopTrackingTouch(SeekBar s) {}
        });
        box.addView(seek);
        ProgressBar progress = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        progress.setMax(200);
        progress.setProgress(50);
        box.addView(progress);
        ScrollView scroll = new ScrollView(this);
        LinearLayout rows = new LinearLayout(this);
        rows.setOrientation(LinearLayout.VERTICAL);
        for (int i = 0; i < 30; i++) {
            TextView row = new TextView(this);
            row.setText("scroll row " + i);
            rows.addView(row, new LinearLayout.LayoutParams(-1, (int) (60 * dp)));
        }
        scroll.addView(rows);
        box.addView(scroll, new LinearLayout.LayoutParams(-1, (int) (140 * dp)));
        setContentView(box);
        first.requestFocus();
        AccessibilityManager am = getSystemService(AccessibilityManager.class);
        am.addAccessibilityStateChangeListener(on -> log("manager state change enabled=" + on + " isEnabled=" + am.isEnabled() + " services="
                + am.getEnabledAccessibilityServiceList(android.accessibilityservice.AccessibilityServiceInfo.FEEDBACK_ALL_MASK).size()));
        box.postDelayed(() -> {
            log("manager enabled=" + am.isEnabled() + " touchExploration=" + am.isTouchExplorationEnabled()
                    + " services=" + am.getEnabledAccessibilityServiceList(android.accessibilityservice.AccessibilityServiceInfo.FEEDBACK_ALL_MASK).size()
                    + " installed=" + am.getInstalledAccessibilityServiceList().size());
        }, 500);
    }

    private EditText field(String name, String text, int id) {
        EditText f = new EditText(this);
        f.setId(id);
        f.setText(text);
        f.setOnFocusChangeListener((v, has) -> log("focus " + name + "=" + has));
        f.addTextChangedListener(new android.text.TextWatcher() {
            public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            public void onTextChanged(CharSequence s, int a, int b, int c) { log(name + " text=" + s); }
            public void afterTextChanged(android.text.Editable s) {}
        });
        return f;
    }
}
