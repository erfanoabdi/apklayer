package apklayer.tools;

import java.util.ArrayList;
import java.util.List;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.Future;

/**
 * The jar tools' per-class passes (DenyInstrument, VerifyInstall, PreInstrument) on every core: the work runs on a pool, the results reach one consumer on the
 * calling thread in the items' order (a jar written from them is the one a single thread writes). Only a batch's results are held at a time, as in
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
            for (int start = 0; start < items.size(); start += BATCH) {
                List<Future<R>> pending = new ArrayList<>(BATCH);
                for (T item : items.subList(start, Math.min(start + BATCH, items.size()))) pending.add(pool.submit(() -> work.apply(item)));
                for (int i = 0; i < pending.size(); i++) {
                    try { sink.accept(pending.get(i).get()); }
                    catch (ExecutionException failed) {
                        if (failed.getCause() instanceof Exception cause) throw cause;
                        throw (Error) failed.getCause();
                    }
                    pending.set(i, null);  // written: its bytes are garbage now
                }
            }
        } finally {
            pool.shutdownNow();
        }
    }
}
