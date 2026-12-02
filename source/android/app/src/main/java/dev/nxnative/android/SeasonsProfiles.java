package dev.nxnative.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.view.InputDevice;

/** Seasons controller profiles, saved by virtual gamepad slot. */
final class SeasonsProfiles {
    static final int STANDARD = 0;
    static final int LEFT_SIDEWAYS = 1;
    static final int RIGHT_SIDEWAYS = 2;
    static final int PAIRED = 3;

    static final String[] NAMES = {
        "Automatic / Standard",
        "Left Joy-Con - Sideways",
        "Right Joy-Con - Sideways",
        "Paired Joy-Cons"
    };

    private static SharedPreferences prefs(Context c) {
        return c.getSharedPreferences(
            "seasons_controller_profiles", Context.MODE_PRIVATE);
    }

    static int get(Context c, int slot) {
        if (slot < 0 || slot >= 4) return STANDARD;
        int value = prefs(c).getInt("profile_" + slot, STANDARD);
        return value >= STANDARD && value <= PAIRED
            ? value : STANDARD;
    }

    static void set(Context c, int slot, int profile) {
        if (slot < 0 || slot >= 4 ||
            profile < STANDARD || profile > PAIRED) return;

        prefs(c).edit().putInt("profile_" + slot, profile).apply();

        for (int id : InputDevice.getDeviceIds()) {
            InputDevice d = InputDevice.getDevice(id);
            if (SeasonsDsu.slot(d) == slot)
                apply(c, id);
        }
    }

    static void apply(Context c, int device) {
        int slot = SeasonsDsu.slot(InputDevice.getDevice(device));
        Native.deviceProfile(device,
            slot >= 0 ? get(c, slot) : STANDARD);
    }
}
