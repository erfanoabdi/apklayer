package apklayer.host;

import android.os.Handler;
import android.os.Looper;
import android.view.Choreographer;
import android.view.InputEvent;
import android.view.MotionEvent;
import java.util.concurrent.atomic.AtomicInteger;
import java.util.function.Consumer;

/**
 * Pointer motion batched per frame, as Android's InputEventReceiver does (consumeBatchedInputEvents at the frame's CALLBACK_INPUT): the moves of one
 * pointer stream that come between two frames reach the app as one MotionEvent with their history, at the start of the next frame. Anything else
 * (down, up, a pointer added, scroll, keys, a hover enter or exit) sends the batch first, so the order stays. A 1000 Hz mouse or a touchscreen made
 * one dispatch, layout pass and often one draw request per event. -Dapklayer.input.batch=false: every move at once. Main thread only.
 */
final class HostMotionBatch {
    private static final boolean ON = !"false".equals(System.getProperty("apklayer.input.batch"));

    private final Handler main;
    private final Consumer<InputEvent> deliver;  // into the app, on the main thread
    private final Consumer<MotionEvent> hover;   // to the window under the pointer
    private final AtomicInteger posted = new AtomicInteger();  // events posted to the main thread, not dispatched yet
    private MotionEvent batch;
    private boolean batchHover;
    private boolean flushAsked;
    private final Runnable frame = this::onFrame;
    static int moves, dispatches;  // -Dapklayer.perf (AppHost's clock line): moves in, events to the app out; main thread

    HostMotionBatch(Handler main, Consumer<InputEvent> deliver, Consumer<MotionEvent> hover) {
        this.main = main;
        this.deliver = deliver;
        this.hover = hover;
    }

    /** An event for the app (hovering: for the window under the pointer): a move joins the pending batch, anything else goes after it. */
    void send(InputEvent event, boolean hovering) {
        if (!Looper.getMainLooper().isCurrentThread()) { post(event, hovering); return; }
        boolean move = event instanceof MotionEvent m0 && m0.getAction() == (hovering ? MotionEvent.ACTION_HOVER_MOVE : MotionEvent.ACTION_MOVE);
        if (move) moves++;
        if (ON && move && event instanceof MotionEvent m) {
            if (batch != null && batchHover == hovering && sameStream(batch, m, hovering)) {
                append(batch, m);
                return;
            }
            flush();
            batch = m;
            batchHover = hovering;
            if (!flushAsked) {
                flushAsked = true;
                Choreographer.getInstance().postCallback(Choreographer.CALLBACK_INPUT, frame, null);
            }
            return;
        }
        flush();
        post(event, hovering);
    }

    /** Other input for the app (keys, the wheel) is posted after this: the pending moves go first. */
    void flush() {
        MotionEvent b = batch;
        if (b == null) return;
        batch = null;
        post(b, batchHover);
    }

    private void onFrame() {
        flushAsked = false;
        MotionEvent b = batch;
        if (b == null) return;
        batch = null;
        if (posted.get() == 0) dispatch(b, batchHover);  // in this frame, before its animations and traversal
        else post(b, batchHover);  // behind what is still queued
    }

    private void post(InputEvent event, boolean hovering) {
        posted.incrementAndGet();
        main.post(() -> {
            posted.decrementAndGet();
            dispatch(event, hovering);
        });
    }

    private void dispatch(InputEvent event, boolean hovering) {
        dispatches++;
        if (hovering) hover.accept((MotionEvent) event);
        else deliver.accept(event);
    }

    /** Moves of one gesture (hover moves have no down time of their own: HostMouse gives each its event time). */
    private static boolean sameStream(MotionEvent a, MotionEvent b, boolean hovering) {
        int n = a.getPointerCount();
        if (n != b.getPointerCount() || a.getSource() != b.getSource() || !hovering && a.getDownTime() != b.getDownTime() || a.getButtonState() != b.getButtonState()
                || a.getMetaState() != b.getMetaState() || a.getDeviceId() != b.getDeviceId() || a.getFlags() != b.getFlags()) return false;
        for (int i = 0; i < n; i++) if (a.getPointerId(i) != b.getPointerId(i) || a.getToolType(i) != b.getToolType(i)) return false;
        return true;
    }

    private static void append(MotionEvent batch, MotionEvent m) {
        int n = m.getPointerCount();
        MotionEvent.PointerCoords[] coords = new MotionEvent.PointerCoords[n];
        for (int i = 0; i < n; i++) {
            coords[i] = new MotionEvent.PointerCoords();
            m.getPointerCoords(i, coords[i]);
        }
        batch.addBatch(m.getEventTime(), coords, m.getMetaState());
        m.recycle();
    }
}
