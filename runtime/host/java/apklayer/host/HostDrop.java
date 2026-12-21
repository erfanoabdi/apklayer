package apklayer.host;

import android.content.ClipData;
import android.view.DragEvent;
import android.view.View;
import java.util.List;

/** A drag and drop from the desktop (shell MSG_DROP) as Android's global drag: the whole sequence at once, at the drop point, so views only see it there. */
final class HostDrop {
    static void drop(ClipData clip, int x, int y) {
        if (clip == null) return;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            List<View> views = org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mViews");
            View root = HostWindows.topWindow(views, x, y);
            if (root == null) return;
            int[] at = new int[2];
            root.getLocationOnScreen(at);
            send(root, DragEvent.ACTION_DRAG_STARTED, x - at[0], y - at[1], clip, false);
            send(root, DragEvent.ACTION_DRAG_LOCATION, x - at[0], y - at[1], clip, false);
            boolean taken = send(root, DragEvent.ACTION_DROP, x - at[0], y - at[1], clip, false);
            send(root, DragEvent.ACTION_DRAG_ENDED, 0, 0, clip, taken);
            System.out.println("[apklayer] drop at " + x + "," + y + ": " + clip.getItemCount() + " item(s), " + (taken ? "taken" : "not taken"));
        });
    }

    private static boolean send(View root, int action, int x, int y, ClipData clip, boolean result) {
        DragEvent e = DragEvent.obtain(action, x, y, 0, 0, View.DRAG_FLAG_GLOBAL | View.DRAG_FLAG_GLOBAL_URI_READ, 0, null,
                action == DragEvent.ACTION_DRAG_ENDED ? null : clip.getDescription(), action == DragEvent.ACTION_DROP ? clip : null, null, null, result);
        return root.dispatchDragEvent(e);
    }
}
