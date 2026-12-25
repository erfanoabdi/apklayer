package apklayer.host;

import android.content.Context;
import android.graphics.Rect;
import android.view.View;
import android.view.autofill.AutofillManager;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadows.ShadowAutofillManager;
import org.robolectric.util.ReflectionHelpers;

/**
 * The app's AutofillManager session calls (IAutoFillManager's startSession, updateSession, finishSession and cancelSession in Android) go to the hub's
 * autofill (HostAutofill): requestAutofill asks for a fill now, commit, cancel and the activity's finish end the session, where the hub may offer the
 * service a SaveRequest. Focus changes ask through HostTextBridge. The enabled state and the service's name are Robolectric's shadow's (HostAutofill.configure).
 */
@Implements(value = AutofillManager.class, isInAndroidSdk = false)
public class ShadowHostAutofillManager extends ShadowAutofillManager {
    @RealObject private AutofillManager real;

    private Context context() { return ReflectionHelpers.getField(real, "mContext"); }

    /** Android's own registers nothing without the service connection (absent here), and apps never heard of the picker (HostAutofill.event). */
    @Implementation protected void registerCallback(AutofillManager.AutofillCallback callback) { ReflectionHelpers.setField(real, "mCallback", callback); }
    @Implementation protected void unregisterCallback(AutofillManager.AutofillCallback callback) {
        if (ReflectionHelpers.getField(real, "mCallback") == callback) ReflectionHelpers.setField(real, "mCallback", null);
    }
    @Implementation protected void requestAutofill(View view) { HostAutofill.request(view); }
    @Implementation protected void requestAutofill(View view, int virtualId, Rect bounds) { HostAutofill.request(view); }
    @Implementation protected void commit() { HostAutofill.commit(context(), false); }
    @Implementation protected void cancel() { HostAutofill.commit(context(), true); }
    @Implementation protected void onActivityFinishing() { HostAutofill.commit(context(), false); }
}
