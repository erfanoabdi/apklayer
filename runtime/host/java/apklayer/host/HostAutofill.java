package apklayer.host;

import android.app.Activity;
import android.app.assist.AssistStructure;
import android.content.ComponentName;
import android.content.Context;
import android.content.ContextWrapper;
import android.os.Handler;
import android.os.Looper;
import android.view.View;
import android.view.autofill.AutofillId;
import android.view.autofill.AutofillManager;
import android.view.autofill.AutofillValue;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import org.robolectric.RuntimeEnvironment;
import org.robolectric.Shadows;

/**
 * The app's half of autofill (HubAutofill is the system's): AutofillManager reports an enabled service when the person chose one, and a text field that
 * takes focus sends its window's AssistStructure (as the system asks an activity for it) and the field's AutofillId to the hub; the values of the dataset
 * the person picked there are applied with View.autofill. Off the main thread, as the hub waits for the person.
 */
final class HostAutofill {
    private HostAutofill() {}

    private static View served;
    private static final ExecutorService calls = Executors.newSingleThreadExecutor(task -> {
        Thread thread = new Thread(task, "autofill-client"); thread.setDaemon(true); return thread;
    });

    /** AutofillManager.isEnabled / getAutofillServiceComponentName as the settings have them ({@code service}: package or package/class, null for none). */
    static void configure(String service) {
        try {
            AutofillManager manager = RuntimeEnvironment.getApplication().getSystemService(AutofillManager.class);
            if (manager == null) return;
            var shadow = Shadows.shadowOf(manager);
            shadow.setAutofillSupported(true);
            shadow.setEnabled(service != null);
            shadow.setAutofillServiceComponentName(service == null ? null : service.contains("/") ? ComponentName.unflattenFromString(service) : new ComponentName(service, ""));
        } catch (RuntimeException | LinkageError noManager) { System.out.println("[apklayer] autofill state not set: " + noManager); }
    }

    /** The focused text field, or null (every turn of the app's loop: only a change asks). */
    static void follow(View editor) {
        if (editor == served) return;
        served = editor;
        if (editor != null && editor.getAutofillType() == View.AUTOFILL_TYPE_TEXT) ask(editor);
    }

    /** AutofillManager.requestAutofill: the app asks now, whatever the focus and the earlier answer. */
    static void request(View view) {
        served = view;
        if (view != null) ask(view);
    }

    /** AutofillManager.commit / cancel / onActivityFinishing: the form's session ends; the hub may offer to save what the person typed. */
    static void commit(Context context, boolean cancel) {
        Activity activity = activity(context);
        if (activity == null || HostConfiguration.autofillService() == null || !HubClient.connected()) return;
        AssistStructure structure = cancel ? null : structure(activity);
        if (!cancel && structure == null) return;
        HubClient.current().autofillCommit(structure);  // at once: the hub's answer does not wait for the person, and the app may end with this activity
    }

    private static AssistStructure structure(Activity activity) {
        try {
            AssistStructure structure = new AssistStructure(activity, true, 0);
            structure.setActivityComponent(new ComponentName(activity.getPackageName(), activity.getClass().getName()));  // ActivityThread.handleRequestAssistContextExtras sets it
            return structure;
        } catch (RuntimeException | LinkageError failure) { System.out.println("[apklayer] autofill: no structure: " + failure); return null; }
    }

    private static void ask(View editor) {
        if (HostConfiguration.autofillService() == null || !HubClient.connected()) return;
        Activity activity = activity(editor.getContext());
        if (activity == null) return;
        AssistStructure structure = structure(activity);
        AutofillId focused = editor.getAutofillId();
        if (structure == null) return;
        calls.execute(() -> {
            List<Object[]> picked = HubClient.current().autofill(structure, focused);
            boolean shown = (Boolean) picked.remove(0)[0];
            new Handler(Looper.getMainLooper()).post(() -> {
                if (!picked.isEmpty()) apply(activity, picked);
                event(editor, shown ? AutofillManager.AutofillCallback.EVENT_INPUT_SHOWN : AutofillManager.AutofillCallback.EVENT_INPUT_UNAVAILABLE);
                if (shown) event(editor, AutofillManager.AutofillCallback.EVENT_INPUT_HIDDEN);  // the picker was a dialog of the hub's: it is gone when the answer is here
            });
        });
    }

    /** The app's AutofillCallback (registerCallback) hears what happened to the picker for {@code view}. */
    private static void event(View view, int event) {
        try {
            AutofillManager manager = view.getContext().getSystemService(AutofillManager.class);
            AutofillManager.AutofillCallback callback = org.robolectric.util.ReflectionHelpers.getField(manager, "mCallback");
            if (callback != null) callback.onAutofillEvent(view, event);
        } catch (RuntimeException | LinkageError unreadable) { /* no callback registered */ }
    }

    private static void apply(Activity activity, List<Object[]> values) {
        View decor = activity.getWindow().getDecorView();
        int filled = 0;
        for (Object[] pick : values) {
            View view = decor.findViewByAutofillIdTraversal(((AutofillId) pick[0]).getViewId());
            if (view == null) continue;
            view.autofill((AutofillValue) pick[1]);
            filled++;
        }
        System.out.println("[apklayer] autofill: " + filled + " of " + values.size() + " fields filled");
    }

    private static Activity activity(Context context) {
        while (context instanceof ContextWrapper wrapper && !(context instanceof Activity)) context = wrapper.getBaseContext();
        return context instanceof Activity activity ? activity : null;
    }
}
