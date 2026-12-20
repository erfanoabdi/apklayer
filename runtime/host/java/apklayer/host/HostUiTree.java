package apklayer.host;

import android.graphics.Rect;
import android.view.View;
import android.view.ViewGroup;
import android.view.accessibility.AccessibilityNodeInfo;
import android.view.accessibility.AccessibilityNodeProvider;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;
import java.util.regex.Pattern;

/**
 * The app's windows as a node tree, what `uiautomator dump` gives on Android (`apklayer ui`, HostUiAutomation): one node per shown view, and the
 * virtual nodes of a view's AccessibilityNodeProvider (Compose, WebView), with uiautomator's attributes. Bounds are app pixels on the app's
 * screen (View.getLocationOnScreen), the coordinates `apklayer ui tap` takes. Built on the main thread.
 */
final class HostUiTree {
    private HostUiTree() {}

    static final class Node {
        String text = "", resourceId = "", className = "", pkg = "", desc = "";
        boolean checkable, checked, clickable, enabled, focusable, focused, scrollable, longClickable, password, selected;
        final Rect bounds = new Rect();
        int index, selStart = -1, selEnd = -1, viewId = View.NO_ID, labelFor = View.NO_ID;
        boolean hasValue;  // a range (SeekBar, ProgressBar): valueNow within valueMin..valueMax
        int valueNow, valueMin, valueMax;
        View view;  // the real view (null for a provider's virtual node): `apklayer ui act` works on it
        final List<Node> children = new ArrayList<>();
        int centerX() { return bounds.centerX(); }
        int centerY() { return bounds.centerY(); }
    }

    /** The shown windows' roots, bottom to top (WindowOrder: the screen's stacking). */
    static List<Node> snapshot() {
        Object wmg = android.view.WindowManagerGlobal.getInstance();
        List<View> views = new ArrayList<>(org.robolectric.util.ReflectionHelpers.<List<View>>getField(wmg, "mViews"));
        List<android.view.WindowManager.LayoutParams> params = org.robolectric.util.ReflectionHelpers.getField(wmg, "mParams");
        long[] keys = org.robolectric.shadows.WindowOrder.keys(views, params);
        Integer[] order = new Integer[views.size()];
        for (int i = 0; i < order.length; i++) order[i] = i;
        java.util.Arrays.sort(order, (a, b) -> Long.compare(keys[a], keys[b]));
        List<Node> roots = new ArrayList<>();
        for (int i : order) {
            View root = views.get(i);
            if (!root.isAttachedToWindow() || !org.robolectric.shadows.AppVisibility.shown(root)) continue;
            int[] at = new int[2];
            root.getLocationOnScreen(at);
            Rect window = new Rect(at[0], at[1], at[0] + root.getWidth(), at[1] + root.getHeight());
            Node n = view(root, window, 0);
            if (n != null) { n.index = roots.size(); roots.add(n); }
        }
        return roots;
    }

