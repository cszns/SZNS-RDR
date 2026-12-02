package dev.nxnative.android;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * SEASONS RDR [rdr] (O23): the standalone RDR app's launch policy, split by what each setting depends on, so a firmware update no longer drops everything at once.
 * Plain Java (no Android types): RdrPolicyJvmTest runs it on the JVM (dm/tools/tests/test_phase_o23_policy.py). RdrCandidate feeds it the device's values.
 * <ul>
 * <li>PORTABLE: validated RDR settings that do not depend on the device, its GPU driver or its firmware (diagnostics off, rejected experiments off, the guest
 *     synchronization and restart / touch changes, neutral Vulkan-layer caches). Applied for RDR in the standalone app on every device.</li>
 * <li>DEVICE: hardware tuning measured on the qualified device model (spin and yield timing, submission chunk sizes, thread priority, GPU clock floor, memory
 *     prewarm). Applied when the model is qualified, whatever its firmware.</li>
 * <li>FIRMWARE: settings that depend on the GPU driver or Android services shipped with the firmware (push-descriptor deltas, instanced draws, ADPF, the image
 *     memory query path). Applied only on a qualified firmware of the qualified model.</li>
 * <li>ENCODER_THREADED: the command encoder thread's tuning measured on the qualified model (unused when encoding is inline); ENCODER_INLINE: inline encoding,
 *     applied only on a firmware qualified for it. Otherwise the encoder thread runs (the upstream default).</li>
 * </ul>
 * Thermal Efficiency and inline encoding are qualified independently (their own firmware lists). Automatic scheduling is always Android-managed. The user's own
 * environment lines come after these defaults (GameActivity), so they win; the CPU scheduling switches themselves belong to the Settings choice (RdrCpuScheduling).
 */
final class RdrPolicy {
    static final int BASELINE_VERSION = 23;
    static final String TITLE = "01007820196A6000";

    static final List<String> PORTABLE = List.of(
            "DM_WATCH_STALL=30",
            "DM_RDR_TELEMETRY=0", "DM_RDR_ENC_PROFILE=0", "DM_RDR_ENC_WAIT_STATS=0", "DM_RDR_VBUF_DIAG=0", "DM_RDR_SCHED_DIAG=0",
            "DM_VK_PACE_PROF=0", "DM_LONGFRAME=0", "DM_LONGFRAME_THREADS=0", "DM_RDR_BENCH_STATS=0", "DM_RDR_SAVE_TRACE=0", "DM_RDR_SYNC_ATTR=0",
            "DM_RDR_OQ_BATCH=0", "DM_RDR_WAITQ=0", "DM_RDR_SYNC_FAST=0", "DM_RDR_ADPF_EFF=0", "DM_RDR_CLEAR_LAYERS=0", "DM_RDR_HAZARD_SUB=0", "DM_RDR_GYRO_LAZY=0",
            "DM_RDR_SSBO_DEDUP=0", "DM_RDR_TEX_DEDUP=0", "DM_RDR_SAMP_DEDUP=0", "DM_RDR_IMG_DEDUP=0", "DM_RDR_PUSH_DEDUP=0",
            "DM_RDR_RESTART_SCREEN=1", "DM_RDR_TOUCH_REDRAW=1",
            "DM_RDR_G_SPIN=1", "DM_RDR_LOCK_SPIN_KIND=1", "DM_RDR_PICK_ONCE=1", "DM_RDR_WAIT_DIRECT=1", "DM_RDR_LOCK_SPIN=1", "DM_RDR_COND_SIGNAL=1", "DM_RDR_SIG_DEFER=1",
            "DM_RDR_IMAGE_CAP_CACHE=1", "DM_RDR_VBUF_DEDUP=1",
            "DM_QOS_MAP=0", "DM_QOS_EDGES=44,59");
    static final List<String> DEVICE = List.of(
            "DM_YIELD_BACKOFF=250:2000", "DM_SPIN_POLL=2000", "DM_SPIN=1",
            "DM_VK_CHUNK=600", "DM_VK_CHUNK_PASS=600", "DM_VK_REPLAY_NICE=-8",
            "DM_VK_GPU_FLOOR=0", "DM_VK_GPU_FLOOR_AUTO=2", "DM_VK_GPU_FLOOR_PERIOD=16.67",
            "DM_RDR_PREWARM_MEM=8");
    static final List<String> FIRMWARE = List.of(
            "DM_VK_PUSH_DELTA=1", "DM_VK_INSTANCE=1", "DM_VK_ADPF=0", "DM_RDR_COMBINED_IMEM_QUERY=0");
    static final List<String> ENCODER_THREADED = List.of(
            "DM_VK_ENC_SPIN=20", "DM_VK_ENC_BATCH=8192", "DM_RDR_ENC_CONSUMER_SPIN=0", "DM_RDR_ENC_NICE=-8", "DM_RDR_ENC_COALESCE=64");
    static final String ENCODER_INLINE = "DM_VK_ENC=0";
    static final String LAUNCH_REPORT = "DM_RDR_LAUNCH_REPORT=1";

    private RdrPolicy() {}

