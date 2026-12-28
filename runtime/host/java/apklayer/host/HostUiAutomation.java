package apklayer.host;

import android.os.Handler;
import android.os.Looper;
import java.util.List;
import java.util.concurrent.Callable;
import java.util.concurrent.CompletableFuture;
import java.util.concurrent.TimeUnit;

/**
 * `apklayer ui <command> <package> ...` in the app's window process (the hub's ENDPOINT_UI, HubDirectory.dump): what uiautomator and `input` give
 * a CI job on Android. Runs on a binder thread; reads the windows on the main thread (HostUiTree) and sends input the way the shell's does
 * (HostInput.onHostEvent on the main thread: a touchscreen finger, the host key path, the IME's commit). Coordinates are app pixels, the
 * dump's bounds. The answer is text; a failure is one line starting "ERROR: ".
 *
 *   dump                                the windows as uiautomator XML
 *   find SELECTOR...                    every matching node, one line each (HostUiTree.line)
 *   tap X Y | tap SELECTOR...           a finger tap at the point or the match's center
 *   longtap X Y | longtap SELECTOR...   a finger held for LONG_MS
 *   swipe X1 Y1 X2 Y2 [MS]              a finger drag (default 300 ms)
 *   text STRING                         committed into the focused text field, as an input method does
 *   key CODE|NAME                       a key press: an Android keycode number or name (BACK, ENTER, KEYCODE_TAB...)
 *   back                                key BACK
 *   act X Y NAME [ARGS]                 an accessibility action on the view at that point (what AccessibilityNodeInfo.performAction does for a screen reader):
 *                                       select START END | insert POS STRING | delete START END | settext STRING | value N | reveal | focus | scrollf | scrollb
 *   watch [HASH]                        answers when the windows' dump differs from the one with that hash (its first line; at most WATCH_MS, then "unchanged"):
 *                                       "HASH\nXML", the screen reader helper's event source instead of polling
 *   wait [timeout=MS] [SELECTOR...]     until a node matches (default 10000 ms), without a selector until a window shows; prints it
 *   gone [timeout=MS] SELECTOR...       until no node matches
 * SELECTOR: HostUiTree.Selector's KEY=VALUE terms.
 */
final class HostUiAutomation {
    private HostUiAutomation() {}

    static final int FINGER = 9;  // a shell finger id of its own: a person's touches on the same window keep theirs
    static final long WATCH_MS = 4000;
    static final long LONG_MS = 800, MAIN_MS = 5000, POLL_MS = 200, DEFAULT_WAIT_MS = 10_000;
    private static final Handler MAIN = new Handler(Looper.getMainLooper());

    static String run(List<String> args) {
        try {
            if (args.isEmpty()) throw new IllegalArgumentException("no command");
            String cmd = args.get(0);
            List<String> rest = args.subList(1, args.size());
            return switch (cmd) {
                case "dump" -> onMain(() -> HostUiTree.xml(HostUiTree.snapshot()));
                case "find" -> find(new HostUiTree.Selector(rest));
                case "tap" -> { int[] p = point(rest); touch(p[0], p[1], p[0], p[1], 0); yield "tap " + p[0] + "," + p[1] + "\n"; }
                case "longtap" -> { int[] p = point(rest); touch(p[0], p[1], p[0], p[1], LONG_MS); yield "longtap " + p[0] + "," + p[1] + "\n"; }
                case "swipe" -> {
                    if (rest.size() < 4) throw new IllegalArgumentException("swipe X1 Y1 X2 Y2 [MS]");
                    int[] v = rest.stream().limit(4).mapToInt(Integer::parseInt).toArray();
                    touch(v[0], v[1], v[2], v[3], rest.size() > 4 ? Long.parseLong(rest.get(4)) : 300);
                    yield "swipe " + v[0] + "," + v[1] + " -> " + v[2] + "," + v[3] + "\n";
                }
                case "text" -> {
                    if (rest.isEmpty()) throw new IllegalArgumentException("text STRING");
                    String s = String.join(" ", rest);
                    HostInput input = input();
                    if (!onMain(() -> input.textCommit != null && input.textCommit.test(s))) yield "ERROR: no text field has focus (tap one first)\n";
                    yield "text " + s.length() + " characters\n";
                }
                case "key" -> { if (rest.size() != 1) throw new IllegalArgumentException("key CODE|NAME"); int code = keycode(rest.get(0)); key(code); yield "key " + code + "\n"; }
                case "back" -> { key(android.view.KeyEvent.KEYCODE_BACK); yield "key 4\n"; }
                case "act" -> act(rest);
                case "watch" -> watch(rest.isEmpty() ? "" : rest.get(0));
                case "wait", "gone" -> waitFor(cmd.equals("wait"), rest);
                default -> throw new IllegalArgumentException("unknown command " + cmd);
            };
        } catch (IllegalArgumentException bad) {
            return "ERROR: " + bad.getMessage() + "\n";
        } catch (RuntimeException failure) {
            System.out.println("[apklayer] ui: " + args + " failed: " + failure);
            return "ERROR: " + failure + "\n";
        }
    }

