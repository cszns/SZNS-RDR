package dev.nxnative.android;

import java.util.ArrayList;
import java.util.HashSet;
import java.util.List;
import java.util.Set;

/**
 * SEASONS RDR [rdr] (O23): RdrPolicy on the JVM: the 57 former candidate defaults split into four groups with nothing lost or duplicated, what each qualification
 * level applies, firmware mismatch fallbacks, independent Thermal Efficiency / inline encoding qualification, Automatic always Android-managed and the user's
 * encoder override. Prints "RdrPolicyJvmTest: all checks passed" or the failures and exits 1. Run by dm/tools/tests/test_phase_o23_policy.py.
 */
public final class RdrPolicyJvmTest {
    private static int fails;
    private static void check(boolean ok, String what) { if (!ok) { fails++; System.out.println("FAIL " + what); } }

    // The 57 lines RdrCandidate applied before O23 (all on one firmware hash), in their old order
    private static final String[] OLD = {
        "DM_WATCH_STALL=30", "DM_RDR_TELEMETRY=0", "DM_RDR_ENC_PROFILE=0", "DM_RDR_ENC_WAIT_STATS=0", "DM_RDR_VBUF_DIAG=0", "DM_RDR_SCHED_DIAG=0", "DM_VK_PUSH_DELTA=1",
        "DM_VK_INSTANCE=1", "DM_VK_CHUNK=600", "DM_VK_CHUNK_PASS=600", "DM_VK_ENC_SPIN=20", "DM_VK_ENC_BATCH=8192", "DM_RDR_ENC_CONSUMER_SPIN=0", "DM_VK_REPLAY_NICE=-8",
        "DM_RDR_ENC_NICE=-8", "DM_VK_GPU_FLOOR=0", "DM_VK_GPU_FLOOR_AUTO=2", "DM_VK_GPU_FLOOR_PERIOD=16.67", "DM_VK_ADPF=0", "DM_RDR_IMAGE_CAP_CACHE=1",
        "DM_RDR_COMBINED_IMEM_QUERY=0", "DM_RDR_VBUF_DEDUP=1", "DM_RDR_SSBO_DEDUP=0", "DM_RDR_TEX_DEDUP=0", "DM_RDR_SAMP_DEDUP=0", "DM_RDR_IMG_DEDUP=0", "DM_RDR_PUSH_DEDUP=0",
        "DM_QOS_MAP=0", "DM_QOS_EDGES=44,59", "DM_YIELD_BACKOFF=250:2000", "DM_SPIN_POLL=2000", "DM_SPIN=1", "DM_RDR_PREWARM_MEM=8", "DM_RDR_LOCK_SPIN=1", "DM_RDR_COND_SIGNAL=1",
        "DM_VK_PACE_PROF=0", "DM_LONGFRAME=0", "DM_LONGFRAME_THREADS=0", "DM_RDR_OQ_BATCH=0", "DM_RDR_ENC_COALESCE=64", "DM_RDR_SIG_DEFER=1", "DM_RDR_BENCH_STATS=0",
        "DM_RDR_WAITQ=0", "DM_RDR_SYNC_FAST=0", "DM_RDR_ADPF_EFF=0", "DM_RDR_SAVE_TRACE=0", "DM_RDR_RESTART_SCREEN=1", "DM_RDR_TOUCH_REDRAW=1", "DM_RDR_G_SPIN=1",
        "DM_RDR_LOCK_SPIN_KIND=1", "DM_RDR_GYRO_LAZY=0", "DM_RDR_CLEAR_LAYERS=0", "DM_RDR_PICK_ONCE=1", "DM_RDR_WAIT_DIRECT=1", "DM_RDR_SYNC_ATTR=0", "DM_RDR_HAZARD_SUB=0",
        "DM_VK_ENC=0"};
    private static final String A16 = "35123a6b70af9a567558707c9df9c58a2e0bf63929e0546898db4705b17265c3";
    private static final String A17 = "82638d9410559f1b36cbef068f86302019f90d14f94e1c8ce613d6f7b12f77b5";
    private static final String OTHER = "0000000000000000000000000000000000000000000000000000000000000001";
    private static final String BOTH = A16 + "," + A17, MODEL = "TB321FU";

