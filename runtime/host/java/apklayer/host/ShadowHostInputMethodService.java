package apklayer.host;

import android.inputmethodservice.InputMethodService;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/** apklayer patch: where the keyboard's window goes and when it is up (HostImeWindow). */
@Implements(InputMethodService.class)
public class ShadowHostInputMethodService {
    @RealObject private InputMethodService real;

    @Implementation protected void doStartInput(InputConnection connection, EditorInfo editor, boolean restarting) {
        HostImeWindow.target(real, editor);
        Shadow.directlyOn(real, InputMethodService.class, "doStartInput", ClassParameter.from(InputConnection.class, connection),
                ClassParameter.from(EditorInfo.class, editor), ClassParameter.from(boolean.class, restarting));
    }

    @Implementation protected void showWindow(boolean showInput) {
        Shadow.directlyOn(real, InputMethodService.class, "showWindow", ClassParameter.from(boolean.class, showInput));
        HostImeWindow.shown(true);
    }

    @Implementation protected void hideWindow() {
        Shadow.directlyOn(real, InputMethodService.class, "hideWindow");
        HostImeWindow.shown(false);
    }
}
