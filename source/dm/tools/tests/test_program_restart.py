"""SEASONS RDR [engine] (SZNSxAtlas): the program restart (nn::oe::RestartProgram) across host, launcher shim and Java.
Red Dead Redemption's "reboot" thread calls oe::RestartProgram for New Game and a return to the main menu; the SDK's own version read through am's null
IApplicationFunctions (sdk+0x1c4c88). These source checks keep the pieces wired: the host implements the exact symbol the game imports and never returns to
the guest, the parameter goes through launch_param.h, the Android front end and nxlaunch.c register the callback, GameActivity passes the files only on a restart and
protects their keys, and MainActivity takes the restart request before anything else.
H2: DM_RDR_RESTART_SCREEN=1 swaps the library for RestartScreen (black, main process, the game's task); 0 keeps Build H's path, the fallback."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
OE = REPO / 'dm/host/hle_oe.c'
FRONT = REPO / 'dm/host/plat/front_android.c'
SHIM = REPO / 'android/app/src/main/cpp/nxlaunch.c'
JAVA = REPO / 'android/app/src/main/java/dev/nxnative/android'
MANIFEST = REPO / 'android/app/src/main/AndroidManifest.xml'
SWITCHES = REPO / 'docs/env_switches.tsv'


def read(p): return p.read_text(encoding='utf-8')


class ProgramRestart(unittest.TestCase):
    def test_host_implements_the_imported_symbol(self):
        s = read(OE)
        self.assertIn('HLE_FORCE_BIG("_ZN2nn2oe14RestartProgramEPKvm"', s)   # what RDR's main imports (nn::oe::RestartProgram(void const*, unsigned long))
        body = s[s.index('h_oe_RestartProgram'):]
        body = body[:body.index('\n}\n')]
        self.assertIn('front_restart_program()', body)
        self.assertIn('for (;;) pause();', body)      # taken: the guest thread never returns (as on hardware)
        self.assertIn('_exit(0);', body)              # not taken: the run ends, the guest is not told it restarted
        self.assertNotIn('return;', body)

    def test_parameter_goes_through_launch_param(self):
        s = read(OE)
        self.assertIn('launch_param_write(path, param, n)', s)
        self.assertIn('launch_param_pop(path, buf, n, &k, &total)', s)
        self.assertIn('getenv("DM_LAUNCH_PARAM")', s)
        self.assertIn('getenv("DM_LAUNCH_PARAM_OUT")', s)

    def test_callbacks_registered(self):
        self.assertIn('void nxhost_restart_callback(nxhost_restart_fn fn, void *ctx)', read(FRONT))
        self.assertIn('int front_restart_program(void)', read(FRONT))
        sh = read(SHIM)
        self.assertIn('#pragma weak nxhost_restart_callback', sh)
        self.assertIn('restart_setup(env);', sh)
        self.assertIn('"dev/nxnative/android/ProgramRestart"', sh)
        self.assertIn('"request", "()Z"', sh)

    def test_java_side(self):
        g = read(JAVA / 'GameActivity.java')
        self.assertIn('"DM_LAUNCH_PARAM", "DM_LAUNCH_PARAM_OUT"', g)   # launcher-only keys
        self.assertRegex(g, r'getBooleanExtra\(ProgramRestart\.EXTRA_RESTART, false\) && lp\.isFile\(\)\) env\.add\("DM_LAUNCH_PARAM="')
        self.assertIn('ProgramRestart.screen(this);', g)
        self.assertIn('ProgramRestart.gone(this);', g)
        m = read(JAVA / 'MainActivity.java')
        f = m[m.index('private void fromIntent(Intent i) {'):]
        self.assertLess(f.index('ProgramRestart.fromIntent(this, i)'), f.index('Ondevice.fromIntent'))
        r = read(JAVA / 'ProgramRestart.java')
        self.assertIn('ExitWatch.alive(launcher, pid)', r)   # the new run starts only once the old process (save lock, host) is gone
        self.assertIn('a.end();', r)


    def test_black_screen_switch(self):
        r = read(JAVA / 'ProgramRestart.java')
        req = r[r.index('static boolean request()'):r.index('static boolean fromIntent(')]
        # off (default): Build H's request exactly, the library in a new task and end(); on: RestartScreen in this task, endForRestart()
        self.assertIn('new Intent(a, MainActivity.class).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)', req)
        self.assertIn('new Intent(a, RestartScreen.class).addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION)', req)
        self.assertIn('if (black) a.endForRestart(); else a.end();', req)
        self.assertIn('private static volatile boolean blackScreen;', r)   # off unless the run's env says so
        w = r[r.index('private static boolean waitAndStart('):]
        self.assertIn('ExitWatch.alive(launcher, pid)', w)   # both ways wait for the old process
        self.assertIn('launcher.isFinishing() || launcher.isDestroyed()', w)   # Back on the black screen cancels
        self.assertIn('new Intent(launcher, MainActivity.class)', w)   # a stuck old process: the library, not a black screen forever
        g = read(JAVA / 'GameActivity.java')
        self.assertIn('if (kv.startsWith("DM_RDR_RESTART_SCREEN=")) restartScreen = envOn(kv.substring(22));', g)
        self.assertEqual(len('DM_RDR_RESTART_SCREEN='), 22)
        self.assertIn('ProgramRestart.blackScreen(restartScreen);', g)
        e = g[g.index('void endForRestart() {'):]
        e = e[:e.index('\n    }\n')]
        self.assertIn('ExitWatch.stopped();', e)
        self.assertIn('killProcess', e)
        self.assertNotIn('backToFrontend', e)
        s = read(JAVA / 'RestartScreen.java')
        self.assertIn('ProgramRestart.fromScreen(this, getIntent())', s)
        m = read(MANIFEST)
        a = m[m.index('android:name=".RestartScreen"'):]
        a = a[:a.index('/>')]
        self.assertNotIn('android:process', a)   # main process: it outlives the :game process it waits for
        self.assertIn('android:exported="false"', a)
        self.assertIn('android:screenOrientation="locked"', a)
        self.assertIn('\nDM_RDR_RESTART_SCREEN\tswitch\t', read(SWITCHES))


if __name__ == '__main__':
    unittest.main()
