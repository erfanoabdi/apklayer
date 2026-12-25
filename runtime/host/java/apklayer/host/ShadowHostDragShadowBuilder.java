package apklayer.host;

import android.view.View;
import org.robolectric.annotation.Implementation;
import org.robolectric.annotation.Implements;
import org.robolectric.annotation.RealObject;
import org.robolectric.shadow.api.Shadow;
import org.robolectric.util.ReflectionHelpers.ClassParameter;

/**
 * apklayer patch: remembers the newest DragShadowBuilder. View.startDragAndDrop draws it into a surface nothing shows here, and hands the window
 * session only that surface; HostDrag draws the builder itself. Apps make the builder for the drag they start next.
 */
@Implements(View.DragShadowBuilder.class)
public class ShadowHostDragShadowBuilder {
    static View.DragShadowBuilder newest;
    @RealObject private View.DragShadowBuilder real;

    @Implementation protected void __constructor__(View view) {
        Shadow.invokeConstructor(View.DragShadowBuilder.class, real, ClassParameter.from(View.class, view));
        newest = real;
    }

    @Implementation protected void __constructor__() {
        Shadow.invokeConstructor(View.DragShadowBuilder.class, real);
        newest = real;
    }
}
