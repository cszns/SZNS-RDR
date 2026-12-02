package dev.peanuts.ui;

import android.app.Activity;
import android.content.Intent;
import android.net.Uri;
import android.widget.LinearLayout;
import android.widget.TextView;

import dev.nxnative.android.R;

final class SeasonsHistory {
    private SeasonsHistory() {}

    private static final String[][] RELEASES = {
        {
            "V5.1", "Controller Refinement and Obsidian Integration",
            "Sideways profiles inherit the working Automatic input mapping.",
            "Removed redundant face-button and analog-stick rotation.",
            "Dedicated shoulder-button overrides for sideways Joy-Cons.",
            "Preserved automatic DSU motion integration.",
            "Standard gamepad compatibility for sideways controllers.",
            "Refined Joy-Con HUD silhouettes and automatic device recognition.",
            "Unified graphite and turquoise in-game settings theme.",
            "Isolated bypass-charging detection from the game process.",
            "Preserved build queue and installer safety checks.",
            "Controller and process corrections subject to device validation."
        },
        {
            "V5.0", "Motion and Controller Integration",
            "Automatic JoyCon2Android DSU motion-stream detection and routing.",
            "Dedicated left and right sideways Joy-Con controller profiles.",
            "Paired Joy-Con and standard gamepad profiles.",
            "Independent local multiplayer controller and motion routing.",
            "Native Joy-Con controller identities and dedicated SL/SR button mapping.",
            "Improved button-release handling and controller reassignment.",
            "Hardware-inspired Obsidian controller status icons.",
            "Live player count and colour-coded DSU motion status.",
            "Optional controller indicator in performance HUD settings.",
            "Silver indicates standard input, turquoise indicates active DSU motion and amber indicates unavailable or interrupted DSU motion.",
            "Regression testing: 219 HID checks with no new failures compared with V4.3.",
            "Experimental controller integration: gameplay compatibility and physical orientation remain subject to testing.",
            "Planned for V5.1: game-process cleanup and build-queue recovery."
        },
        {
            "V4.3", "Obsidian Identity",
            "Custom graphite and turquoise Obsidian Peanut launcher icon.",
            "Matching internal application logos.",
            "Adaptive, themed and monochrome notification icons.",
            "Dedicated Version History page.",
            "Permanent acknowledgements of the original creators."
        },
        {
            "V4.2", "Precision and Balance",
            "Performance HUD contracts when frame generation or battery percentage is absent.",
            "Reduced outer padding and refined metric spacing.",
            "Improved temperature icon alignment."
        },
        {
            "V4.1", "Bypass Reconnection",
            "Retains the last known bypass preference across power disconnection.",
            "Restores the bypass indicator when compatible charging conditions return."
        },
        {
            "V4.0", "Refined Performance HUD",
            "Stable metric compartments and stationary dividers.",
            "Larger battery indicator with proportional fill.",
            "Dedicated charging lightning and bypass infinity symbols.",
            "Improved spacing and alignment."
        },
        {
            "V3.0", "The Signature HUD",
            "Dedicated Seasons performance overlay preset.",
            "Custom Canvas-based performance pill.",
            "Game and generated frame-rate statistics.",
            "18-bar frame-time history.",
            "SoC temperature, battery and system RAM monitoring.",
            "Refined touchscreen controller lettering."
        },
        {
            "V2.0", "Obsidian Controls",
            "Obsidian Halo touchscreen buttons.",
            "Reactive Turquoise Core analog sticks.",
            "Sculpted directional pad with individual directional highlights.",
            "Graphite animated peanut wallpaper.",
            "Obsidian styling for performance overlays and panels.",
            "Optional Lenovo bypass charging detection."
        },
        {
            "V1.0", "Obsidian Premium",
            "Custom light and dark colour palettes.",
            "Signature turquoise accents and graphite surfaces.",
            "Seasons wordmark and refined typography.",
            "Updated cards, badges and interface styling."
        },
        {
            "Baseline", "Independent Seasons Build",
            "Based on Peanuts Native 0.1.8 source.",
            "Independent Seasons application identity.",
            "Separate application storage and save-backup directory.",
            "Dedicated signing key for future updates.",
            "Full 76-title release catalogue included.",
            "Coexists with the original Peanuts Native application."
        }
    };

    private static LinearLayout card(Activity a, LinearLayout parent) {
        LinearLayout card = PUi.card(a);
        card.setOrientation(LinearLayout.VERTICAL);
        int p = PUi.dp(a, 16);
        card.setPadding(p, p, p, p);
        card.setBackground(PUi.round(
            PUi.col(a, R.color.bn_card),
            PUi.dp(a, 18),
            PUi.col(a, R.color.bn_card_stroke),
            PUi.dp(a, 1)
        ));
        PUi.add(parent, card, 12);
        return card;
    }

    private static void paragraph(Activity a, LinearLayout parent, String text) {
        TextView t = PUi.text(a, text, 14, R.color.bn_text_2, 400);
        t.setLineSpacing(PUi.dp(a, 2), 1.1f);
        PUi.add(parent, t, 8);
    }

