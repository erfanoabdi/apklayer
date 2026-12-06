package apklayer.host;

import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * One FIFO per key (a target process), drained on a shared pool: tasks of one key run one at a time in the order they came, tasks of different keys
 * run side by side. What the activity manager's per-process broadcast queues (BroadcastProcessQueue) and ContentService's oneway calls to each
 * observer give: a slow or hung target holds only its own queue, never another process's or the caller. A queue ends when it is empty.
 */
final class HubSerialQueues {
    private final String name;
    private final int limit;  // most tasks waiting on one key; more are dropped (a hung process does not collect a notifyChange storm forever)
    private final Map<Object, ArrayDeque<Runnable>> queues = new HashMap<>();
    private final ExecutorService pool;

    HubSerialQueues(String name, int limit) {
        this.name = name; this.limit = limit;
        this.pool = Executors.newCachedThreadPool(task -> { Thread thread = new Thread(task, name); thread.setDaemon(true); return thread; });
    }

    /** Queues the task behind the key's earlier ones; false when the key already has {@code limit} waiting (the task is dropped). */
    boolean execute(Object key, Runnable task) {
        synchronized (queues) {
            ArrayDeque<Runnable> waiting = queues.get(key);
            if (waiting != null) {
                if (waiting.size() >= limit) return false;
                waiting.add(task); return true;
            }
            queues.put(key, new ArrayDeque<>());  // present and empty: the key's task runs now
        }
        pool.execute(() -> drain(key, task));
        return true;
    }

    private void drain(Object key, Runnable first) {
        Thread thread = Thread.currentThread();
        thread.setName(name + " " + key);
        for (Runnable task = first; task != null; ) {
            try { task.run(); }
            catch (Throwable failure) { System.out.println("[apklayer-hub] " + name + " " + key + ": " + failure); }
            synchronized (queues) {
                task = queues.get(key).poll();
                if (task == null) queues.remove(key);
            }
        }
        thread.setName(name);
    }
}
