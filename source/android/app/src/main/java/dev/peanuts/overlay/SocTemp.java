package dev.peanuts.overlay;

import android.os.SystemClock;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.style.ForegroundColorSpan;

import java.io.File;
import java.util.List;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * PEANUTS: the overlay's SoC temperature line ("soc" in Overlay.ITEMS): the hottest CPU / GPU thermal zone (SocZones), read every 2 s on a thread of its own while the
 * item is on (Overlay.tick asks twice a second); the UI thread only formats the last reading. The same source as nx2android's SOC row.
 */
public final class SocTemp {
    private SocTemp() {}

    /** No reading (SocZones.NONE), for callers outside this package */
    public static final int NONE = SocZones.NONE;
    static final int HOT = 80;                    // °C: the line turns red
    private static final int RED = 0xFFF44336;    // Overlay's red dot
    private static final long POLL_MS = 2000, REDISCOVER_MS = 30000;
    private static ExecutorService thread;
    private static List<File> zones;              // worker only
    private static long discoveredAt;            // worker only
    private static final class Sample {
        final int value;
        final long startedAt;
        Sample(int value, long startedAt) { this.value = value; this.startedAt = startedAt; }
        int fresh(long now) { return SocZones.freshCelsius(value, startedAt, now); }
    }
    private static volatile Sample last;
    private static long askedAt = -POLL_MS;      // protected by SocTemp.class
    private static volatile boolean busy;

    /** Shows the freshest app-readable SoC maximum, or an unknown reading. */
    public static void append(SpannableStringBuilder s) {
        ask();
        Sample reading = last;
        if (reading == null) return;
        int c = reading.fresh(SystemClock.elapsedRealtime());
        if (s.length() > 0) s.append('\n');
        if (c == SocZones.NONE) { s.append("SoC ?"); return; }
        int start = s.length();
        s.append("SoC ").append(String.valueOf(c)).append("°C");
        if (c >= HOT) s.setSpan(new ForegroundColorSpan(RED), start, s.length(), Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
    }

    /** The last reading in °C (SocZones.NONE when there is none yet or no zone reads); asks for the next one */
    public static int celsius() {
        ask();
        Sample reading = last;
        return reading == null ? SocZones.NONE : reading.fresh(SystemClock.elapsedRealtime());
    }

    private static synchronized void ask() {
        long now = SystemClock.elapsedRealtime();
        if (busy || now - askedAt < POLL_MS) return;
        askedAt = now;
        busy = true;
        if (thread == null) thread = Executors.newSingleThreadExecutor(r -> { Thread t = new Thread(r, "overlay-soc"); t.setDaemon(true); return t; });
        thread.execute(() -> {
            try {
                long start = SystemClock.elapsedRealtime();
                int value = zones == null ? SocZones.NONE : SocZones.hottest(zones);
                if (zones == null || (value == SocZones.NONE && start - discoveredAt >= REDISCOVER_MS)) {
                    zones = SocZones.discover(new File("/sys/class/thermal"));
                    discoveredAt = start;
                    value = SocZones.hottest(zones);
                }
                last = new Sample(value, start);
            } finally { busy = false; }
        });
    }
}