    private static String watch(String hash) {
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(WATCH_MS);
        while (true) {
            String xml = onMain(() -> HostUiTree.xml(HostUiTree.snapshot()));
            String now = Integer.toString(xml.hashCode());
            if (!now.equals(hash)) return now + "\n" + xml;
            if (System.nanoTime() > deadline) return "unchanged\n";
            sleep(POLL_MS / 2);
        }
    }

    /** The view at X Y performs the named action on the main thread; "ERROR: ..." when there is no such view or the view refuses. */
    private static String act(List<String> rest) {
        if (rest.size() < 3) throw new IllegalArgumentException("act X Y NAME [ARGS]");
        int x = Integer.parseInt(rest.get(0)), y = Integer.parseInt(rest.get(1));
        String name = rest.get(2), arg = String.join(" ", rest.subList(3, rest.size()));
        return onMain(() -> {
            HostUiTree.Node n = HostUiTree.at(HostUiTree.snapshot(), x, y);
            if (n == null) return "ERROR: no view at " + x + "," + y + "\n";
            android.view.View v = n.view;
            android.os.Bundle b = new android.os.Bundle();
            int action;
            switch (name) {
                case "select" -> { String[] se = arg.split(" "); b.putInt(android.view.accessibility.AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_START_INT, Integer.parseInt(se[0]));
                    b.putInt(android.view.accessibility.AccessibilityNodeInfo.ACTION_ARGUMENT_SELECTION_END_INT, Integer.parseInt(se[1])); action = android.view.accessibility.AccessibilityNodeInfo.ACTION_SET_SELECTION; }
                case "settext" -> { b.putCharSequence(android.view.accessibility.AccessibilityNodeInfo.ACTION_ARGUMENT_SET_TEXT_CHARSEQUENCE, arg); action = android.view.accessibility.AccessibilityNodeInfo.ACTION_SET_TEXT; }
                case "value" -> { if (!(v instanceof android.widget.ProgressBar bar)) return "ERROR: not a range\n"; bar.setProgress(Integer.parseInt(arg)); return "act value ok\n"; }
                case "scrollf" -> action = android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_FORWARD;
                case "scrollb" -> action = android.view.accessibility.AccessibilityNodeInfo.ACTION_SCROLL_BACKWARD;
                case "focus" -> { return v.requestFocus() ? "act focus ok\n" : "ERROR: focus refused\n"; }
                case "reveal" -> { return v.requestRectangleOnScreen(new android.graphics.Rect(0, 0, v.getWidth(), v.getHeight()), true) ? "act reveal ok\n" : "ERROR: nothing scrolled for " + v.getClass().getSimpleName() + " in " + v.getParent() + " at " + n.bounds + " size " + v.getWidth() + "x" + v.getHeight() + "\n"; }
                case "insert", "delete" -> {
                    if (!(v instanceof android.widget.EditText e)) return "ERROR: not an editable text\n";
                    String[] a = arg.split(" ", 2);
                    int at = Integer.parseInt(a[0]);
                    if (name.equals("insert")) e.getText().insert(Math.min(at, e.length()), a.length > 1 ? a[1] : "");
                    else e.getText().delete(at, Math.min(Integer.parseInt(a[1]), e.length()));
                    return "act " + name + " ok\n";
                }
                default -> throw new IllegalArgumentException("unknown action " + name);
            }
            return v.performAccessibilityAction(action, b) ? "act " + name + " ok\n" : "ERROR: the view refused " + name + "\n";
        });
    }

    private static String find(HostUiTree.Selector selector) {
        List<HostUiTree.Node> found = onMain(() -> selector.all(HostUiTree.snapshot()));
        StringBuilder out = new StringBuilder();
        for (HostUiTree.Node n : found) out.append(HostUiTree.line(n)).append('\n');
        return found.isEmpty() ? "ERROR: no node matches\n" : out.toString();
    }

    /** X Y, or a selector's match's center (in front first). */
    private static int[] point(List<String> rest) {
        if (rest.size() == 2 && rest.get(0).matches("-?\\d+") && rest.get(1).matches("-?\\d+"))
            return new int[] {Integer.parseInt(rest.get(0)), Integer.parseInt(rest.get(1))};
        HostUiTree.Selector selector = new HostUiTree.Selector(rest);
        HostUiTree.Node n = onMain(() -> selector.find(HostUiTree.snapshot()));
        if (n == null) throw new IllegalArgumentException("no node matches " + String.join(" ", rest));
        return new int[] {n.centerX(), n.centerY()};
    }