    private static Node view(View v, Rect window, int depth) {
        if (v.getVisibility() != View.VISIBLE || depth > 100) return null;
        Rect r = new Rect();
        int[] at = new int[2];
        v.getLocationOnScreen(at);
        r.set(at[0], at[1], at[0] + v.getWidth(), at[1] + v.getHeight());
        if (!r.intersect(window)) return null;  // outside its window (scrolled away, clipped): not on screen
        Node n = new Node();
        n.bounds.set(r);
        CharSequence cls = v.getAccessibilityClassName();
        n.className = cls != null ? cls.toString() : v.getClass().getName();
        n.pkg = v.getContext().getPackageName();
        if (v.getId() != View.NO_ID && (v.getId() >>> 24) != 0) try { /* a generated id has no resource name, and Resources logs the miss */ n.resourceId = v.getResources().getResourceName(v.getId()); } catch (RuntimeException noName) { }
        if (v.getContentDescription() != null) n.desc = v.getContentDescription().toString();
        if (v instanceof android.widget.TextView t) {
            int type = t.getInputType(), kind = type & android.text.InputType.TYPE_MASK_CLASS, variation = type & android.text.InputType.TYPE_MASK_VARIATION;
            n.password = t.getTransformationMethod() instanceof android.text.method.PasswordTransformationMethod
                    || kind == android.text.InputType.TYPE_CLASS_TEXT && (variation == android.text.InputType.TYPE_TEXT_VARIATION_PASSWORD || variation == android.text.InputType.TYPE_TEXT_VARIATION_WEB_PASSWORD)
                    || kind == android.text.InputType.TYPE_CLASS_NUMBER && variation == android.text.InputType.TYPE_NUMBER_VARIATION_PASSWORD;
            CharSequence text = t.getText();
            if (text != null && !n.password) n.text = text.toString();  // a password's characters stay out of CI logs
        }
        if (v instanceof android.widget.Checkable c) { n.checkable = true; n.checked = c.isChecked(); }
        n.clickable = v.isClickable();
        n.longClickable = v.isLongClickable();
        n.enabled = v.isEnabled();
        n.focusable = v.isFocusable();
        n.focused = v.isFocused();
        n.selected = v.isSelected();
        n.view = v;
        n.viewId = v.getId();
        n.labelFor = v.getLabelFor();
        if (v instanceof android.widget.TextView t) { n.selStart = t.getSelectionStart(); n.selEnd = t.getSelectionEnd(); }
        if (v instanceof android.widget.ProgressBar p && !p.isIndeterminate()) { n.hasValue = true; n.valueNow = p.getProgress(); n.valueMin = p.getMin(); n.valueMax = p.getMax(); }
        n.scrollable = v.canScrollVertically(1) || v.canScrollVertically(-1) || v.canScrollHorizontally(1) || v.canScrollHorizontally(-1);
        AccessibilityNodeProvider provider = v.getAccessibilityNodeProvider();
        if (provider != null) {  // Compose, WebView: their content exists only as these nodes
            AccessibilityNodeInfo host = provider.createAccessibilityNodeInfo(AccessibilityNodeProvider.HOST_VIEW_ID);
            if (host != null) for (int c = 0; c < host.getChildCount(); c++) add(n, virtual(provider, AccessibilityNodeInfo.getVirtualDescendantId(host.getChildId(c)), window, depth + 1));
        }
        if (v instanceof ViewGroup g) for (int c = 0; c < g.getChildCount(); c++) add(n, view(g.getChildAt(c), window, depth + 1));
        return n;
    }

    private static Node virtual(AccessibilityNodeProvider provider, int id, Rect window, int depth) {
        if (depth > 100) return null;
        AccessibilityNodeInfo info = provider.createAccessibilityNodeInfo(id);
        if (info == null || !info.isVisibleToUser()) return null;
        Node n = new Node();
        info.getBoundsInScreen(n.bounds);
        if (!n.bounds.intersect(window)) return null;
        n.text = info.isPassword() || info.getText() == null ? "" : info.getText().toString();
        n.resourceId = info.getViewIdResourceName() == null ? "" : info.getViewIdResourceName();
        n.className = info.getClassName() == null ? "android.view.View" : info.getClassName().toString();
        n.pkg = info.getPackageName() == null ? "" : info.getPackageName().toString();
        n.desc = info.getContentDescription() == null ? "" : info.getContentDescription().toString();
        n.checkable = info.isCheckable(); n.checked = info.isChecked(); n.clickable = info.isClickable(); n.enabled = info.isEnabled();
        n.focusable = info.isFocusable(); n.focused = info.isFocused(); n.scrollable = info.isScrollable(); n.longClickable = info.isLongClickable();
        n.password = info.isPassword(); n.selected = info.isSelected();
        AccessibilityNodeInfo.RangeInfo range = info.getRangeInfo();
        if (range != null) { n.hasValue = true; n.valueNow = (int) range.getCurrent(); n.valueMin = (int) range.getMin(); n.valueMax = (int) range.getMax(); }
        for (int c = 0; c < info.getChildCount(); c++) add(n, virtual(provider, AccessibilityNodeInfo.getVirtualDescendantId(info.getChildId(c)), window, depth + 1));
        return n;
    }

