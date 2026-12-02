"""SEASONS RDR [engine] (SZNSxAtlas Phase I): source checks of the Phase I efficiency switches. Each is off by default and its off path is the code as it was:
DM_RDR_TOUCH_REDRAW (TouchControls: redraws coalesced, input untouched), DM_RDR_G_SPIN (bounded trylocks before G's kernel wait), DM_RDR_LOCK_SPIN_KIND (separate spin
budgets for lock and condition waits), DM_RDR_GYRO_LAZY (gyroscope only after the game's first six-axis call; accelerometer kept), DM_RDR_CLEAR_LAYERS (layer-range
depth clears in the pass), and the pass merge's hazard ends made real (DM_RDR_PASS_MERGE stays off)."""
import re
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]


def read(p): return (REPO / p).read_text(encoding='utf-8')


def body(src, start, end='\n}\n'):
    s = src[src.index(start):]
    return s[:s.index(end)]


class TouchRedraw(unittest.TestCase):
    def test_off_by_default_and_input_first(self):
        t = read('android/app/src/main/java/dev/nxnative/android/TouchControls.java')
        self.assertIn('static volatile boolean coalesce;', t)   # false unless the run's env says so
        p = body(t, 'private void poll() {')
        # the host gets the touch (onTouchEvent's send) before poll; poll reads the state, ticks the haptic, then the off path is the old invalidate
        self.assertLess(p.index('Native.touchControlsState(pressed, sticks);'), p.index('if (!coalesce) { if (changed) invalidate(); return; }'))
        self.assertLess(p.index('performHapticFeedback'), p.index('if (!coalesce)'))
        self.assertIn('redrawSoon()', p)
        r = body(t, 'private void redrawSoon() {')
        self.assertIn('postDelayed(redrawDue', r)   # the last change is always drawn
        self.assertIn('FRAME_NS = 16_000_000L', t)
        k = body(t, 'private boolean knobMoved() {')
        self.assertIn('(sticks[k] == 0) != (drawnSticks[k] == 0)', k)   # coming to rest is drawn exactly
        g = read('android/app/src/main/java/dev/nxnative/android/GameActivity.java')
        self.assertIn('if (kv.startsWith("DM_RDR_TOUCH_REDRAW=")) touchRedraw = envOn(kv.substring(20));', g)
        self.assertEqual(len('DM_RDR_TOUCH_REDRAW='), 20)
        self.assertIn('TouchControls.coalesce = touchRedraw;', g)
        self.assertIn('getenv("DM_RDR_TOUCH_REDRAW")', read('dm/host/plat/front_android.c'))


class HostSync(unittest.TestCase):
    def setUp(self): self.s = read('dm/host/hle_thread.c')

    def test_g_spin_bounded_and_off_path(self):
        # (Phase K: DM_RDR_SYNC_ATTR's counting path sits before G_SPIN and takes G the same way: a trylock, G_SPIN's tries, then the kernel wait)
        self.assertIn('#define G_LOCK() do { if (g_rs_tel) g_lock_count(); else if (g_sattr) g_lock_attr(); else if (g_gspin) g_lock_spin(); else pthread_mutex_lock(&G); } while (0)', self.s)
        a = body(self.s, 'static void g_lock_attr(void) {')
        self.assertIn('for (int i = 1; i < g_gspin; i++)', a)   # the policy's tries, kept while counting
        b = body(self.s, 'static void g_lock_spin(void) {')
        self.assertIn('for (int i = 0; i < g_gspin; i++)', b)
        self.assertIn('pthread_mutex_lock(&G);', b)   # past the tries: the plain lock
        self.assertRegex(self.s, r'g_gspin = e && atoi\(e\) > 0 \? \(atoi\(e\) == 1 \? 40 : \(atoi\(e\) > 1000 \? 1000 : atoi\(e\)\)\) : 0;')

    def test_spin_kind(self):
        self.assertIn('uint32_t *sp = g_rs_spin_kind && kind == 2 ? &t->spin_ns_cv : &t->spin_ns;', self.s)
        b = body(self.s, 'static int64_t block_wait(thr_t *t, int kind, int64_t ns) {', '    while (!t->woke) {')
        self.assertNotIn('t->spin_ns =', b)   # both updates go through sp
        self.assertEqual(b.count('*sp = (uint32_t)'), 2)


class GyroLazy(unittest.TestCase):
    def test_demand_and_accelerometer_kept(self):
        h = read('dm/host/hle_hid.c')
        self.assertIn('six_demand();', body(h, 'static int six_states(SixAxisState *out, int n, uint32_t h) {'))
        self.assertIn('six_demand(); }', h)   # StartSixAxisSensor
        self.assertGreaterEqual(h.count('six_demand();'), 4)   # handles, start, states, at rest
        a = read('dm/host/android/input_android.c')
        self.assertIn('ASensorEventQueue_registerSensor(q, acc, 5000, 0);', a)   # accelerometer as before (shakes)
        self.assertIn('if (gyro_later && q && dm_motion_demanded()) {', a)
        self.assertIn('int gyro_later = gyro && lz && atoi(lz) != 0 && !dm_motion_demanded();', a)


class Render(unittest.TestCase):
    def setUp(self): self.s = read('dm/gfx/vk_android/vka_draw.c')

    def test_hazard_ends_are_real(self):
        for site in ('if (make_images(d, sh, 1)) { vka_rp_end_hazard(); make_images(d, sh, 0); }',
                     'bar_hazard(sh, d)) { g_bar_late++; vka_rp_end_hazard(); }',
                     'ub_hazard(d, sh, mesh, dw, di, mdi_n, mdi_st)) vka_rp_end_hazard();',
                     'if ((ds && R.rt_cont) || (dw_ && R.dread)) { vka_rp_end_hazard();'):   # (Phase L: also counts a kept-open draw ended anyway)
            self.assertIn(site, self.s)
        b = body(self.s, 'static void rp_end_hazard(const char *file, int line) {')
        self.assertIn('vka_rp_lazy_flush("a hazard")', b)
        self.assertIn('rp_end_real();', b)
        self.assertNotIn('g_lz = 1', b)   # never lazy
        self.assertIn('else if (g_lz_R.bar_pending) why = "a game barrier taken in the pass";', self.s)

    def test_clear_layers(self):
        self.assertIn('clr_layers = VKA_ENV("DM_RDR_CLEAR_LAYERS", 0) != 0;', self.s)
        self.assertIn('int sub = clr_layers && !att && ci < 0 && R.dnl == layers && c->nl && c->nl < R.dnl && c->l0 >= R.dl0 && c->l0 + c->nl <= R.dl0 + R.dnl', self.s)
        # a layer subset is never turned into loadOp CLEAR of the whole attachment: whole needs att, which sub excludes
        self.assertIn('int whole = att && ', self.s)
        self.assertIn('VkClearRect cr = {late[k]->rc, lbase[k], lcnt[k]};', self.s)
        self.assertIn('lbase[nlate] = sub ? c->l0 - R.dl0 : 0; lcnt[nlate] = sub ? c->nl : layers;', self.s)


class Registered(unittest.TestCase):
    def test_rows(self):
        t = read('docs/env_switches.tsv')
        for k in ('DM_RDR_TOUCH_REDRAW', 'DM_RDR_G_SPIN', 'DM_RDR_LOCK_SPIN_KIND', 'DM_RDR_GYRO_LAZY', 'DM_RDR_CLEAR_LAYERS'):
            self.assertRegex(t, r'\n' + k + r'\t(switch|diagnostic)\t')


if __name__ == '__main__':
    unittest.main()
