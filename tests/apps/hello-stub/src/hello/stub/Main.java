package hello.stub;

import android.app.Activity;
import android.os.Bundle;

/** Calls into Victim: with Victim stubbed (a failed conversion) the call throws VerifyError naming it, the rest of the app runs. */
public final class Main extends Activity {
    /** Public by its InnerClasses flags, not in its header (unpublic.list, as R8 leaves it): Proxy must still implement it (issue #7). */
    public interface Callback { String ping(); }

    @Override protected void onCreate(Bundle state) {
        super.onCreate(state);
        try {
            System.out.println("[stub] call returned " + Victim.hello());
        } catch (VerifyError e) {
            System.out.println("[stub] VerifyError " + e.getMessage());
        } catch (Throwable t) {
            System.out.println("[stub] FAIL " + t);
        }
        try {
            Callback proxy = (Callback) java.lang.reflect.Proxy.newProxyInstance(Main.class.getClassLoader(), new Class<?>[] {Callback.class}, (p, m, a) -> "pong");
            System.out.println("[stub] proxy " + proxy.ping());
        } catch (Throwable t) {
            System.out.println("[stub] proxy FAIL " + t);
        }
        try {  // an app's own Resources: drawables the framework names by class load through it
            new android.content.res.Resources(getAssets(), getResources().getDisplayMetrics(), getResources().getConfiguration())
                    .getDrawable(getResources().getIdentifier("progress_medium_material", "drawable", "android"), null);  // not in the SDK
            System.out.println("[stub] own resources drawable ok");
        } catch (Throwable t) {
            System.out.println("[stub] own resources FAIL " + t + " " + t.getCause());
        }
        finish();
    }
}
