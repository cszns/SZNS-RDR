package dev.nxnative.android;

import android.util.Log;
import android.view.InputDevice;
import java.net.DatagramSocket;
import java.net.DatagramPacket;
import java.net.InetAddress;
import java.net.SocketTimeoutException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.util.zip.CRC32;
import java.security.SecureRandom;

/** Seasons: localhost DSU motion transport for JoyCon2Android. */
final class SeasonsDsu {
    private static final String TAG = "SeasonsDSU";
    private static final long STALE_NS = 300_000_000L;
    private static final long REGISTER_NS = 3_000_000_000L;
    private static final float RAD = (float)(Math.PI / 180.0);

    private volatile boolean running;
    private final java.util.concurrent.atomic.AtomicLongArray lastRouted =
        new java.util.concurrent.atomic.AtomicLongArray(4);
    private volatile DatagramSocket socket;
    private static final java.util.concurrent.ExecutorService EXECUTOR =
        java.util.concurrent.Executors.newSingleThreadExecutor(task -> {
            Thread t = new Thread(task, "Seasons DSU");
            t.setDaemon(true);
            return t;
        });
    private volatile long generation;
    private final Object socketLock = new Object();
    private int[] devices = {-1, -1, -1, -1};

    private static final class Slot {
        long lastSample, remoteBase, localBase, previousRemote;
        int previousCounter;
        boolean haveCounter;
    }

    static int slot(InputDevice d) {
        if (!matches(d)) return -1;
        String name = d.getName();
        String prefix = "Joy-Con Virtual Gamepad ";
        try {
            int index = Integer.parseInt(name.substring(prefix.length())) - 1;
            return index >= 0 && index < 4 ? index : -1;
        } catch (NumberFormatException e) {
            return -1;
        }
    }

    static boolean matches(InputDevice d) {
        return d != null
            && d.getVendorId() == 0x1234
            && d.getProductId() == 0x5678
            && d.getName().startsWith("Joy-Con Virtual Gamepad ");
    }

    boolean active(int slot) {
        if (slot < 0 || slot >= 4) return false;
        long t = lastRouted.get(slot);
        return running && t != 0 && System.nanoTime() - t < STALE_NS;
    }

    boolean active() {
        for (int i = 0; i < 4; i++)
            if (active(i)) return true;
        return false;
    }

    synchronized void start(int[] ids) {
        if (running && java.util.Arrays.equals(devices, ids)) return;
        stop();
        boolean any = false;
        for (int id : ids) if (id >= 0) any = true;
        if (!any) return;
        devices = ids.clone();
        final int[] routes = devices.clone();
        running = true;
        final long session = generation;
        EXECUTOR.execute(() -> {
            while (current(session)) {
                receive(routes, session);
                if (!current(session)) break;
                try {
                    Thread.sleep(1000);
                } catch (InterruptedException e) {
                    Thread.currentThread().interrupt();
                    break;
                }
            }
        });
    }

    private boolean current(long session) {
        return running && generation == session;
    }

    synchronized void stop() {
        if (!running) return;
        synchronized (socketLock) {
            running = false;
            generation++;
            DatagramSocket s = socket;
            if (s != null) s.close();
            for (int i = 0; i < 4; i++) {
                lastRouted.set(i, 0);
                if (devices[i] >= 0) Native.dsuClear(devices[i]);
            }
        }
        devices = new int[]{-1, -1, -1, -1};
    }

    private static byte[] registration(int client) {
        byte[] data = new byte[28];
        ByteBuffer b = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        b.put(new byte[]{'D','S','U','C'});
        b.putShort((short)1001);
        b.putShort((short)12);
        b.putInt(0);
        b.putInt(client);
        b.putInt(0x100002);
        b.put((byte)0); // register all controller slots
        b.put((byte)0);
        CRC32 crc = new CRC32();
        crc.update(data);
        b.putInt(8, (int)crc.getValue());
        return data;
    }

