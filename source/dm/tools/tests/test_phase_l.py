"""SEASONS RDR [engine] (SZNSxAtlas Phase L): source checks of DM_RDR_HAZARD_SUB and DM_RDR_CPUSET, both off by default. The subresource predicate itself is tested by
dm/host/tests/t_android_hazsub.c; these checks pin the conditions around it (the game's registered range, never the clipped view; no shader writes in the pass; count-only
mode ends the pass; the CPU set comes from the app's permitted CPUs and named affinity rules keep precedence)."""
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]


def read(p): return (REPO / p).read_text(encoding='utf-8')


def body(src, start, end='\n}\n'):
    s = src[src.index(start):]
    return s[:s.index(end)]


class HazardSub(unittest.TestCase):
    def test_bar_hazard(self):
        d = read('dm/gfx/vk_android/vka_draw.c')
        b = body(d, 'static int bar_hazard(vka_shader *const sh[VKA_NSTAGE], const vka_dstate *d) {')
        self.assertIn('int hs = VKA_ENV("DM_RDR_HAZARD_SUB", 0);', b)   # off by default
        self.assertIn('if (draw_writes(sh, d))', b)                      # unchanged reasons first
        self.assertIn('if ((g_wk.pool[st] & VKA_POOL_READS) || g_wk.n[st] < 0)', b)
        self.assertIn('hz_no_pending_work(R.swrite, UB.n, R.nbc, vka_tf_pending(), vka_nan_on()) && r[i].what == VKA_R_TEX && vka_tex_id_in_pass_disjoint(r[i].tid)', b)
        self.assertIn('if (hs == 1) {', b)                               # only 1 keeps the pass open
        self.assertIn('return 1;   // count only (2): ended as before', b)
        self.assertNotIn('feedback_sub', d)                             # the layer plumbing of the first version is gone

    def test_shared_reference_view(self):
        t = read('dm/gfx/vk_android/vka_tex.c')
        v = body(t, 'static VkImageView view_of(')
        self.assertIn('hz_ref_levels(v != NULL, v && v->set_levels', v)   # view_of's own levels come from the shared helper
        self.assertIn('static int fb_view_levels(uint32_t *l0, uint32_t *nl, uint32_t att, int pin) { return hz_fb_view_levels(l0, nl, att, pin); }', t)
        f = body(t, 'int vka_tex_id_in_pass_disjoint(int id) {')
        self.assertIn('hz_ordinary(', f); self.assertIn('hz_ref_levels(', f); self.assertIn('hz_mips_disjoint(l0, nl, att, na)', f)
        self.assertIn('if (!remapped && l0 < im->levels)', f)
        self.assertNotIn('t_view_sid', f); self.assertNotIn('fb_samp_pin', f)   # no sampler pin, no clipped view
        self.assertNotIn('min_layer', f)                                      # mips only


class CpuSet(unittest.TestCase):
    def test_cpuset(self):
        r = read('dm/gfx/vk_android/vka_rdr.c')
        f = body(r, 'void vka_rdr_cpuset_apply(void) {')
        self.assertIn('const char *e = getenv("DM_RDR_CPUSET"); g_cs = 0;', f)
        self.assertIn('(g_cs_prime = cs_prime_cpu(&why)) < 0', f)           # the physical prime core, or off (O23: with the reason; test_phase_o23_policy checks the rule)
        self.assertIn('if (af_named(name)) continue;', f)                     # named rules take precedence
        self.assertIn('switch (cs_apply_task(tid, g_cs_prime, &err))', f)   # own mask less the prime core, read back
        self.assertNotIn('setpriority', f); self.assertNotIn('af_token', f)
        h = read('dm/gfx/vk_android/vka_cpuset.h')
        self.assertIn('cpu_set_t want = cur; CPU_CLR(prime, &want);', h)
        self.assertIn('return CPU_EQUAL(&got, &want) ? CS_MOVED : CS_DIFFERENT;', h)
        self.assertIn('vka_rdr_cpuset_apply();   // SEASONS RDR (SZNSxAtlas L): DM_RDR_CPUSET', r)
        self.assertIn('vka_rdr_cpuset_apply();', read('dm/host/plat/front_android.c'))


if __name__ == '__main__':
    unittest.main()
