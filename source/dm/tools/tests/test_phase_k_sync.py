"""SEASONS RDR [engine] (SZNSxAtlas Phase K): source checks of the Phase K sync switches in dm/host/hle_thread.c, all off by default:
DM_RDR_SYNC_ATTR (attribution that keeps the lock policy), DM_RDR_PICK_ONCE (one waiter walk, verified against the second walk), DM_RDR_WAIT_DIRECT (futex-token
lock and condition waits: commit under G, publication after G, advisory futex, timeouts settled under G). The behaviour is tested by dm/host/tests/t_peanuts_syncdet.c;
these checks pin the contract points that a refactor could silently drop."""
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]


def read(p): return (REPO / p).read_text(encoding='utf-8')


def body(src, start, end='\n}\n'):
    s = src[src.index(start):]
    return s[:s.index(end)]


class PhaseK(unittest.TestCase):
    def setUp(self): self.s = read('dm/host/hle_thread.c')

    def test_off_by_default(self):
        for v, key in (('g_sattr', 'DM_RDR_SYNC_ATTR'), ('g_pick_once', 'DM_RDR_PICK_ONCE'), ('g_direct', 'DM_RDR_WAIT_DIRECT')):
            self.assertIn('e = getenv("%s"); %s = e && atoi(e) != 0;' % (key, v), self.s)
        self.assertIn('static int g_direct;', self.s)   # zero unless the environment says so

    def test_attr_keeps_policy(self):
        a = body(self.s, 'static void g_lock_attr(void) {')
        self.assertIn('pthread_mutex_trylock(&G)', a)
        self.assertIn('for (int i = 1; i < g_gspin; i++)', a)
        self.assertIn('pthread_mutex_lock(&G);', a)

    def test_pick_once_same_choice_and_verified(self):
        p = body(self.s, 'static thr_t *pick_more(int kind, uint64_t a, int *more) {')
        self.assertEqual(p.count('t->prio < b->prio || (t->prio == b->prio && t->wseq < b->wseq)'), 2)   # both selectors, pick's order
        self.assertIn('*more = n > 1;', p)
        h = body(self.s, 'static void lock_handoff(uint64_t addr) {')
        self.assertIn('if (g_rs_verify) { thr_t *r = pick(1, addr);', h)
        self.assertIn('st32(addr, w->wtag | (more ? WAITERS_BIT : 0));', h)
        self.assertIn('if (cnt > 0 && n >= cnt) { left = more; break; }', self.s)

    def test_direct_publication_order(self):
        f = body(self.s, 'static void pub_flush(void) {')
        i_read, i_store = f.index('thr_t *n = p->pub_next; uint32_t g = p->pub_gen;'), f.index('__atomic_store_n(&p->wtok, g, __ATOMIC_RELEASE);')
        i_wake, i_pin = f.index('futex_wake1(&p->wtok);'), f.index('atomic_fetch_sub_explicit(&p->sig_pend, 1, memory_order_release);')
        self.assertLess(i_read, i_store); self.assertLess(i_store, i_wake); self.assertLess(i_wake, i_pin)
        self.assertNotIn('G_LOCK', f); self.assertNotIn('pthread_mutex_lock', f)   # never needs G (thr_free holds G while it waits for the pins)
        self.assertIn('#define G_UNLOCK_SIG() do { t_sigdefer = 0; pthread_mutex_unlock(&G); if (t_nsig) sig_flush(); if (t_pub) pub_flush(); } while (0)', self.s)
        w = body(self.s, 'static void wake(thr_t *t, int64_t res) {')
        self.assertLess(w.index('__atomic_store_n(&t->woke, 1, __ATOMIC_RELEASE);'), w.index('if (t->dparked) {'))   # committed under G first
        self.assertIn('atomic_fetch_add_explicit(&t->sig_pend, 1, memory_order_relaxed); t->pub_next = t_pub; t_pub = t;', w)
        self.assertIn('note_runnable(t);', w[w.index('if (t->dparked) {'):])

    def test_direct_waiter_contract(self):
        b = body(self.s, 'static int64_t block_direct(thr_t *t, int kind, int64_t ns) {')
        self.assertIn('if (gen == __atomic_load_n(&t->wtok, __ATOMIC_RELAXED)) gen++;', b)   # never equal to a stale token
        self.assertIn('clock_gettime(CLOCK_MONOTONIC, &dl)', b)
        self.assertIn('rc = futex_wait_abs(&t->wtok, v, &sl);', b)                           # absolute deadline, in 50 ms slices
        self.assertIn('FUTEX_WAIT_BITSET_PRIVATE', body(self.s, 'static long futex_wait_abs(uint32_t *a, uint32_t v, const struct timespec *abs) {'))
        self.assertIn('atomic_load_explicit(&g_futex_wake_bad, memory_order_relaxed)) { struct timespec ps = {0, 100000}; nanosleep(&ps, NULL); continue; }', b)   # no busy retry
        self.assertIn('if (!at_deadline) continue;   // a slice ended: re-check the token', b)
        self.assertIn('if (__atomic_load_n(&t->wtok, __ATOMIC_ACQUIRE) == gen)', b)           # the spin acquires the token
        self.assertIn('uint32_t v = __atomic_load_n(&t->wtok, __ATOMIC_ACQUIRE);\n        if (v == gen) break;', b)   # every futex return re-checks
        self.assertIn('if (!t->woke) { wait_unlink(t); t->wkind = 0; t->dparked = 0; return R_TIMEOUT; }', b)   # settled under G
        self.assertIn('pthread_mutex_unlock(&G); timed = 0;', b)                              # committed: wait for its publication
        self.assertIn('t_g_dropped = 1;', b)
        self.assertIn('if (g_direct && (kind == 1 || kind == 2) && !g_core_preempt && !(ns > 0 && dm_detclock_enabled())) return block_direct(t, kind, ns);', self.s)
        self.assertIn('if (t_pub) { pthread_mutex_unlock(&G); if (t_nsig) sig_flush(); pub_flush(); G_LOCK(); }', self.s)   # old-path waiters drain first
        self.assertEqual(self.s.count('G_RELEASE_AFTER_BLOCK(rs_verify('), 2)                # ArbitrateLock, WaitProcessWideKeyAtomic
        self.assertIn('if (t_pub || t_g_dropped) {', self.s)                                  # the svc_thread safety net

    def test_tests_exist(self):
        mk = read('dm/host/tests/Makefile')
        for t in ('peanuts-syncdet:', 'peanuts-syncdet-controls:', 't_peanuts_syncdet_asan:', 't_peanuts_syncdet_tsan:', 'DM_TEST_DIRECT_MUTANT_TIMEOUT', 'DM_TEST_DIRECT_MUTANT_NOWAKE'):
            self.assertIn(t, mk)


    def test_capability_guard(self):
        p = body(self.s, 'static int futex_probe(char *why, size_t n) {')
        self.assertIn('errno == EAGAIN', p); self.assertIn('errno == ETIMEDOUT', p); self.assertIn('futex_wake_n(&w, 1)', p)
        self.assertIn('if (g_direct) { char why[160] = ""; if (!futex_probe(why, sizeof why)) { g_direct = 0;', self.s)   # before any direct wait registers


if __name__ == '__main__':
    unittest.main()
