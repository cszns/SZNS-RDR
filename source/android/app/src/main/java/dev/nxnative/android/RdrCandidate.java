package dev.nxnative.android;

import android.content.Context;
import android.os.Build;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.List;

/**
 * SEASONS RDR [rdr] (O23): the device side of the launch policy (RdrPolicy): the SHA-256 of Build.FINGERPRINT, Build.MODEL and the build's qualification lists
 * (BuildConfig, from -PnxRdrQualifiedModels and the fingerprint lists). Before O23 all 57 defaults hung on one firmware hash and a firmware update dropped them
 * all; now each group follows what it depends on (RdrPolicy) and a firmware update falls back conservatively.
 */
final class RdrCandidate {
    private static final String HEX = "0123456789abcdef";
    private static RdrPolicy.Decision decision;

    private RdrCandidate() {}

    static String sha256(String text) {
        if (text == null || text.isEmpty()) return null;
        try {
            byte[] digest = MessageDigest.getInstance("SHA-256").digest(text.getBytes(StandardCharsets.UTF_8));
            StringBuilder hash = new StringBuilder(64);
            for (byte b : digest) hash.append(HEX.charAt((b & 255) >>> 4)).append(HEX.charAt(b & 15));
            return hash.toString();
        } catch (NoSuchAlgorithmException e) {
            return null;
        }
    }

    /** This device's decision, made once per process from values that do not change while it runs */
    static synchronized RdrPolicy.Decision decision() {
        if (decision == null) decision = RdrPolicy.decide(sha256(Build.FINGERPRINT), Build.MODEL, BuildConfig.NX_RDR_QUALIFIED_MODELS,
                BuildConfig.NX_RDR_FIRMWARE_FINGERPRINTS, BuildConfig.NX_RDR_THERMAL_FINGERPRINTS, BuildConfig.NX_RDR_INLINE_FINGERPRINTS);
        return decision;
    }

    static boolean thermalQualified() { return decision().thermalQualified; }

    /** RDR in the standalone app only: every other title and every other app is left as it was */
    static void addDefaults(Context context, String titleId, List<String> env) {
        if (RdrPolicy.TITLE.equals(titleId) && RdrCpuScheduling.standalone(context)) env.addAll(decision().env);
    }

    /** The once-per-launch [rdr-policy] line (GameActivity notes it in the game's log), null outside RDR in the standalone app */
    static String report(Context context, String titleId, List<String> user) {
        if (!RdrPolicy.TITLE.equals(titleId) || !RdrCpuScheduling.standalone(context)) return null;
        return RdrPolicy.report(decision(), RdrCpuScheduling.choice(context), user);
    }
}
