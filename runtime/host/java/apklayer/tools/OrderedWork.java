package apklayer.tools;

import java.util.List;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

/**
 * The jar tools' per-class passes (DenyInstrument, VerifyInstall, PreInstrument) on every core: the work runs on a pool, the results reach one consumer on the
 * calling thread in the items' order (a jar written from them is the one a single thread writes). At most two batches' results are held at a time, as in
 * dex2jvm's DexConverter.forEach: a large app's classes do not all fit the heap.
 */
final class OrderedWork {
    private OrderedWork() {}

    private static final int BATCH = 256, MAX_THREADS = 8;

    interface Work<T, R> { R apply(T item) throws Exception; }
    interface Sink<R> { void accept(R result) throws Exception; }

    static <T, R> void forEach(List<T> items, Work<T, R> work, Sink<R> sink) throws Exception {
        ExecutorService pool = Executors.newFixedThreadPool(Math.min(Runtime.getRuntime().availableProcessors(), MAX_THREADS));
        try {
            // a window of 2 * BATCH items in flight: the pool keeps working while the consumer drains the oldest (no idle tail per batch)
            java.util.ArrayDeque<Future<R>> pending = new java.util.ArrayDeque<>(2 * BATCH);
            int next = 0;
            while (next < items.size() || !pending.isEmpty()) {
                while (next < items.size() && pending.size() < 2 * BATCH) {
                    T item = items.get(next++);
                    pending.add(pool.submit(() -> work.apply(item)));
                }
                try { sink.accept(pending.poll().get()); }  // written: its bytes are garbage now
                catch (ExecutionException failed) {
                    if (failed.getCause() instanceof Exception cause) throw cause;
                    throw (Error) failed.getCause();
                }
            }
        } finally {
            pool.shutdownNow();
        }
    }
}
