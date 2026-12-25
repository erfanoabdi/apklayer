package apklayer.host;

import android.content.ClipData;
import android.content.ClipDescription;
import android.view.DragEvent;
import android.view.View;

/** A drag from the desktop as Android's global drag: while it hovers (shell MSG_DRAG) STARTED and LOCATION, then ENDED; the drop (MSG_DROP) comes once its
 * data is read, as a whole sequence of its own at the drop point. */
final class HostDrop {
    private static View hovered;  // main thread: the window that got the hover's STARTED
    private static ClipDescription description;

    /** The hover's description has one type, the offer's: the data is not read before the drop. */
    static void hover(ShellClient.Hover h) {
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            if (!h.over()) {
                if (hovered != null) send(hovered, DragEvent.ACTION_DRAG_ENDED, 0, 0, description, null, false);
                hovered = null;
                return;
            }
            boolean start = hovered == null;
            if (start) {
                hovered = root(h.x(), h.y());
                if (hovered == null) return;
                String mime = h.mime().split(";", 2)[0];
                description = new ClipDescription("drag", new String[] {mime.contains("/") ? mime : ClipDescription.MIMETYPE_TEXT_PLAIN});
            }
            int[] at = new int[2];
            hovered.getLocationOnScreen(at);
            if (start) send(hovered, DragEvent.ACTION_DRAG_STARTED, h.x() - at[0], h.y() - at[1], description, null, false);
            send(hovered, DragEvent.ACTION_DRAG_LOCATION, h.x() - at[0], h.y() - at[1], description, null, false);
        });
    }

    private static View root(int x, int y) {
        return HostWindows.topWindow(org.robolectric.util.ReflectionHelpers.getField(android.view.WindowManagerGlobal.getInstance(), "mViews"), x, y);
    }

    static void drop(ClipData clip, int x, int y) {
        if (clip == null) return;
        new android.os.Handler(android.os.Looper.getMainLooper()).post(() -> {
            View root = root(x, y);
            if (root == null) return;
            int[] at = new int[2];
            root.getLocationOnScreen(at);
            send(root, DragEvent.ACTION_DRAG_STARTED, x - at[0], y - at[1], clip.getDescription(), null, false);
            send(root, DragEvent.ACTION_DRAG_LOCATION, x - at[0], y - at[1], clip.getDescription(), null, false);
            boolean taken = send(root, DragEvent.ACTION_DROP, x - at[0], y - at[1], clip.getDescription(), clip, false);
            send(root, DragEvent.ACTION_DRAG_ENDED, 0, 0, null, null, taken);
            System.out.println("[apklayer] drop at " + x + "," + y + ": " + clip.getItemCount() + " item(s), " + (taken ? "taken" : "not taken"));
        });
    }

    private static boolean send(View root, int action, int x, int y, ClipDescription description, ClipData clip, boolean result) {
        DragEvent e = DragEvent.obtain(action, x, y, 0, 0, View.DRAG_FLAG_GLOBAL | View.DRAG_FLAG_GLOBAL_URI_READ, 0, null,
                action == DragEvent.ACTION_DRAG_ENDED ? null : description, clip, null, null, result);
        return root.dispatchDragEvent(e);
    }
}
