package dev.peanuts.overlay;

import android.accessibilityservice.AccessibilityService;
import android.view.accessibility.AccessibilityEvent;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;

public final class SeasonsBypassService extends AccessibilityService {
    private static final String STATUS = "seasons-bypass-active";

    private static java.io.File status(Context c) {
        return new java.io.File(c.getFilesDir(), STATUS);
    }

    private void setActive(boolean enabled) {
        java.io.File f = status(this);
        try {
            if (enabled) f.createNewFile();
            else f.delete();
        } catch (java.io.IOException e) {
            android.util.Log.w("SeasonsBypass", "Status update failed", e);
        }
    }
    private boolean registered;

    private final BroadcastReceiver power = new BroadcastReceiver() {
        @Override public void onReceive(Context c, Intent i) {
            // Retain the last known bypass preference across disconnection.
        }
    };

    public static boolean isActive(Context c, boolean charging) {
        if (charging || !status(c).isFile()) return false;
        Intent battery = c.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        return battery != null
            && battery.getIntExtra("plugged", 0) != 0
            && battery.getIntExtra("status", 0)
                == android.os.BatteryManager.BATTERY_STATUS_NOT_CHARGING;
    }

    @Override protected void onServiceConnected() {
        super.onServiceConnected();
        setActive(false);
        if (!registered) {
            registerReceiver(power, new IntentFilter(Intent.ACTION_POWER_DISCONNECTED));
            registered = true;
        }
    }

    @Override public void onAccessibilityEvent(AccessibilityEvent event) {
        if (event == null ||
            event.getEventType() != AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED ||
            !"com.zui.game.service".contentEquals(event.getPackageName() == null ? "" : event.getPackageName())) return;

        for (CharSequence text : event.getText()) {
            if ("Bypass charging is on".contentEquals(text)) setActive(true);
            else if ("Bypass charging is off".contentEquals(text)) setActive(false);
        }
    }

    @Override public void onInterrupt() { setActive(false); }

    @Override public void onDestroy() {
        setActive(false);
        if (registered) unregisterReceiver(power);
        registered = false;
        super.onDestroy();
    }
}