    private static String waitFor(boolean present, List<String> rest) {
        long timeout = DEFAULT_WAIT_MS;
        if (!rest.isEmpty() && rest.get(0).startsWith("timeout=")) { timeout = Long.parseLong(rest.get(0).substring(8)); rest = rest.subList(1, rest.size()); }
        HostUiTree.Selector selector = present && rest.isEmpty() ? null : new HostUiTree.Selector(rest);  // no selector: until a window shows
        long deadline = System.nanoTime() + TimeUnit.MILLISECONDS.toNanos(timeout);
        while (true) {
            HostUiTree.Node n;
            try {
                n = onMain(() -> { List<HostUiTree.Node> roots = HostUiTree.snapshot(); return selector != null ? selector.find(roots) : roots.isEmpty() ? null : roots.get(roots.size() - 1); });
            } catch (IllegalStateException busy) {  // the main thread is busy (a slow start): that is waiting too, until the deadline
                if (System.nanoTime() > deadline) throw busy;
                continue;
            }
            if (present && n != null) return HostUiTree.line(n) + "\n";
            if (!present && n == null) return "gone\n";
            if (System.nanoTime() > deadline) return "ERROR: " + (present ? "no node matched" : "a node still matched") + " within " + timeout + " ms\n";
            sleep(POLL_MS);
        }
    }

    /** A finger down at (x1, y1), moved to (x2, y2) over ms in ~16 ms steps, up there: the shell's touch events {16, action, finger, x, y}. */
    private static void touch(int x1, int y1, int x2, int y2, long ms) {
        HostInput input = input();
        onMain(() -> { input.onHostEvent(new int[] {16, 0, FINGER, x1, y1}); return null; });
        int steps = (int) Math.max(1, ms / 16);
        for (int i = 1; i <= steps && ms > 0; i++) {
            sleep(ms / steps);
            int x = x1 + (x2 - x1) * i / steps, y = y1 + (y2 - y1) * i / steps;
            if (x2 != x1 || y2 != y1) onMain(() -> { input.onHostEvent(new int[] {16, 2, FINGER, x, y}); return null; });
        }
        if (ms == 0) sleep(50);  // a tap's down and up apart, as the shell's: tap-vs-scroll tracking can swallow a zero-length one
        onMain(() -> { input.onHostEvent(new int[] {16, 1, FINGER, x2, y2}); return null; });
    }

    private static void key(int code) {
        HostInput input = input();
        onMain(() -> { input.onHostEvent(new int[] {12, 0, code, 0, 0}); return null; });
        onMain(() -> { input.onHostEvent(new int[] {12, 1, code, 0, 0}); return null; });
    }

    /** A number, or the name of a KeyEvent.KEYCODE_ constant with or without its prefix (KeyEvent.keyCodeFromString is native). */
    static int keycode(String name) {
        if (name.matches("\\d+")) return Integer.parseInt(name);
        String field = name.toUpperCase(java.util.Locale.ROOT);
        if (!field.startsWith("KEYCODE_")) field = "KEYCODE_" + field;
        try { return android.view.KeyEvent.class.getField(field).getInt(null); }
        catch (ReflectiveOperationException unknown) { throw new IllegalArgumentException("unknown key " + name); }
    }

    private static HostInput input() {
        HostInput input = AppHost.input();
        if (input == null) throw new IllegalStateException("the app's input is not set up yet");
        return input;
    }

    /** The work on the main thread, its result here: the windows and the input path belong to it. */
    private static <T> T onMain(Callable<T> work) {
        CompletableFuture<T> result = new CompletableFuture<>();
        MAIN.post(() -> { try { result.complete(work.call()); } catch (Throwable failure) { result.completeExceptionally(failure); } });
        try { return result.get(MAIN_MS, TimeUnit.MILLISECONDS); }
        catch (java.util.concurrent.TimeoutException busy) { throw new IllegalStateException("the app's main thread did not answer in " + MAIN_MS + " ms"); }
        catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); throw new IllegalStateException(interrupted); }
        catch (java.util.concurrent.ExecutionException failure) {
            throw failure.getCause() instanceof RuntimeException r ? r : new IllegalStateException(failure.getCause());
        }
    }

    private static void sleep(long ms) {
        try { Thread.sleep(ms); } catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); throw new IllegalStateException(interrupted); }
    }
}
