// SEASONS RDR [engine] (SZNSxAtlas): the black, full-screen transition a game's program restart shows with DM_RDR_RESTART_SCREEN=1 (ProgramRestart). It runs in the main
// process, opens over the ending game screen in the same task and on the same display, waits there until the old :game process has gone (ProgramRestart.fromScreen) and
// then starts the game again in place, without animations, so New Game / return to the main menu read as a black loading cut instead of a trip through the library.
// The guest is not restarted in place: the old process still ends and a new one starts (the same contract as the switch off, Build H).
// Back while it waits cancels the restart (the library underneath shows); an old process still there after ProgramRestart.WAIT_MS opens the library instead.
package dev.nxnative.android;

import android.app.Activity;
import android.graphics.Color;
import android.os.Bundle;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

public final class RestartScreen extends Activity {
    @Override protected void onCreate(Bundle saved) {
        super.onCreate(saved);
        View black = new View(this);
        black.setBackgroundColor(Color.BLACK);
        setContentView(black);
        immersive();
        // A screen made again (Android recreated it) has no wait running: the one that had it is gone, so this one only goes
        if (saved != null || !ProgramRestart.fromScreen(this, getIntent())) ProgramRestart.leaveQuietly(this);
    }

    @Override public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) immersive();
    }

    /** As GameActivity.immersive: no bars, under a cutout, so nothing moves between the game's last frame and the next run's first */
    private void immersive() {
        getWindow().getAttributes().layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        getWindow().setDecorFitsSystemWindows(false);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        WindowInsetsController c = getWindow().getInsetsController();
        if (c == null) return;
        c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
        c.hide(WindowInsets.Type.systemBars());
    }
}