    public static void main(String[] a) {
        // 1. separation: every old line in exactly one group, nothing new, the counts reported
        List<String> all = RdrPolicy.all();
        check(all.size() == 57 && OLD.length == 57, "57 settings in the groups and in the old list (" + all.size() + ")");
        check(new HashSet<>(all).size() == 57, "no setting in two groups");
        check(new HashSet<>(all).equals(new HashSet<>(List.of(OLD))), "the groups hold exactly the old 57 lines, values unchanged");
        check(RdrPolicy.PORTABLE.size() == 37 && RdrPolicy.DEVICE.size() == 10 && RdrPolicy.FIRMWARE.size() == 4 && RdrPolicy.ENCODER_THREADED.size() == 5,
              "37 portable, 10 device, 4 firmware, 5 + 1 encoder");
        for (String l : OLD) check(RdrPolicy.groupOf(l) != null, "grouped: " + l);
        check(RdrPolicy.groupOf("DM_VK_ENC=0").equals("encoder") && RdrPolicy.groupOf("DM_VK_INSTANCE=1").equals("firmware") && RdrPolicy.groupOf("DM_VK_CHUNK=600").equals("device")
              && RdrPolicy.groupOf("DM_RDR_WAIT_DIRECT=1").equals("portable"), "sample groups");

        // 2. the qualified device on a qualified firmware: the whole validated configuration, inline encoding, Thermal Efficiency available
        RdrPolicy.Decision q = RdrPolicy.decide(A17, MODEL, MODEL, BOTH, BOTH, BOTH);
        check(q.deviceQualified && q.firmwareQualified && q.thermalQualified && q.inlineQualified, "qualified: every level");
        check(new HashSet<>(q.env).containsAll(List.of(OLD)) && q.env.size() == 58 && q.env.contains(RdrPolicy.LAUNCH_REPORT), "qualified: the 57 lines + the launch report");
        check("inline".equals(q.encoder), "qualified: inline encoding");
        check(RdrPolicy.decide(A16.toUpperCase(), MODEL, MODEL, BOTH, BOTH, BOTH).inlineQualified, "fingerprint hashes compare case-insensitively");

        // 3. firmware update (a fingerprint on no list): portable + hardware + threaded-encoder tuning; no driver settings, no inline, no Thermal Efficiency
        RdrPolicy.Decision f = RdrPolicy.decide(OTHER, MODEL, MODEL, BOTH, BOTH, BOTH);
        check(f.deviceQualified && !f.firmwareQualified && !f.thermalQualified && !f.inlineQualified, "firmware mismatch: device only");
        check(f.env.containsAll(RdrPolicy.PORTABLE) && f.env.containsAll(RdrPolicy.DEVICE) && f.env.containsAll(RdrPolicy.ENCODER_THREADED), "firmware mismatch: portable, device, encoder tuning kept");
        for (String l : RdrPolicy.FIRMWARE) check(!f.env.contains(l), "firmware mismatch: driver setting withheld: " + l);
        check(!f.env.contains("DM_VK_ENC=0") && "threaded".equals(f.encoder) && f.encoderReason.contains("firmware"), "firmware mismatch: threaded encoder, reason given");
        check(RdrPolicy.decide(null, MODEL, MODEL, BOTH, BOTH, BOTH).env.equals(f.env), "unknown fingerprint = firmware mismatch");

        // 4. another device: the portable baseline only
        RdrPolicy.Decision d = RdrPolicy.decide(A17, "OTHER-MODEL", MODEL, BOTH, BOTH, BOTH);
        check(!d.deviceQualified && !d.firmwareQualified && !d.thermalQualified && !d.inlineQualified, "other device: nothing qualified, even on a listed firmware hash");
        List<String> want = new ArrayList<>(RdrPolicy.PORTABLE); want.add(RdrPolicy.LAUNCH_REPORT);
        check(d.env.equals(want), "other device: portable baseline + launch report only");
        check(RdrPolicy.decide(A17, null, MODEL, BOTH, BOTH, BOTH).env.equals(want), "no model: portable only");
        check(RdrPolicy.decide(A17, MODEL, "", BOTH, BOTH, BOTH).env.equals(want), "empty model list (any other app's build): portable only");

        // 5. independent qualification of Thermal Efficiency and inline encoding
        RdrPolicy.Decision t = RdrPolicy.decide(A17, MODEL, MODEL, BOTH, A17, A16);
        check(t.thermalQualified && !t.inlineQualified && "threaded".equals(t.encoder), "Thermal Efficiency qualified alone");
        RdrPolicy.Decision i = RdrPolicy.decide(A16, MODEL, MODEL, BOTH, A17, A16);
        check(!i.thermalQualified && i.inlineQualified && i.env.contains("DM_VK_ENC=0"), "inline encoding qualified alone");
        RdrPolicy.Decision fw = RdrPolicy.decide(A17, MODEL, MODEL, A16, A17, A17);
        check(!fw.firmwareQualified && fw.thermalQualified && fw.inlineQualified, "driver settings qualified separately");
        check(RdrPolicy.list("zz," + A16 + ", ," + A17.substring(1), true).equals(Set.of(A16)), "malformed list entries are ignored");

        // 6. scheduling: Automatic always Android-managed; Thermal Efficiency only when qualified
        check("0".equals(RdrPolicy.resolveScheduling(0, true)) && "0".equals(RdrPolicy.resolveScheduling(0, false)), "Automatic: Android-managed even when Thermal Efficiency is qualified");
        check("0".equals(RdrPolicy.resolveScheduling(1, true)), "Unrestricted: Android-managed");
        check("launch-noprime".equals(RdrPolicy.resolveScheduling(2, true)), "Thermal Efficiency qualified: prime-core exclusion at launch");
        check("0".equals(RdrPolicy.resolveScheduling(2, false)), "Thermal Efficiency not qualified: Android-managed fallback");
        check("0".equals(RdrPolicy.resolveScheduling(7, true)) && "0".equals(RdrPolicy.resolveScheduling(-1, true)), "unknown choice: Android-managed");

        // 7. the report: requested and resolved scheduling, encoder, fallback reasons, user precedence; no fingerprint in it
        String r = RdrPolicy.report(f, 2, List.of());
        check(r.startsWith("[rdr-policy] baseline 23") && r.contains("requested Thermal Efficiency") && r.contains("fallback: Thermal Efficiency not qualified on this firmware")
              && r.contains("encoder threaded (firmware not qualified for inline encoding)") && r.contains("driver settings withheld"), "report: firmware fallback");
        String u = RdrPolicy.report(q, 0, List.of("DM_VK_ENC=0", "DM_VK_ENC=1"));
        check(u.contains("encoder threaded (user override DM_VK_ENC=1)") && u.contains("requested Automatic, resolved Android-managed"), "report: the user's last DM_VK_ENC wins");
        check(RdrPolicy.report(d, 2, null).contains("not qualified on this device"), "report: device fallback");
        for (String s : new String[] {r, u}) check(!s.contains(A16) && !s.contains(A17) && !s.contains(A17.substring(0, 12)), "report carries no fingerprint");
        check("1".equals(RdrPolicy.lastValue(List.of("DM_VK_ENC=0", "X=1", "DM_VK_ENC=1"), "DM_VK_ENC")) && RdrPolicy.lastValue(List.of("DM_VK_ENCX=0"), "DM_VK_ENC") == null,
              "last value wins, exact key");

        System.out.println(fails == 0 ? "RdrPolicyJvmTest: all checks passed" : "RdrPolicyJvmTest: " + fails + " failures");
        System.exit(fails == 0 ? 0 : 1);
    }
}