    private void receive(int[] routes, long session) {
        long lastRegister = 0;
        Slot[] states = {new Slot(), new Slot(), new Slot(), new Slot()};
        byte[] request = registration(new SecureRandom().nextInt());
        byte[] data = new byte[256];
        ByteBuffer b = ByteBuffer.wrap(data).order(ByteOrder.LITTLE_ENDIAN);
        DatagramPacket packet = new DatagramPacket(data, data.length);
        CRC32 crc = new CRC32();

        try (DatagramSocket s = new DatagramSocket()) {
            synchronized (socketLock) {
                if (!current(session)) return;
                socket = s;
            }
            s.connect(InetAddress.getByName("127.0.0.1"), 26760);
            s.setSoTimeout(100);
            DatagramPacket register = new DatagramPacket(
                request, request.length, InetAddress.getByName("127.0.0.1"), 26760);

            Log.i(TAG, "Receiver started: " + java.util.Arrays.toString(routes));

            while (current(session)) {
                long now = System.nanoTime();
                if (lastRegister == 0 || now - lastRegister >= REGISTER_NS) {
                    s.send(register);
                    lastRegister = now;
                }

                try {
                    packet.setLength(data.length);
                    s.receive(packet);
                } catch (SocketTimeoutException e) {
                    continue;
                }

                if (!current(session)) break;
                now = System.nanoTime();
                if (packet.getLength() != 100) continue;
                if (data[0] != 'D' || data[1] != 'S'
                    || data[2] != 'U' || data[3] != 'S') continue;
                if (b.getShort(4) != 1001 || b.getShort(6) != 84
                    || b.getInt(16) != 0x100002) continue;

                int expected = b.getInt(8);
                b.putInt(8, 0);
                crc.reset();
                crc.update(data, 0, 100);
                if ((int)crc.getValue() != expected) continue;

                int slot = data[20] & 0xff;
                if (slot >= 4 || routes[slot] < 0) continue;
                int id = routes[slot];
                Slot state = states[slot];

                if (data[21] != 2 || data[31] == 0) {
                    synchronized (socketLock) {
                        if (!current(session)) break;
                        lastRouted.set(slot, 0);
                        Native.dsuClear(id);
                    }
                    states[slot] = new Slot();
                    continue;
                }

                int counter = b.getInt(32);
                long remote = b.getLong(68);
                if (remote <= 0) continue;

                float ax = b.getFloat(76);
                float ay = b.getFloat(80);
                float az = b.getFloat(84);
                float pitch = b.getFloat(88);
                float yaw = b.getFloat(92);
                float roll = b.getFloat(96);

                if (!Float.isFinite(ax) || !Float.isFinite(ay)
                    || !Float.isFinite(az) || !Float.isFinite(pitch)
                    || !Float.isFinite(yaw) || !Float.isFinite(roll)) continue;

                if (Math.abs(ax) > 32 || Math.abs(ay) > 32 || Math.abs(az) > 32
                    || Math.abs(pitch) > 4000 || Math.abs(yaw) > 4000
                    || Math.abs(roll) > 4000) continue;

                if (state.lastSample == 0 || now - state.lastSample > STALE_NS) {
                    state.remoteBase = remote;
                    state.localBase = now;
                    state.haveCounter = false;
                    state.previousRemote = 0;
                    synchronized (socketLock) {
                        if (!current(session)) break;
                        Native.dsuClear(id);
                    }
                }

                if (state.haveCounter && counter - state.previousCounter <= 0) continue;
                if (state.previousRemote != 0 && remote <= state.previousRemote) continue;

                long delta = remote - state.remoteBase;
                if (delta < 0 || delta > Long.MAX_VALUE / 1000L) continue;
                long sample = state.localBase + delta * 1000L;

                if (sample > now) {
                    state.localBase -= sample - now;
                    sample = now;
                }
                if (now - sample > STALE_NS) {
                    state.remoteBase = remote;
                    state.localBase = now;
                    sample = now;
                    synchronized (socketLock) {
                        if (!current(session)) break;
                        Native.dsuClear(id);
                    }
                }

                state.previousCounter = counter;
                state.previousRemote = remote;
                state.haveCounter = true;
                state.lastSample = now;

                synchronized (socketLock) {
                    if (!current(session)) break;
                    int routed = Native.dsuMotion(id,
                        ax, -az, ay,
                        pitch * RAD, roll * RAD, -yaw * RAD,
                        sample);
                    if (routed == 1) {
                        if (!active(slot))
                            Log.i(TAG, "Motion routed: slot " + slot + " device " + id);
                        lastRouted.set(slot, now);
                    } else {
                        lastRouted.set(slot, 0);
                    }
                }
            }
        } catch (Exception e) {
            if (current(session)) Log.w(TAG, "Receiver retry pending", e);
        } finally {
            synchronized (socketLock) {
                socket = null;
                if (current(session)) {
                    for (int i = 0; i < 4; i++) {
                        lastRouted.set(i, 0);
                        if (routes[i] >= 0) Native.dsuClear(routes[i]);
                    }
                }
            }
        }
    }
}
