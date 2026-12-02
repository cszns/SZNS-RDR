package dev.nxnative.android;

import java.util.Arrays;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ScheduledThreadPoolExecutor;
import java.util.concurrent.TimeUnit;
import java.util.function.BooleanSupplier;
import java.util.function.IntConsumer;

/** Reconcile only after observed transitions, on a serial worker outside rendering and UI. */
final class RdrAffinityRecovery {
    enum Signal { WINDOW_FOCUS, TOP_RESUMED, RESUMED, SURFACE }

    interface Cancellation { void cancel(); }
    interface Scheduler { Cancellation schedule(long delayMs, Runnable task); }

    private static final long[] DELAYS_MS = {100, 500, 1000, 2000, 4000, 8000, 15000, 30000};
    private static final class Worker {
        static final ScheduledThreadPoolExecutor EXECUTOR = make();

        private static ScheduledThreadPoolExecutor make() {
            ScheduledThreadPoolExecutor service = new ScheduledThreadPoolExecutor(1, task -> {
                Thread thread = new Thread(task, "rdr-affinity");
                thread.setDaemon(true);
                return thread;
            });
            service.setRemoveOnCancelPolicy(true);
            return service;
        }

        static Cancellation schedule(long delayMs, Runnable callback) {
            ScheduledFuture<?> future = EXECUTOR.schedule(callback, delayMs, TimeUnit.MILLISECONDS);
            return () -> future.cancel(false);
        }
    }

    private final BooleanSupplier enabled;
    private final IntConsumer reconcile;
    private final Scheduler scheduler;
    private final byte[] seen = new byte[Signal.values().length];
    private final Cancellation[] pending = new Cancellation[DELAYS_MS.length];
    private long generation;
    private boolean active;

    RdrAffinityRecovery(BooleanSupplier enabled, IntConsumer reconcile) {
        this(enabled, reconcile, Worker::schedule);
    }

    RdrAffinityRecovery(BooleanSupplier enabled, IntConsumer reconcile, Scheduler scheduler) {
        this.enabled = enabled;
        this.reconcile = reconcile;
        this.scheduler = scheduler;
        Arrays.fill(seen, (byte) -1);
    }

    synchronized void start() {
        if (active) return;
        active = true;
        Arrays.fill(seen, (byte) -1);
    }

    synchronized void stop() {
        active = false;
        invalidate();
    }

    synchronized boolean signal(Signal signal, boolean present) {
        if (!active || !enabled.getAsBoolean()) return false;
        int index = signal.ordinal();
        byte value = (byte) (present ? 1 : 0);
        if (seen[index] == value) return false;
        seen[index] = value;
        invalidate();
        final long burst = generation;
        for (int i = 0; i < DELAYS_MS.length; i++) {
            final int pass = i;
            pending[i] = scheduler.schedule(DELAYS_MS[i], () -> runPass(burst, pass));
        }
        return true;
    }

    private void invalidate() {
        ++generation;
        for (int i = 0; i < pending.length; i++) {
            if (pending[i] != null) pending[i].cancel();
            pending[i] = null;
        }
    }

    private void runPass(long burst, int pass) {
        synchronized (this) {
            if (!active || generation != burst || !enabled.getAsBoolean()) return;
            pending[pass] = null;
        }
        // Already dispatched work can finish; cancellation removes subsequent passes.
        reconcile.accept(pass + 1);
    }
}