    /**
     * SEASONS RDR (Phase O correction): the standalone RDR app's history, in place of the Seasons / Obsidian release notes (RELEASES stays the Seasons app's).
     * Each milestone is one the repository records (docs/RELEASES.md, docs/INTEGRATION.md) or a measured result (the Phase L2 extended run on the tested
     * tablet); nothing here claims an unmeasured gain.
     */
    private static final String[][] RDR_MILESTONES = {
        {"Initial execution", "Red Dead Redemption runs natively on Android through Peanuts Native, from a game profile made for its exact build."},
        {"Shader preparation", "3,586 shader keys from the game's RPF6 archives and early shader capture, so its shader library is built when the game is prepared."},
        {"Instruction translation", "The game's code goes through Peanuts Native's instruction rewriting and its shaders through translation to Vulkan, both checked against the game's build."},
        {"Black-screen fixes", "A game-requested restart now completes, behind a black transition screen with matching black windows instead of a flash of the library."},
        {"Synchronization", "Shorter lock waits, a single search for the thread to wake and direct waits for the game's threads cut the cost of guest synchronization."},
        {"Vulkan efficiency", "Fewer command-encoder wake-ups, deferred signals, de-duplicated vertex buffers and cached image capabilities make each frame cheaper to record."},
        {"Native 60 FPS", "Measured on the tested Lenovo tablet: 59.97 fps on average, with 99.9 % of frames on the display's 120 Hz cadence, at the game's own render settings."},
        {"Compiler optimization", "The busiest code is compiled with selective -O3, ThinLTO and profile-guided optimization from real gameplay."},
        {"CPU scheduling", "Automatic, Unrestricted or Thermal Efficiency; Thermal Efficiency keeps the game off the fastest core on the tested firmware and applies at the next launch."},
        {"Thermal efficiency", "Sustained sessions are tested with automatic temperature safety stops, and on-screen control redraws are coalesced; further thermal gains are still being measured."},
    };

    /** SEASONS RDR (Phase O correction): the interface work the RDR app carries, each item present in this build's code */
    private static final String[] RDR_INTERFACE = {
        "Customisable on-screen gamepad: drag and resize each control, set its opacity, SZNS controller skin.",
        "Performance pill: frame rate, frame-time graph, temperature, battery and memory on one line.",
        "Overlay settings: preset, style, position, size, bottom-stats behaviour and controller indicator.",
        "Bypass charging: optional Lenovo bypass-charging detection with its own battery indicator.",
        "Colour schemes: light and dark palettes with turquoise accents on graphite surfaces.",
        "Visual refinements: sculpted directional pad with per-direction highlights, reactive analog sticks, animated peanut wallpaper and matching black game windows.",
    };

    static void acknowledgements(Activity a, LinearLayout parent) {
        LinearLayout card = card(a, parent);
        card.addView(PUi.text(a, "Acknowledgements", 18, R.color.bn_accent, 700));

        boolean rdr = SeasonsBrand.isRdr(a);
        paragraph(a, card, rdr   // SEASONS RDR (Phase O correction): the RDR app's own introduction; every credit below is unchanged
            ? "SZNS RDR is an unofficial, independently developed experimental version of Peanuts Native for Red Dead Redemption."
            : "Seasons Peanuts Native is an unofficial, independently customised version of Peanuts Native.");

        paragraph(a, card,
            "All credit for the original project and its underlying technology belongs to the original creators and upstream contributors.");

        paragraph(a, card,
            "Peanuts Native - igawa6\nBanana Native - moceure\nnxnative - seedds");

        paragraph(a, card,
            "With thanks to the Eden Duo team, Eden, lsfg-vk and all upstream contributors.");

        paragraph(a, card, rdr
            ? "SZNS RDR develops and maintains the standalone Red Dead Redemption changes."
            : "Seasons simply introduces visual customisations, interface refinements and quality-of-life improvements to an already fantastic project.");

        paragraph(a, card,
            "Created with appreciation and respect for the original developers.");

        PUi.add(card, PUi.button(a, "Original Peanuts Native project",
            PUi.Kind.TONAL, v -> {
                try {
                    a.startActivity(new Intent(Intent.ACTION_VIEW,
                        Uri.parse("https://github.com/igawa6/peanuts-native")));
                } catch (android.content.ActivityNotFoundException e) {
                    android.widget.Toast.makeText(a,
                        "No browser available.", android.widget.Toast.LENGTH_SHORT).show();
                }
            }), 14);
    }

    static void fill(Activity a, LinearLayout parent) {
        PUi.add(parent, SeasonsBrand.wordmark(a), 12);   // the small mark: SZNS in the RDR app, SEASONS in the Seasons app

        boolean rdr = SeasonsBrand.isRdr(a);
        // SEASONS RDR (Phase O correction): the Seasons layout (small mark over a large title) with RDR Experimental as the title
        PUi.add(parent, PUi.text(a,
            rdr ? "RDR Experimental" : "Obsidian Premium", 24, R.color.bn_text, 700), 4);

        paragraph(a, parent, rdr
            ? "The development history of the standalone Red Dead Redemption build."
            : "The development history of Seasons-specific customisations.");

        acknowledgements(a, parent);

        if (rdr) {
            PUi.add(parent, PUi.section(a, "RDR development milestones"), 20);
            for (String[] m : RDR_MILESTONES) {
                LinearLayout card = card(a, parent);
                TextView head = PUi.text(a, m[0], 18, R.color.bn_accent, 700);
                head.setAccessibilityHeading(true);
                card.addView(head);
                paragraph(a, card, m[1]);
            }
            PUi.add(parent, PUi.section(a, "Interface development"), 20);
            LinearLayout ui = card(a, parent);
            for (String item : RDR_INTERFACE) paragraph(a, ui, "\u2022  " + item);
            return;   // the Seasons / Obsidian release notes below belong to the Seasons app, not to SZNS RDR
        }
        PUi.add(parent, PUi.section(a, "Release notes"), 20);
        for (String[] release : RELEASES) {
            LinearLayout card = card(a, parent);

            TextView version = PUi.text(a, release[0], 22, R.color.bn_accent, 700);
            version.setAccessibilityHeading(true);
            card.addView(version);

            PUi.add(card, PUi.text(a, release[1], 16, R.color.bn_text, 600), 4);

            for (int i = 2; i < release.length; i++) {
                paragraph(a, card, "\u2022  " + release[i]);
            }
        }
    }
}
