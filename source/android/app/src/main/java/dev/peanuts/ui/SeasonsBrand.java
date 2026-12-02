package dev.peanuts.ui;

import android.content.Context;
import android.graphics.Typeface;
import android.widget.TextView;
import dev.nxnative.android.R;

/** Shared Obsidian Premium wordmark. */
public final class SeasonsBrand {
    private SeasonsBrand() {}

    public static boolean isRdr(Context c) {
        return dev.nxnative.android.BuildConfig.NX_SZNS_RDR;   // SEASONS RDR (Phase O correction): the build's identity (build.gradle, from -PnxAppId), no package literal
    }

    public static TextView wordmark(Context c) {
        TextView t = PUi.text(c, isRdr(c) ? "SZNS" : "SEASONS", 12, R.color.bn_accent, 600);
        t.setLetterSpacing(0.28f);
        t.setTypeface(Typeface.create(Typeface.SANS_SERIF, 600, false));
        t.setShadowLayer(PUi.dp(c, 3), 0, 0, 0x5575E1DF);
        return t;
    }
}