    /** The view node a point names: the deepest one whose center is the point (a tap's target), else the deepest that holds it; the frontmost window first. */
    static Node at(List<Node> roots, int x, int y) {
        for (boolean centered : new boolean[] {true, false})
            for (int w = roots.size() - 1; w >= 0; w--) {
                Node hit = deepest(roots.get(w), x, y, centered);
                if (hit != null) return hit;
            }
        return null;
    }

    private static Node deepest(Node n, int x, int y, boolean centered) {
        for (Node c : n.children) { Node hit = deepest(c, x, y, centered); if (hit != null) return hit; }  // a scrolled child lies outside its parent's bounds
        return n.view != null && n.bounds.contains(x, y) && (!centered || n.centerX() == x && n.centerY() == y) ? n : null;
    }

    private static void add(Node parent, Node child) {
        if (child == null) return;
        child.index = parent.children.size();
        parent.children.add(child);
    }

    /** uiautomator's dump format (Appium and uiautomator2 parse it). */
    static String xml(List<Node> roots) {
        StringBuilder out = new StringBuilder("<?xml version='1.0' encoding='UTF-8' standalone='yes' ?>\n<hierarchy rotation=\"0\">\n");
        for (Node n : roots) xml(out, n, 1);
        return out.append("</hierarchy>\n").toString();
    }

    private static void xml(StringBuilder out, Node n, int depth) {
        out.append("  ".repeat(depth)).append("<node index=\"").append(n.index).append('"');
        attr(out, "text", n.text); attr(out, "resource-id", n.resourceId); attr(out, "class", n.className); attr(out, "package", n.pkg);
        attr(out, "content-desc", n.desc);
        attr(out, "checkable", n.checkable); attr(out, "checked", n.checked); attr(out, "clickable", n.clickable); attr(out, "enabled", n.enabled);
        attr(out, "focusable", n.focusable); attr(out, "focused", n.focused); attr(out, "scrollable", n.scrollable); attr(out, "long-clickable", n.longClickable);
        attr(out, "password", n.password); attr(out, "selected", n.selected);
        if (n.selStart >= 0) { attr(out, "sel-start", String.valueOf(n.selStart)); attr(out, "sel-end", String.valueOf(n.selEnd)); }
        if (n.hasValue) { attr(out, "value-now", String.valueOf(n.valueNow)); attr(out, "value-min", String.valueOf(n.valueMin)); attr(out, "value-max", String.valueOf(n.valueMax)); }
        if (n.viewId != View.NO_ID) attr(out, "view-id", String.valueOf(n.viewId));
        if (n.labelFor != View.NO_ID) attr(out, "label-for", String.valueOf(n.labelFor));
        attr(out, "bounds", "[" + n.bounds.left + "," + n.bounds.top + "][" + n.bounds.right + "," + n.bounds.bottom + "]");
        if (n.children.isEmpty()) { out.append(" />\n"); return; }
        out.append(">\n");
        for (Node c : n.children) xml(out, c, depth + 1);
        out.append("  ".repeat(depth)).append("</node>\n");
    }

    private static void attr(StringBuilder out, String name, boolean value) { attr(out, name, value ? "true" : "false"); }

    private static void attr(StringBuilder out, String name, String value) {
        out.append(' ').append(name).append("=\"");
        for (int i = 0; i < value.length(); i++) {
            char c = value.charAt(i);
            switch (c) {
                case '&' -> out.append("&amp;");
                case '<' -> out.append("&lt;");
                case '>' -> out.append("&gt;");
                case '"' -> out.append("&quot;");
                case '\n' -> out.append("&#10;");
                case '\r' -> out.append("&#13;");
                case '\t' -> out.append("&#9;");
                default -> { if (c >= 0x20 || c == '\t') out.append(c); }  // XML 1.0 has no other control characters
            }
        }
        out.append('"');
    }

