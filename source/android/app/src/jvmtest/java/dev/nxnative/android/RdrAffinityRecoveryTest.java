package dev.nxnative.android;

import java.util.ArrayList;
import java.util.Comparator;
import java.util.List;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

public final class RdrAffinityRecoveryTest {
    private static final RdrAffinityRecovery.Signal FOCUS = RdrAffinityRecovery.Signal.WINDOW_FOCUS;
    private static final RdrAffinityRecovery.Signal TOP = RdrAffinityRecovery.Signal.TOP_RESUMED;
    private static final RdrAffinityRecovery.Signal RESUME = RdrAffinityRecovery.Signal.RESUMED;
    private static final RdrAffinityRecovery.Signal SURFACE = RdrAffinityRecovery.Signal.SURFACE;

    private static final class Task {
        long when;
        Runnable callback;
        boolean cancelled;
    }

    private static final class Clock implements RdrAffinityRecovery.Scheduler {
        long now;
        int scheduled;
        final List<Task> tasks = new ArrayList<>();
        final List<Task> all = new ArrayList<>();

        @Override public RdrAffinityRecovery.Cancellation schedule(long delay, Runnable callback) {
            Task task = new Task();
            task.when = now + delay;
            task.callback = callback;
            ++scheduled;
            tasks.add(task);
            all.add(task);
            return () -> {
                task.cancelled = true;
                tasks.remove(task);
            };
        }

        void to(long then) {
            for (;;) {
                Task task = tasks.stream().min(Comparator.comparingLong(t -> t.when)).orElse(null);
                if (task == null || task.when > then) break;
                tasks.remove(task);
                now = task.when;
                if (!task.cancelled) task.callback.run();
            }
            now = then;
        }
    }

    private static final class Case {
        final Clock clock = new Clock();
        final List<Integer> passes = new ArrayList<>();
        final List<Long> times = new ArrayList<>();
        boolean enabled = true;
        int mask = 0xff;
        final RdrAffinityRecovery recovery = new RdrAffinityRecovery(() -> enabled, pass -> {
            passes.add(pass);
            times.add(clock.now);
            // Stub native actuator. This test exercises the real Java scheduler.
            mask &= ~(1 << 7);
        }, clock);
    }

    private static void check(boolean condition, String message) {
        if (!condition) throw new AssertionError(message);
    }

    private static void secondExternalWidening() {
        Case c = new Case();
        c.recovery.start();
        check(c.recovery.signal(FOCUS, false), "focus loss alone should schedule");
        c.clock.to(100);
        check(c.mask == 0x7f, "first recovery");

        c.clock.to(1000);
        c.mask = 0xff;
        c.clock.to(1999);
        check(c.mask == 0xff, "external widening before fourth pass");
        c.clock.to(2000);
        check(c.mask == 0x7f, "fourth pass restored affinity");

        c.clock.to(8000);
        c.mask = 0xff;
        c.clock.to(15000);
        check(c.mask == 0x7f, "late widening recovered");

        c.mask = 0xff;
        c.clock.to(29999);
        check(c.mask == 0xff, "final delayed widening");
        c.clock.to(30000);
        check(c.mask == 0x7f, "final pass restored affinity");

        c.clock.to(1000000);
        check(c.passes.equals(List.of(1, 2, 3, 4, 5, 6, 7, 8)), "no periodic work");
        check(c.times.equals(List.of(100L, 500L, 1000L, 2000L,
                4000L, 8000L, 15000L, 30000L)), "exact fake-clock delays");
    }

    private static void coalescesDuplicateAndReorderedSignals() {
        Case c = new Case();
        c.recovery.start();
        c.recovery.signal(TOP, false);
        c.clock.to(30);
        c.recovery.signal(FOCUS, true);
        c.clock.to(55);
        check(!c.recovery.signal(FOCUS, true), "duplicate focus ignored");
        c.recovery.signal(RESUME, true);
        c.clock.to(90);
        c.recovery.signal(TOP, true);
        c.clock.to(30100);
        check(c.passes.equals(List.of(1, 2, 3, 4, 5, 6, 7, 8)), "coalesced to latest burst");
        check(c.times.equals(List.of(190L, 590L, 1090L, 2090L, 4090L, 8090L, 15090L, 30090L)), "duplicate did not restart timers");
    }

    private static void stopAndRecreateRejectsStaleWork() {
        Case c = new Case();
        c.recovery.start();
        c.recovery.signal(TOP, true);
        Task stale = c.clock.all.get(0);
        c.clock.to(50);
        c.recovery.stop();
        c.recovery.signal(FOCUS, false);
        stale.callback.run(); // Model a cancelled executor task already dequeued.
        c.clock.to(900);
        check(c.passes.isEmpty() && c.clock.tasks.isEmpty(), "old activity discarded");
        c.recovery.start();
        c.recovery.signal(TOP, true);
        c.clock.to(1399);
        check(c.passes.equals(List.of(1)), "new activity got independent work");
    }

    private static void offAndMissingEventsDoNoWork() {
        Case c = new Case();
        c.recovery.start();
        c.clock.to(100000);
        check(c.clock.scheduled == 0, "no callbacks means no polling");
        c.enabled = false;
        for (RdrAffinityRecovery.Signal signal : RdrAffinityRecovery.Signal.values()) {
            c.recovery.signal(signal, true);
            c.recovery.signal(signal, false);
        }
        c.clock.to(200000);
        check(c.clock.scheduled == 0 && c.passes.isEmpty(), "off does not even queue work");
        c.enabled = true;
        check(c.recovery.signal(SURFACE, true), "surface can cover missing focus and resume");
        c.clock.to(230000);
        check(c.passes.equals(List.of(1, 2, 3, 4, 5, 6, 7, 8)), "surface-only burst");
    }

    private static void stateRecheckedOnDispatch() {
        Case c = new Case();
        c.recovery.start();
        c.recovery.signal(FOCUS, false);
        c.clock.to(100);
        c.enabled = false;
        c.clock.to(10000);
        check(c.passes.equals(List.of(1)), "disabled pass cannot reconcile");
    }

    private static void serialProductionWorker() throws InterruptedException {
        AtomicInteger inFlight = new AtomicInteger();
        AtomicInteger peak = new AtomicInteger();
        CountDownLatch done = new CountDownLatch(16);
        java.util.function.IntConsumer probe = pass -> {
            peak.accumulateAndGet(inFlight.incrementAndGet(), Math::max);
            try {
                Thread.sleep(40);
            } catch (InterruptedException ex) {
                Thread.currentThread().interrupt();
            } finally {
                inFlight.decrementAndGet();
                done.countDown();
            }
        };
        RdrAffinityRecovery a = new RdrAffinityRecovery(() -> true, probe);
        RdrAffinityRecovery b = new RdrAffinityRecovery(() -> true, probe);
        a.start();
        b.start();
        a.signal(FOCUS, false);
        b.signal(TOP, true);
        check(done.await(45, TimeUnit.SECONDS), "sixteen production-worker passes executed");
        check(peak.get() == 1, "one in-flight attempt across Activity instances");
        a.stop();
        b.stop();
    }

    public static void main(String[] args) throws InterruptedException {
        secondExternalWidening();
        coalescesDuplicateAndReorderedSignals();
        stopAndRecreateRejectsStaleWork();
        offAndMissingEventsDoNoWork();
        stateRecheckedOnDispatch();
        serialProductionWorker();
        System.out.println("6 O.42 lifecycle and scheduling scenarios passed");
    }
}