    /** The qualified values of a comma-separated build list (SHA-256 fingerprints: 64 lowercase hex digits; models: as Build.MODEL); anything else is ignored */
    static Set<String> list(String csv, boolean sha256) {
        Set<String> out = new LinkedHashSet<>();
        if (csv == null) return out;
        for (String v : csv.split(",")) {
            String t = v.trim();
            if (sha256) t = t.toLowerCase(Locale.ROOT);
            if (t.isEmpty() || sha256 && !t.matches("[0-9a-f]{64}")) continue;
            out.add(t);
        }
        return out;
    }

    static final class Decision {
        final List<String> env = new ArrayList<>();
        boolean deviceQualified, firmwareQualified, thermalQualified, inlineQualified;
        String encoder = "threaded", encoderReason = "";
    }

    /**
     * fingerprintSha256: SHA-256 of Build.FINGERPRINT (null when unknown); model: Build.MODEL; the lists come from the build (BuildConfig). Every group but PORTABLE
     * needs the qualified model; FIRMWARE, Thermal Efficiency and inline encoding also need the firmware to be on their own list.
     */
    static Decision decide(String fingerprintSha256, String model, String models, String firmwareList, String thermalList, String inlineList) {
        Decision d = new Decision();
        String fp = fingerprintSha256 == null ? "" : fingerprintSha256.toLowerCase(Locale.ROOT);
        d.deviceQualified = model != null && list(models, false).contains(model);
        d.firmwareQualified = d.deviceQualified && list(firmwareList, true).contains(fp);
        d.thermalQualified = d.deviceQualified && list(thermalList, true).contains(fp);
        d.inlineQualified = d.deviceQualified && list(inlineList, true).contains(fp);
        d.env.addAll(PORTABLE);
        if (d.deviceQualified) { d.env.addAll(DEVICE); d.env.addAll(ENCODER_THREADED); }
        if (d.firmwareQualified) d.env.addAll(FIRMWARE);
        if (d.inlineQualified) { d.env.add(ENCODER_INLINE); d.encoder = "inline"; d.encoderReason = "qualified firmware"; }
        else d.encoderReason = !d.deviceQualified ? "device not qualified for inline encoding" : "firmware not qualified for inline encoding";
        d.env.add(LAUNCH_REPORT);
        return d;
    }

    /** Settings › CPU scheduling (0 Automatic, 1 Unrestricted, 2 Thermal Efficiency) to DM_RDR_CPUSET: prime-core exclusion only for a qualified Thermal Efficiency */
    static String resolveScheduling(int choice, boolean thermalQualified) {
        return choice == 2 && thermalQualified ? "launch-noprime" : "0";
    }

    /** The last value of key in lines (the host's rule: the last line wins), or null */
    static String lastValue(List<String> lines, String key) {
        String v = null;
        if (lines != null) for (String l : lines) if (l != null && l.startsWith(key + "=")) v = l.substring(key.length() + 1).trim();
        return v;
    }

    private static final String[] CHOICE = {"Automatic", "Unrestricted", "Thermal Efficiency"};

    /** The once-per-launch line: baseline, qualification, requested and resolved scheduling, the encoder policy and any fallback (no fingerprint or other identifier) */
    static String report(Decision d, int choice, List<String> user) {
        int c = choice >= 0 && choice < CHOICE.length ? choice : 0;
        String resolved = resolveScheduling(c, d.thermalQualified);
        String sched = "launch-noprime".equals(resolved) ? "prime-core exclusion at launch"
                : c == 2 ? "Android-managed (fallback: Thermal Efficiency not qualified on this " + (d.deviceQualified ? "firmware" : "device") + ")"
                : "Android-managed";
        String userEnc = lastValue(user, "DM_VK_ENC");
        String enc = userEnc != null ? ("0".equals(userEnc) ? "inline" : "threaded") + " (user override DM_VK_ENC=" + userEnc + ")"
                : d.encoder + " (" + d.encoderReason + ")";
        return "[rdr-policy] baseline " + BASELINE_VERSION + ": portable " + PORTABLE.size() + " settings"
                + "; device " + (d.deviceQualified ? "qualified: hardware tuning " + DEVICE.size() + " + encoder tuning " + ENCODER_THREADED.size() : "not qualified: hardware tuning withheld")
                + "; firmware " + (d.firmwareQualified ? "qualified: driver settings " + FIRMWARE.size() : "not qualified: driver settings withheld")
                + "; Thermal Efficiency " + (d.thermalQualified ? "qualified" : "unavailable")
                + "; scheduling requested " + CHOICE[c] + ", resolved " + sched
                + "; encoder " + enc;
    }

    /** For tests and the report: which group a setting line belongs to */
    static String groupOf(String line) {
        if (PORTABLE.contains(line)) return "portable";
        if (DEVICE.contains(line)) return "device";
        if (FIRMWARE.contains(line)) return "firmware";
        if (ENCODER_THREADED.contains(line) || ENCODER_INLINE.equals(line)) return "encoder";
        return null;
    }

    static List<String> all() {
        List<String> a = new ArrayList<>(PORTABLE); a.addAll(DEVICE); a.addAll(FIRMWARE); a.addAll(ENCODER_THREADED); a.add(ENCODER_INLINE);
        return Arrays.asList(a.toArray(new String[0]));
    }
}
