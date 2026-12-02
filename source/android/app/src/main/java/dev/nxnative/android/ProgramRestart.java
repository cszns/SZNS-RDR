// SEASONS RDR [engine] (SZNSxAtlas): a game's program restart (the host's oe::RestartProgram, hle_oe.c; front_restart_program; nxlaunch.c restart_program). On hardware the
// application ends and the system starts the same program again with a launch parameter. Here:
//   1. the host has written the parameter to the run's file (DM_LAUNCH_PARAM_OUT) and calls request() on a thread of nxlaunch.c;
//   2. request() asks the main process (MainActivity, a singleTask in the app's own process) to start this game again once this :game process is gone, then ends this run
//      the way Stop does (ExitWatch.stopped: no crash notice; finish; the process killed);
//   3. MainActivity.fromIntent hands the request to fromIntent() here, which waits until the old process has died (it holds the save's lock and this game's host) and
//      starts GameActivity with the same extras and peanuts_restart = true; GameActivity then passes the parameter file as DM_LAUNCH_PARAM, popped once by the host.
// Starting the new screen from the :game process itself could put it into the process that is about to be killed, which is why the main process does it.
// SEASONS RDR (H2): DM_RDR_RESTART_SCREEN=1 (default 0) shows RestartScreen, a black screen of the main process in the game's own task, instead of MainActivity
// (the library) while steps 2-3 run: request() opens it over the game screen and ends the run without the frontend's moveTaskToBack, and it does the wait and the start
// (fromScreen). With 0 the path is Build H's exactly, kept as the fallback.
package dev.nxnative.android;

import android.app.Activity;
import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;

final class ProgramRestart {
    private ProgramRestart() {}

    static final String EXTRA_RESTART = "peanuts_restart";              // GameActivity: this start is a program restart (its parameter file goes to the host)
    private static final String EXTRA_PID = "peanuts_restart_pid";      // MainActivity: the :game process to wait for
    private static final String EXTRA_GAME = "peanuts_restart_game";    // MainActivity: the game's start extras
    static final long WAIT_MS = 15000;
    private static final long STEP_MS = 100;

    private static final Handler UI = new Handler(Looper.getMainLooper());
    private static GameActivity screen;   // UI thread
    private static volatile boolean blackScreen;   // DM_RDR_RESTART_SCREEN of this run (GameActivity's start reads the env lines)

    static void blackScreen(boolean on) { blackScreen = on; }

    static void screen(GameActivity a) { screen = a; }
    static void gone(GameActivity a) { if (screen == a) screen = null; }

    /** The launch parameter's file of a title (internal storage; the host writes it, the next run's host pops it) */
    static java.io.File paramFile(Context c, String titleId) {
        java.io.File d = new java.io.File(c.getFilesDir(), "launch");
        if (!d.isDirectory() && !d.mkdirs()) Native.note("[RED] restart: cannot make " + d);
        return new java.io.File(d, titleId + ".param");
    }

    /** Called by nxlaunch.c on a thread of its own: true when the restart was taken (this run ends soon), false without a game screen */
    static boolean request() {
        final boolean[] taken = {false};
        final Object done = new Object();
        UI.post(() -> {
            GameActivity a = screen;
            if (a != null && !a.isFinishing() && !a.isDestroyed()) {
                Bundle game = a.getIntent().getExtras() == null ? new Bundle() : new Bundle(a.getIntent().getExtras());
                game.remove(EXTRA_RESTART);
                boolean black = blackScreen;
                // SEASONS RDR (H2): the black screen opens in this task on this display (no NEW_TASK); the library is Build H's way
                Intent back = (black ? new Intent(a, RestartScreen.class).addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION)
                                     : new Intent(a, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
                        .putExtra(EXTRA_PID, android.os.Process.myPid()).putExtra(EXTRA_GAME, game);
                try {
                    a.startActivity(back);
                    Native.note("[nxlaunch] restart: the game starts again once this process has ended" + (black ? " (black transition screen, DM_RDR_RESTART_SCREEN)" : ""));
                    taken[0] = true;
                    if (black) a.endForRestart(); else a.end();
                } catch (RuntimeException e) {
                    Native.note("[RED] restart: cannot ask the launcher to start the game again: " + e);
                }
            }
            synchronized (done) { done.notifyAll(); }
        });
        synchronized (done) { try { done.wait(5000); } catch (InterruptedException e) { Thread.currentThread().interrupt(); } }
        return taken[0];
    }

    /** MainActivity.fromIntent: a restart request; true when it was one (taken here) */
    static boolean fromIntent(MainActivity m, Intent i) { return waitAndStart(m, i, false); }

    /** RestartScreen.onCreate (H2): its request; false when the intent has none (the screen then goes) */
    static boolean fromScreen(RestartScreen s, Intent i) { return waitAndStart(s, i, true); }

    /** The wait for the old process and the new run's start; black: the launcher is RestartScreen, which goes once the game was started (or the wait failed) */
    private static boolean waitAndStart(Activity launcher, Intent i, boolean black) {
        if (i == null || !i.hasExtra(EXTRA_PID)) return false;
        final int pid = i.getIntExtra(EXTRA_PID, -1);
        final Bundle game = i.getBundleExtra(EXTRA_GAME);
        i.removeExtra(EXTRA_PID); i.removeExtra(EXTRA_GAME);   // not again when the screen is created again
        if (game == null) { if (black) leaveQuietly(launcher); return true; }
        final long until = System.currentTimeMillis() + WAIT_MS;
        Runnable poll = new Runnable() {
            @Override public void run() {
                if (black && (launcher.isFinishing() || launcher.isDestroyed())) { android.util.Log.i("nxnative", "restart: the transition screen was left (Back): not started again"); return; }
                if (pid > 0 && ExitWatch.alive(launcher, pid) && System.currentTimeMillis() < until) { UI.postDelayed(this, STEP_MS); return; }
                if (pid > 0 && ExitWatch.alive(launcher, pid)) {
                    android.util.Log.w("nxnative", "restart: the old game process " + pid + " is still there after " + WAIT_MS + " ms: not started again");
                    if (black) { launcher.startActivity(new Intent(launcher, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION)); leaveQuietly(launcher); }
                    return;
                }
                Intent play = new Intent(launcher, GameActivity.class).putExtras(game).putExtra(EXTRA_RESTART, true);
                if (black) play.addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION);
                dev.peanuts.Screens.startGame(launcher, play);
                if (black) leaveQuietly(launcher);
            }
        };
        UI.post(poll);
        return true;
    }

    /** Finish without the close animation, so the black screen hands over to the game's own (black until its first frame) window with no fade */
    @SuppressWarnings("deprecation")   // overrideActivityTransition (API 34) needs the opening side's cooperation; this is the finishing side
    static void leaveQuietly(Activity a) {
        a.finish();
        a.overridePendingTransition(0, 0);
    }
}