    /**
     * A selector: KEY=VALUE terms that must all hold. text, desc (exact), text~, desc~ (contains, case ignored), text/, desc/ (a regular
     * expression, whole string), id (the full resource name or its entry name), class (the full or the simple name), clickable, checked,
     * enabled, selected, focused, scrollable (true|false), index (the n-th match, from 0; default 0).
     */
    static final class Selector {
        private final List<String[]> terms = new ArrayList<>();
        int nth;
        Selector(List<String> args) {
            for (String a : args) {
                int eq = a.indexOf('=');
                if (eq <= 0) throw new IllegalArgumentException("selector term without KEY=VALUE: " + a);
                String key = a.substring(0, eq), value = a.substring(eq + 1);
                if (key.equals("index")) { nth = Integer.parseInt(value); continue; }
                if (!List.of("text", "text~", "text/", "desc", "desc~", "desc/", "id", "class", "clickable", "checked", "enabled", "selected", "focused", "scrollable").contains(key))
                    throw new IllegalArgumentException("unknown selector key " + key);
                if (key.endsWith("/")) Pattern.compile(value);  // a bad expression fails now, not per node
                terms.add(new String[] {key, value});
            }
            if (terms.isEmpty()) throw new IllegalArgumentException("empty selector");
        }

        boolean matches(Node n) {
            for (String[] t : terms) {
                String v = t[1];
                boolean ok = switch (t[0]) {
                    case "text" -> n.text.equals(v);
                    case "desc" -> n.desc.equals(v);
                    case "text~" -> n.text.toLowerCase(Locale.ROOT).contains(v.toLowerCase(Locale.ROOT));
                    case "desc~" -> n.desc.toLowerCase(Locale.ROOT).contains(v.toLowerCase(Locale.ROOT));
                    case "text/" -> Pattern.compile(v, Pattern.DOTALL).matcher(n.text).matches();
                    case "desc/" -> Pattern.compile(v, Pattern.DOTALL).matcher(n.desc).matches();
                    case "id" -> n.resourceId.equals(v) || n.resourceId.endsWith(":id/" + v);
                    case "class" -> n.className.equals(v) || n.className.endsWith("." + v);
                    case "clickable" -> n.clickable == Boolean.parseBoolean(v);
                    case "checked" -> n.checked == Boolean.parseBoolean(v);
                    case "enabled" -> n.enabled == Boolean.parseBoolean(v);
                    case "selected" -> n.selected == Boolean.parseBoolean(v);
                    case "focused" -> n.focused == Boolean.parseBoolean(v);
                    case "scrollable" -> n.scrollable == Boolean.parseBoolean(v);
                    default -> false;
                };
                if (!ok) return false;
            }
            return true;
        }

        /** Every match in document order, the topmost window's last. */
        List<Node> all(List<Node> roots) {
            List<Node> out = new ArrayList<>();
            for (Node r : roots) collect(r, out);
            return out;
        }

        private void collect(Node n, List<Node> out) {
            if (matches(n)) out.add(n);
            for (Node c : n.children) collect(c, out);
        }

        /** The index-th match, counting from the topmost window down (what is in front is what a person would tap); null when there is none. */
        Node find(List<Node> roots) {
            for (int w = roots.size() - 1, seen = 0; w >= 0; w--) {
                List<Node> in = new ArrayList<>();
                collect(roots.get(w), in);
                if (nth - seen < in.size()) return in.get(nth - seen);
                seen += in.size();
            }
            return null;
        }
    }

    /** One line per node: bounds, center, class, id, text, desc (`apklayer ui find`). */
    static String line(Node n) {
        return "[" + n.bounds.left + "," + n.bounds.top + "][" + n.bounds.right + "," + n.bounds.bottom + "] center=" + n.centerX() + "," + n.centerY()
                + " class=" + n.className + (n.resourceId.isEmpty() ? "" : " id=" + n.resourceId) + (n.text.isEmpty() ? "" : " text=\"" + n.text.replace("\n", "\\n") + "\"")
                + (n.desc.isEmpty() ? "" : " desc=\"" + n.desc.replace("\n", "\\n") + "\"") + (n.clickable ? " clickable" : "") + (n.enabled ? "" : " disabled")
                + (n.checked ? " checked" : "") + (n.focused ? " focused" : "");
    }
}
