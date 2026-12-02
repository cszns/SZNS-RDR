package dev.nxnative.android;

import android.content.Context;
import java.util.List;

/** Launch-time CPU scheduling for the standalone RDR package. */
final class RdrCpuScheduling {
    static final String[] LABELS = {"Automatic (Recommended)", "Unrestricted", "Thermal Efficiency"};
    private static final String KEY = "szns_rdr_cpu_scheduling";
    private static final String[] VALUES = {"automatic", "unrestricted", "thermal"};
    // SEASONS RDR (O23): Automatic stays Android-managed; Thermal Efficiency is an explicit opt-in on a qualified firmware of the qualified model (RdrPolicy).

    private RdrCpuScheduling() {}

    static boolean standalone(Context context) {
        return BuildConfig.NX_SZNS_RDR;   // SEASONS RDR (Phase O correction): the build's identity (build.gradle, from -PnxAppId), no package literal
    }

    static int choice(Context context) {
        try {
            String value = Prefs.open(context, "szns_rdr_performance").getString(KEY, VALUES[0]);
            for (int i = 0; i < VALUES.length; i++) {
                if (VALUES[i].equals(value)) return i;
            }
        } catch (ClassCastException ignored) {
            // An invalid or older stored value uses the safe default.
        }
        return 0;
    }

    static boolean save(Context context, int choice) {
        return choice >= 0 && choice < VALUES.length
                && Prefs.open(context, "szns_rdr_performance").edit().putString(KEY, VALUES[choice]).commit();
    }

    /** SEASONS RDR (O23): Automatic is always Android-managed; Thermal Efficiency needs its own qualification (RdrPolicy.resolveScheduling) */
    static String resolve(int choice, boolean thermalApproved) {
        return RdrPolicy.resolveScheduling(choice, thermalApproved);
    }

    private static boolean thermalApproved() {
        return RdrCandidate.thermalQualified();   // SEASONS RDR (O23): its own firmware list, independent of inline encoding
    }

    static String summary(Context context) {
        int selected = choice(context);
        if (selected == 2 && !thermalApproved()) return LABELS[selected] + " · unavailable on this device";
        return LABELS[selected];
    }

    /**
     * SEASONS RDR (Phase O correction): the choices' second lines. AlertDialog shows either a message or a list, never both (AlertController puts the
     * message in the content area and leaves the list out), so the earlier setMessage() hid all three choices. The "next launch" note is in the title and
     * each choice carries its explanation as a second line, as ResPresets.itemText does for Resolution.
     */
    static CharSequence[] items(boolean thermalApproved) {
        return new CharSequence[] {
                LABELS[0] + "\nAndroid places the game's threads (for now as Unrestricted)",
                LABELS[1] + "\nEvery core Android allows, the fastest included",
                LABELS[2] + (thermalApproved ? "\nRequests exclusion of the fastest core: cooler, may cost speed"
                                             : "\nNot available on this device: the game runs unrestricted"),
        };
    }

    /** The game's own row (MainActivity's Settings › Speed and RDR's game page › Speed): one preference, read and written only here */
    static boolean forTitle(Context context, String titleId) {
        return standalone(context) && "01007820196A6000".equals(titleId);
    }

    /** One CPU scheduling row; every copy reads the stored choice when it is made and updates its own value when a choice is saved */
    static Ui.Setting setting(MainActivity activity) {
        Ui.Setting scheduling = new Ui.Setting(activity, "⚙️", "CPU scheduling", null).chevron(activity);
        scheduling.value(summary(activity));
        scheduling.view.setOnClickListener(v -> new PadFocus.Builder(activity)
                .setTitle("CPU scheduling · applies at the next launch")
                .setSingleChoiceItems(items(thermalApproved()), choice(activity), (d, w) -> {
                    if (save(activity, w)) scheduling.value(summary(activity));
                    else android.widget.Toast.makeText(activity, "Could not save CPU scheduling", android.widget.Toast.LENGTH_SHORT).show();
                    d.dismiss();
                })
                .setNegativeButton("Cancel", null).show());
        return scheduling;
    }

    static void configure(Context context, String titleId, List<String> env) {
        if (!standalone(context) || !"01007820196A6000".equals(titleId)) return;
        // The standalone UI owns affinity. Clear imported overrides without writing env.txt.
        env.removeIf(entry -> entry.startsWith("DM_RDR_AFFINITY=") || entry.startsWith("DM_RDR_CPUSET="));
        env.add("DM_RDR_AFFINITY=");
        env.add("DM_RDR_CPUSET=" + resolve(choice(context), thermalApproved()));
        // Keep the rejected gyro experiment disabled for the standalone candidate.
        env.removeIf(entry -> entry.startsWith("DM_RDR_GYRO_LAZY="));
        env.add("DM_RDR_GYRO_LAZY=0");
    }
}
