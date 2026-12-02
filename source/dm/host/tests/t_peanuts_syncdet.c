// SEASONS RDR [engine] (SZNSxAtlas K): deterministic tests of hle_thread.c's guest lock and condition SVCs, for every waiter-selection and wait path
// (DM_RDR_WAITQ, DM_RDR_PICK_ONCE, DM_RDR_WAIT_DIRECT, DM_RDR_LOCK_SPIN ...: the switches come from the environment; the Makefile runs the matrix), and a --bench
// mode for host performance comparisons. The scaffolding (the sdk-like user code around the SVCs, threads, the gate) is t_peanuts_syncstress.c's.
// Cases (each ordered by waiting until the threads are parked, not by sleeps):
//   1 critical-section mutual exclusion and an exact count (8 threads); its negative control: the same oracle on a lock that does nothing must see a violation
//   2 lock grant order: six waiters of mixed priority queued one by one; the lock goes by priority, then arrival; the exact lock word at every grant (waiters bit)
//   3 condition grant order with Signal(1) under the mutex (each requeued behind the signaller); the condition key word after each signal
//   4 Broadcast handoff chain: 40 waiters under the mutex (one chain), and 40 waiters each with its own mutex (40 grants in one SVC: beyond any fixed queue)
//   5 timeout / wake races: 3000 timed waits of 1-50 us against signals at random moments: one consumption per production, a timed-out wait never owns the lock
//   6 a grant committed but not published at the waiter's deadline (DM_RDR_WAIT_DIRECT, a test hook holds the publication): the wait returns the grant
//   7 stale futex notifications during a later wait (DM_RDR_WAIT_DIRECT): extra futex wakes on the token do not end the wait early
//   8 a stop of all threads between commit and publication (test hook): the stop completes, the grant arrives after the resume
//  8b publication while every thread is stopped: the waiter sees its token but runs no game code until the resume (DM_RDR_WAIT_DIRECT)
//  8c a stop of all threads after the waiter saw its token and before it left the SVC (test hook): no game code until the resume (DM_RDR_WAIT_DIRECT)
//   9 CancelSynchronization of a thread waiting on a handle: R_CANCELLED
//  10 thread lifetime: 300 waiters each signalled and freed right away (a publication's pin; ASan build)
// Negative controls (Makefile): built with DM_TEST_DIRECT_MUTANT_TIMEOUT case 6 must fail; with DM_TEST_DIRECT_MUTANT_NOWAKE the run must stall (caught by the alarm).
// Fault injection (Makefile matrix, DM_TEST_FUTEX_FAULT=probe | wait | wake): every case must still pass (the capability guard, polling, the 50 ms re-check).
#define _GNU_SOURCE
#include "../dm.h"
#include <assert.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <sys/mman.h>
#include <ucontext.h>
#include <unistd.h>
#include <sys/resource.h>
static __uint128_t g_no_v[32];
#undef PLAT_UC_X
#undef PLAT_UC_FP
#undef PLAT_UC_LR
#undef PLAT_UC_SP
#undef PLAT_UC_PC
#undef PLAT_UC_CPSR
#undef PLAT_UC_V
#undef PLAT_UC_FPSR
#undef PLAT_UC_FPCR
#define PLAT_UC_X(uc, i) ((uint64_t)((uc) != NULL) * 0 + (uint64_t)(i) * 0)
#define PLAT_UC_FP(uc) 0
#define PLAT_UC_LR(uc) 0
#define PLAT_UC_SP(uc) ((uint64_t)(uc)->uc_mcontext.gregs[REG_RSP])
#define PLAT_UC_PC(uc) ((uint64_t)(uc)->uc_mcontext.gregs[REG_RIP])
#define PLAT_UC_CPSR(uc) 0
#define PLAT_UC_V(uc) g_no_v
#define PLAT_UC_FPSR(uc) 0
#define PLAT_UC_FPCR(uc) 0
#undef dm_slot_get
#define dm_slot_get(s) ((void *)0)
// The wall clock as the host reads it: g_wall_ahead seconds ahead of the real one, which is what a deadline taken on it is after the clock was set back by that much
static _Atomic long g_wall_ahead;
static int test_clock_gettime(clockid_t id, struct timespec *ts) { int r = clock_gettime(id, ts); if (id == CLOCK_REALTIME) ts->tv_sec += atomic_load(&g_wall_ahead); return r; }
#define clock_gettime test_clock_gettime
// ---- G's hold time for --bench: G is taken and let go through these (and pthread_cond_wait lets it go and takes it back) ----
static pthread_mutex_t *g_hold_m;   // = &G, set in main
static __thread uint64_t t_hold0;
static _Atomic uint64_t g_hold_ns, g_hold_n, g_hold_max;
static uint64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
static void hold_begin(pthread_mutex_t *m) { if (m == g_hold_m) t_hold0 = mono_ns(); }
static void hold_end(pthread_mutex_t *m) { if (m == g_hold_m && t_hold0) { uint64_t d = mono_ns() - t_hold0; t_hold0 = 0; atomic_fetch_add(&g_hold_ns, d); atomic_fetch_add(&g_hold_n, 1);
    uint64_t mx = atomic_load(&g_hold_max); while (d > mx && !atomic_compare_exchange_weak(&g_hold_max, &mx, d)) {} } }
static int w_lock(pthread_mutex_t *m) { int r = pthread_mutex_lock(m); hold_begin(m); return r; }
static int w_trylock(pthread_mutex_t *m) { int r = pthread_mutex_trylock(m); if (!r) hold_begin(m); return r; }
static int w_unlock(pthread_mutex_t *m) { hold_end(m); return pthread_mutex_unlock(m); }
static int w_cwait(pthread_cond_t *c, pthread_mutex_t *m) { hold_end(m); int r = pthread_cond_wait(c, m); hold_begin(m); return r; }
static int w_ctwait(pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *d) { hold_end(m); int r = pthread_cond_timedwait(c, m, d); hold_begin(m); return r; }
#define pthread_mutex_lock w_lock
#define pthread_mutex_trylock w_trylock
#define pthread_mutex_unlock w_unlock
#define pthread_cond_wait w_cwait
#define pthread_cond_timedwait w_ctwait
#ifndef HLE_THREAD_SOURCE   // (another copy of the file, to show a case failing on it)
#define HLE_THREAD_SOURCE "../hle_thread.c"
#endif
#include HLE_THREAD_SOURCE
#undef pthread_mutex_lock
#undef pthread_mutex_trylock
#undef pthread_mutex_unlock
#undef pthread_cond_wait
#undef pthread_cond_timedwait
#undef clock_gettime

// ---- the host services hle_thread.c takes from other files ----
struct dm_flags g_flag;
uint64_t g_t0_ns;
void crash_thread_init(void) {}
void guest_thread_init(void) {}
void guest_thread_set_id(uint64_t id) { (void)id; }
void guest_gate_stack(int own_stack) { (void)own_stack; }
void *guest_sym(const char *name) { (void)name; return NULL; }
uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec; }
uint64_t guest_ns(void) { return now_ns(); }
int dm_detclock_enabled(void) { return 0; }
__thread _Atomic int dm_host_work;
pthread_key_t g_key18;
#include <sys/uio.h>
int plat_mem_read(uint64_t addr, void *out, size_t len) {
    struct iovec l = {out, len}, r = {(void *)(uintptr_t)addr, len}; return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)len ? 0 : -1;
}
plat_thread_t plat_thread_of(pthread_t t) { (void)t; return 0; }
plat_thread_t plat_thread_self(void) { return 0; }
void plat_thread_set_name(const char *name) { (void)name; }
int plat_thread_suspend(plat_thread_t t) { (void)t; return -1; }
int plat_thread_get_regs(plat_thread_t t, plat_regs_t *r) { (void)t; (void)r; return -1; }
void plat_thread_resume(plat_thread_t t) { (void)t; }
int plat_thread_run_state(plat_thread_t t) { (void)t; return -1; }
int64_t plat_thread_cpu_us(plat_thread_t t) { (void)t; return 0; }
int plat_threads(plat_thread_t **list, unsigned *n) { (void)list; (void)n; return -1; }
void plat_threads_release(plat_thread_t *list, unsigned n) { (void)list; (void)n; }
int plat_qos_set_self(plat_qos_t q) { (void)q; return 0; }
plat_qos_t plat_qos_of(pthread_t t) { (void)t; return PLAT_QOS_USER_INITIATED; }
void *plat_qos_override_start(pthread_t t, plat_qos_t q) { (void)t; (void)q; return NULL; }
void plat_qos_override_end(void *o) { (void)o; }
size_t plat_page_size(void) { return 4096; }
int dm_guest_stop_all(uint64_t timeout_ns); void dm_guest_resume_all(void);

// ---- game code: the section guestcode (the pause signal stops a thread only there or inside an SVC) ----
#define GUEST __attribute__((section("guestcode"), noinline))
extern const char __start_guestcode[], __stop_guestcode[];
static module_t g_fake_module;
module_t *module_of(const void *p) { return (const char *)p >= __start_guestcode && (const char *)p < __stop_guestcode ? &g_fake_module : NULL; }

static uint64_t g_stall_ns = 5000000000ull;   // a wake-up that has not come after this long is lost
static _Atomic int g_stop;                     // the storm ends: producers and signallers stop making work
static void fail(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));
static void fail(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); printf("FAIL "); vprintf(fmt, ap); printf("\n"); va_end(ap); fflush(stdout);
    svc_thread_dump();   // (takes no lock)
    _exit(1);
}
static int g_fail;
static void check(int ok, const char *what) { printf("%s %s\n", ok ? "ok  " : "FAIL", what); g_fail += !ok; fflush(stdout); }

// One SVC of a game thread, through the gate's entry and exit as gate_dispatch (hle.c) makes them
GUEST static uint64_t svc6(int num, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t *o1, uint64_t *o2) {
    uint64_t r[100]; r[0] = a0; r[1] = a1; r[2] = a2; r[3] = a3; r[4] = a4; r[5] = a5; for (int i = 6; i < 100; i++) r[i] = 0;
    thr_svc_enter(r, 0); svc_thread(num, r); thr_svc_leave();
    if (o1) *o1 = r[1];
    if (o2) *o2 = r[2];
    return r[0];
}
#define SVC(n, a0, a1, a2, a3) svc6(n, (uint64_t)(a0), (uint64_t)(a1), (uint64_t)(a2), (uint64_t)(a3), 0, 0, NULL, NULL)
// The same from a host thread (audio, vsync, a service's completion): no gate, no thread record
static uint64_t hsvc(int num, uint64_t a0, uint64_t a1) { uint64_t r[100] = {a0, a1}; svc_thread(num, r); return r[0]; }

typedef _Atomic uint32_t word_t;
GUEST static uint64_t rnd(uint64_t *s) { uint64_t x = *s; x ^= x << 13; x ^= x >> 7; x ^= x << 17; return *s = x; }
GUEST static void g_sleep(int64_t ns) { SVC(0x0B, ns, 0, 0, 0); }
// nn::os::detail::InternalCriticalSection (Enter / Leave) and InternalConditionVariable (Wait / TimedWait / Signal / Broadcast), as the sdk has them
GUEST static void mtx_lock(word_t *m) {
    uint32_t me = thr_cur_handle();
    for (;;) {
        uint32_t v = atomic_load(m);
        if (v == 0) { if (atomic_compare_exchange_strong(m, &v, me)) return; continue; }
        if (!(v & WAITERS_BIT) && !atomic_compare_exchange_strong(m, &v, v | WAITERS_BIT)) continue;
        SVC(0x1A, v & ~WAITERS_BIT, m, me, 0);
        if ((atomic_load(m) & ~WAITERS_BIT) == me) return;
    }
}
GUEST static void mtx_unlock(word_t *m) {
    uint32_t me = thr_cur_handle();
    if (atomic_compare_exchange_strong(m, &me, 0)) return;
    SVC(0x1B, m, 0, 0, 0);
}
GUEST static int cv_wait(word_t *key, word_t *m, int64_t ns) {   // 1 = timed out; the mutex is held again either way
    uint64_t r = SVC(0x1C, m, key, thr_cur_handle(), ns);
    if (r == R_TIMEOUT) { mtx_lock(m); return 1; }
    if (r) fail("WaitProcessWideKeyAtomic returned %#llx", (unsigned long long)r);
    if ((atomic_load(m) & ~WAITERS_BIT) != thr_cur_handle()) fail("a condition wait returned success without the mutex (word %#x, thread %#x)", atomic_load(m), thr_cur_handle());
    return 0;
}
GUEST static void cv_signal(word_t *key, int count) { if (atomic_load(key)) SVC(0x1D, key, count, 0, 0); }   // the sdk's test in user mode: key 0 = nobody waits, no SVC

void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp) {
    (void)sp; ((void (*)(uint64_t))entry)(arg);
    uint64_t r[100] = {0}; svc_thread(0x0A, r); abort();
}
// CreateThread + (a core mask) + StartThread; mask 0 = the ideal core alone, as created
GUEST static uint32_t spawn(void (*fn)(uint64_t), void *arg, int prio, int core, uint64_t mask) {
    uint64_t h = 0;
    if (svc6(0x08, 0, (uint64_t)(uintptr_t)fn, (uint64_t)(uintptr_t)arg, 0, (uint64_t)prio, (uint64_t)core, &h, NULL)) fail("CreateThread");
    if (mask) SVC(0x0F, h, (uint64_t)(int64_t)-3, mask, 0);
    if (SVC(0x09, h, 0, 0, 0)) fail("StartThread");
    return (uint32_t)h;
}
GUEST static void join(uint32_t h) {
    uint32_t hs[1] = {h};
    for (;;) { uint64_t r = SVC(0x18, 0, hs, 1, -1); if (!r) break; if (r != R_CANCELLED) fail("a wait on a thread handle returned %#llx", (unsigned long long)r); }
    SVC(0x16, h, 0, 0, 0);
}
// The main thread is one of the game's: while it waits on host time it stands inside an SVC, as a game thread that waits does (a stop of all threads counts it stopped)
static void main_idle(useconds_t us) { uint64_t gate[100] = {0}; thr_svc_enter(gate, 0); usleep(us); thr_svc_leave(); }


void (*dm_test_cv_after_release)(void);   // hle_thread.c's DM_TEST_HOOKS hook of t_condvar (unused here)
static void on_alarm(int sig) { (void)sig; static const char m[] = "FAIL the test hung (a lost wake-up)\n"; if (write(1, m, sizeof m - 1)) {} _exit(99); }
static int g_direct_on(void) { return g_direct && !g_core_preempt; }
static int nparked(int kind, uint64_t key) {
    int n = 0; pthread_mutex_lock(&G);
    for (thr_t *t = g_wait; t; t = t->next) if (t->wkind == kind && (kind == 2 ? t->wkey : t->waddr) == key) n++;
    pthread_mutex_unlock(&G); return n;
}
static void wait_parked(int kind, uint64_t key, int n, const char *what) {
    uint64_t t0 = now_ns(); while (nparked(kind, key) < n) { if (now_ns() - t0 > 5000000000ull) fail("%s: %d of %d waiters never parked", what, nparked(kind, key), n); main_idle(50); }
}
static void main_wait_until(_Atomic int *v, int want, const char *what) { uint64_t t0 = now_ns(); while (atomic_load(v) < want) { if (now_ns() - t0 > 5000000000ull) fail("%s: stuck at %d of %d", what, atomic_load(v), want); main_idle(50); } }

// ---- 1 ----
static word_t m1; static _Atomic int in_cs, cs_max, cs_bad; static uint64_t cs_count; static int g_fake_lock;
GUEST static void cs_worker(uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        if (!g_fake_lock) mtx_lock(&m1);
        int c = atomic_fetch_add(&in_cs, 1) + 1; if (c > 1) atomic_fetch_add(&cs_bad, 1);
        int mx = atomic_load(&cs_max); while (c > mx && !atomic_compare_exchange_weak(&cs_max, &mx, c)) {}
        uint64_t v = cs_count; for (volatile int k = 0; k < 20; k++) {} cs_count = v + 1;
        atomic_fetch_sub(&in_cs, 1);
        if (!g_fake_lock) mtx_unlock(&m1);
    }
}
static int run_cs(int fake, int nth, uint64_t per) {
    g_fake_lock = fake; cs_count = 0; atomic_store(&cs_max, 0); atomic_store(&cs_bad, 0); uint32_t h[16];
    for (int i = 0; i < nth; i++) h[i] = spawn(cs_worker, (void *)(uintptr_t)per, 40 + (i % 3) * 4, i % 3, 7);
    for (int i = 0; i < nth; i++) join(h[i]);
    return atomic_load(&cs_bad) == 0 && cs_count == (uint64_t)nth * per && atomic_load(&m1) == 0;
}

// ---- 2, 3: grant order ----
static word_t m2, k2; static int ord[64]; static _Atomic int nord, word_bad; static int ord_total;
typedef struct { int id; int cv; } ow_t;
GUEST static void order_waiter(uint64_t a) {
    ow_t *w = (ow_t *)a;
    mtx_lock(&m2);
    if (w->cv) cv_wait(&k2, &m2, -1);
    int pos = atomic_fetch_add(&nord, 1); ord[pos] = w->id;
    uint32_t v = atomic_load(&m2); int remaining = ord_total - pos - 1;
    if ((v & ~WAITERS_BIT) != thr_cur_handle() || (!!(v & WAITERS_BIT)) != (remaining > 0)) { atomic_fetch_add(&word_bad, 1); printf("     lock word %#x at grant %d (thread %#x, %d left)\n", v, pos, thr_cur_handle(), remaining); }
    mtx_unlock(&m2);
}
static int run_order(int cv, const char **why) {
    static const int prio[6] = {50, 40, 40, 45, 30, 40}; static ow_t ws[6]; uint32_t h[6]; int keybad = 0;
    atomic_store(&nord, 0); atomic_store(&word_bad, 0); ord_total = 6; atomic_store(&k2, 0);
    if (!cv) mtx_lock(&m2);
    for (int i = 0; i < 6; i++) { ws[i] = (ow_t){i, cv}; h[i] = spawn(order_waiter, &ws[i], prio[i], i % 3, 7); wait_parked(cv ? 2 : 1, cv ? (uint64_t)(uintptr_t)&k2 : (uint64_t)(uintptr_t)&m2, i + 1, "order"); }
    if (!cv) { if (atomic_load(&m2) != (thr_cur_handle() | WAITERS_BIT)) { *why = "lock word while the waiters queue"; return 0; } mtx_unlock(&m2); }
    else {
        if (atomic_load(&k2) != 1) { *why = "condition key while the waiters park"; return 0; }
        mtx_lock(&m2);
        for (int i = 0; i < 6; i++) { cv_signal(&k2, 1); if ((int)atomic_load(&k2) != (i < 5)) keybad = 1; }
        mtx_unlock(&m2);
    }
    for (int i = 0; i < 6; i++) join(h[i]);
    static const int want[6] = {4, 1, 2, 5, 3, 0};
    for (int i = 0; i < 6; i++) if (ord[i] != want[i]) { *why = "grant order"; printf("     order:"); for (int j = 0; j < 6; j++) printf(" %d", ord[j]); printf(" (want 4 1 2 5 3 0)\n"); return 0; }
    if (keybad) { *why = "condition key after a signal"; return 0; }
    if (atomic_load(&word_bad)) { *why = "lock word at a grant"; return 0; }
    if (atomic_load(&m2) != 0) { *why = "lock word after the last unlock"; return 0; }
    return 1;
}

// ---- 4: broadcast ----
enum { NB = 40 };
static word_t m4, k4, m4s[NB]; static _Atomic int got4[NB], ngot4;
typedef struct { int id, own; } bw_t;
GUEST static void bcast_waiter(uint64_t a) {
    bw_t *w = (bw_t *)a; word_t *m = w->own ? &m4s[w->id] : &m4;
    mtx_lock(m); cv_wait(&k4, m, -1);
    atomic_fetch_add(&got4[w->id], 1); atomic_fetch_add(&ngot4, 1);
    mtx_unlock(m);
}
static int run_bcast(int own, int inside) {
    static bw_t ws[NB]; uint32_t h[NB]; atomic_store(&ngot4, 0); atomic_store(&k4, 0);
    for (int i = 0; i < NB; i++) { atomic_store(&got4[i], 0); ws[i] = (bw_t){i, own}; h[i] = spawn(bcast_waiter, &ws[i], 40 + (i % 4) * 4, i % 3, 7); }
    wait_parked(2, (uint64_t)(uintptr_t)&k4, NB, "broadcast");
    if (inside) mtx_lock(&m4);
    cv_signal(&k4, -1);
    int keyok = atomic_load(&k4) == 0;
    if (inside) mtx_unlock(&m4);
    for (int i = 0; i < NB; i++) join(h[i]);
    int ok = keyok && atomic_load(&ngot4) == NB && atomic_load(&m4) == 0;
    for (int i = 0; i < NB; i++) ok &= atomic_load(&got4[i]) == 1 && atomic_load(&m4s[i]) == 0;
    return ok;
}

// ---- 5: timeout / wake races ----
static word_t m5, k5; static _Atomic int tok5, cons5, tmo5, wok5, bad5; static int n5;
static uint64_t g_rng = 0x2545F4914F6CDD1Dull;
GUEST static void race_waiter(uint64_t a) {
    uint64_t rng = a;
    for (int i = 0; i < n5; i++) {
        mtx_lock(&m5);
        while (!atomic_load(&tok5)) {
            int64_t ns = 1000 + (int64_t)(rnd(&rng) % 50000);
            uint64_t r = SVC(0x1C, &m5, &k5, thr_cur_handle(), ns);
            if (r == R_TIMEOUT) { if ((atomic_load(&m5) & ~WAITERS_BIT) == thr_cur_handle()) { atomic_fetch_add(&bad5, 1); fail("case 5: a timed-out wait owns the lock (word %#x)", atomic_load(&m5)); }
                                  atomic_fetch_add(&tmo5, 1); mtx_lock(&m5); }
            else if (r) fail("case 5: WaitProcessWideKeyAtomic returned %#llx", (unsigned long long)r);
            else { atomic_fetch_add(&wok5, 1); if ((atomic_load(&m5) & ~WAITERS_BIT) != thr_cur_handle()) fail("case 5: a woken wait without the lock"); }
        }
        atomic_store(&tok5, 0); atomic_fetch_add(&cons5, 1);
        mtx_unlock(&m5);
    }
}
static int run_race(int n) {
    n5 = n; atomic_store(&cons5, 0); atomic_store(&tmo5, 0); atomic_store(&wok5, 0);
    uint32_t h = spawn(race_waiter, (void *)(uintptr_t)0x9E3779B97F4A7C15ull, 44, 1, 7);
    for (int i = 0; i < n; i++) {
        main_wait_until(&cons5, i, "case 5 consumption");
        uint64_t d = rnd(&g_rng) % 60000, t0 = now_ns(); while (now_ns() - t0 < d) {}
        mtx_lock(&m5); atomic_store(&tok5, 1); cv_signal(&k5, 1); mtx_unlock(&m5);
    }
    join(h);
    printf("     case 5: %d timed out, %d woken\n", atomic_load(&tmo5), atomic_load(&wok5));
    return atomic_load(&cons5) == n && !atomic_load(&bad5) && atomic_load(&wok5) > 0 && atomic_load(&tmo5) > 0 && atomic_load(&m5) == 0;
}

// ---- 6, 8: hooks between commit and publication ----
static _Atomic int hook_mode, hook_hits; static _Atomic int stop_req, stop_done, stop_held, stop_release, stop_hold, stop_ran;
static _Atomic int r6set;   // (deadline_waiter: 1 = its game code after the SVC ran)
static void pub_hook(thr_t *t, uint32_t gen) {
    (void)t; (void)gen; int m = atomic_load(&hook_mode);
    if (m == 1) { atomic_fetch_add(&hook_hits, 1); usleep(6000); }   // 6: hold the publication past the waiter's deadline
    if (m == 2) { atomic_fetch_add(&hook_hits, 1); atomic_store(&stop_req, 1); while (!atomic_load(&stop_done)) usleep(100); }   // 8: a stop of all threads now
    if (m == 3) { atomic_fetch_add(&hook_hits, 1); atomic_store(&stop_req, 1); while (!atomic_load(&stop_held) && !atomic_load(&stop_done)) usleep(100); }   // 8b: publish once stopped
}
static void resumed_hook(thr_t *t) {   // 8c: the token seen, the SVC not left
    (void)t; if (atomic_load(&hook_mode) != 4) return;
    atomic_fetch_add(&hook_hits, 1); atomic_store(&stop_req, 1); while (!atomic_load(&stop_held) && !atomic_load(&stop_done)) usleep(100);
}
static word_t m6, k6; static uint64_t r6, r6dt; static uint32_t own6;
GUEST static void deadline_waiter(uint64_t a) {
    int64_t ns = (int64_t)a;
    mtx_lock(&m6);
    uint64_t t0 = now_ns(); r6 = SVC(0x1C, &m6, &k6, thr_cur_handle(), ns); r6dt = now_ns() - t0;
    own6 = atomic_load(&m6) & ~WAITERS_BIT;
    if (r6 == R_TIMEOUT) { if (own6 != thr_cur_handle()) mtx_lock(&m6); else { atomic_store(&r6set, 2); return; } }   // (a dropped grant: the lock is ours already)
    atomic_store(&r6set, 1);
    mtx_unlock(&m6);
}
static int run_deadline(void) {
    atomic_store(&r6set, 0); atomic_store(&hook_hits, 0);
    uint32_t h = spawn(deadline_waiter, (void *)(uintptr_t)2000000, 44, 1, 7);
    wait_parked(2, (uint64_t)(uintptr_t)&k6, 1, "case 6");
    atomic_store(&hook_mode, 1);
    mtx_lock(&m6); cv_signal(&k6, 1); mtx_unlock(&m6);   // committed in this unlock's handoff; published 6 ms later, after the 2 ms deadline
    atomic_store(&hook_mode, 0);
    uint64_t t0 = now_ns(); while (!atomic_load(&r6set)) { if (now_ns() - t0 > 3000000000ull) fail("case 6: no return"); main_idle(100); }
    if (atomic_load(&r6set) == 2) { printf("     case 6: returned a timeout while owning the lock (word owner %#x): the committed grant was dropped\n", own6); return 0; }
    join(h);
    int direct = g_direct_on();
    if (direct && atomic_load(&hook_hits) < 1) { printf("     case 6: the hook never ran\n"); return 0; }
    printf("     case 6: result %#llx after %.1f ms (%s)\n", (unsigned long long)r6, r6dt / 1e6, direct ? "publication held 6 ms past a 2 ms deadline" : "usual path: no publication to hold");
    return r6 == 0 && own6 == h;   // the grant, with the lock word naming the waiter
}
static word_t m7, k7; static _Atomic int st7;
GUEST static void stale_waiter(uint64_t a) {
    (void)a; mtx_lock(&m7);
    cv_wait(&k7, &m7, -1); atomic_store(&st7, 1);   // wait 1 (signalled)
    cv_wait(&k7, &m7, -1); atomic_store(&st7, 2);   // wait 2: stale notifications come first
    mtx_unlock(&m7);
}
static int run_stale(void) {
    atomic_store(&st7, 0);
    uint32_t h = spawn(stale_waiter, NULL, 44, 1, 7);
    wait_parked(2, (uint64_t)(uintptr_t)&k7, 1, "case 7");
    mtx_lock(&m7); cv_signal(&k7, 1); mtx_unlock(&m7);
    main_wait_until(&st7, 1, "case 7 wait 1");
    wait_parked(2, (uint64_t)(uintptr_t)&k7, 1, "case 7 wait 2");
    pthread_mutex_lock(&G); thr_t *t = h_get(h, O_THREAD); pthread_mutex_unlock(&G);
    for (int i = 0; i < 200; i++) { syscall(SYS_futex, &t->wtok, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0); pthread_cond_signal(&t->cv); if (!(i % 20)) main_idle(200); }
    main_idle(5000);
    int early = atomic_load(&st7) != 1 || nparked(2, (uint64_t)(uintptr_t)&k7) != 1;
    mtx_lock(&m7); cv_signal(&k7, 1); mtx_unlock(&m7);
    main_wait_until(&st7, 2, "case 7 wait 2 end");
    join(h);
    return !early;
}
// A host thread's stop of all threads. Resumed only if the stop succeeded (a failed dm_guest_stop_all has already released itself: resuming then was unbalanced).
// stop_hold: keep the world stopped (stop_held = 1) until stop_release
static void *stopper(void *a) {
    (void)a;
    while (!atomic_load(&stop_req)) usleep(100);
    if (dm_guest_stop_all(2000000000ull) != 0) { atomic_store(&stop_done, -1); return NULL; }
    if (atomic_load(&stop_hold)) {   // 8b/8c: held 30 ms while the hooks go on; whether the waiter ran game code is sampled before the resume
        atomic_store(&stop_held, 1); usleep(30000); atomic_store(&stop_ran, atomic_load(&r6set) != 0);
    } else usleep(2000);
    dm_guest_resume_all();
    atomic_store(&stop_done, 1); return NULL;
}
GUEST static void grant_signaller(uint64_t a) { (void)a; mtx_lock(&m6); cv_signal(&k6, 1); mtx_unlock(&m6); }   // 8b/8c: the grant from a game thread of its own
static void stopper_reset(int hold) { atomic_store(&stop_ran, 0); atomic_store(&stop_req, 0); atomic_store(&stop_done, 0); atomic_store(&stop_held, 0); atomic_store(&stop_release, 0); atomic_store(&stop_hold, hold); atomic_store(&hook_hits, 0); }
// 8b (mode 3) and 8c (mode 4): the world stays stopped while the waiter gets its token (and, for 8c, while it stands between the token and its SVC's exit);
// the waiter's game code (deadline_waiter after its SVC) must not run before the resume
static int run_stopped_resume(int mode) {
    stopper_reset(1); atomic_store(&r6set, 0);
    pthread_t st; pthread_create(&st, NULL, stopper, NULL);
    uint32_t h = spawn(deadline_waiter, (void *)(uintptr_t)-1, 44, 1, 7);
    wait_parked(2, (uint64_t)(uintptr_t)&k6, 1, mode == 3 ? "case 8b" : "case 8c");
    atomic_store(&hook_mode, mode);
    // the grant comes from another game thread: its SVC exit is gated by the stop too, and this controlling thread only touches atomics while every thread is stopped
    uint32_t sg = spawn(grant_signaller, NULL, 44, 2, 7);   // mode 3: its unlock's publication waits for the stop, then runs while stopped
    // this thread is a game thread too: it waits inside the gate (main_idle), which a stop counts as stopped
    uint64_t t0 = now_ns(); while (!atomic_load(&stop_done)) { if (now_ns() - t0 > 3000000000ull) fail("case 8b/8c: the stop never ended"); main_idle(200); }
    atomic_store(&hook_mode, 0);
    if (atomic_load(&stop_done) < 0) { printf("     the stop failed\n"); return 0; }
    int ran_while_stopped = atomic_load(&stop_ran), hits = atomic_load(&hook_hits);
    t0 = now_ns(); while (atomic_load(&r6set) != 1) { if (now_ns() - t0 > 3000000000ull) fail("case 8b/8c: no grant after the resume"); main_idle(100); }
    join(h); join(sg); pthread_join(st, NULL);
    if (ran_while_stopped) printf("     game code ran while every thread was stopped\n");
    if (hits < 1) printf("     the hook never ran\n");
    return !ran_while_stopped && hits >= 1 && atomic_load(&stop_done) == 1 && r6 == 0;
}
static int run_stop_before_pub(void) {
    stopper_reset(0);
    pthread_t st; pthread_create(&st, NULL, stopper, NULL);
    atomic_store(&r6set, 0);
    uint32_t h = spawn(deadline_waiter, (void *)(uintptr_t)-1, 44, 1, 7);
    wait_parked(2, (uint64_t)(uintptr_t)&k6, 1, "case 8");
    atomic_store(&hook_mode, g_direct_on() ? 2 : 0);
    mtx_lock(&m6); cv_signal(&k6, 1); mtx_unlock(&m6);
    atomic_store(&hook_mode, 0);
    if (!g_direct_on()) { atomic_store(&stop_req, 1); }
    uint64_t t0 = now_ns(); while (atomic_load(&r6set) != 1) { if (now_ns() - t0 > 3000000000ull) fail("case 8: no grant after the stop"); main_idle(100); }
    // this game thread waits inside the gate until the stop has ended (outside it, a stop could not count it stopped and would time out)
    t0 = now_ns(); while (!atomic_load(&stop_done)) { if (now_ns() - t0 > 3000000000ull) fail("case 8: the stop never ended"); main_idle(200); }
    join(h); pthread_join(st, NULL);
    if (atomic_load(&stop_done) != 1) printf("     the stop failed\n");
    return atomic_load(&stop_done) == 1 && r6 == 0;
}

// ---- 9: cancel ----
static _Atomic int c9; static uint64_t r9;
GUEST static void sleeper(uint64_t ns) { g_sleep((int64_t)ns); }
GUEST static void handle_waiter(uint64_t h) { uint32_t hs[1] = {(uint32_t)h}; r9 = SVC(0x18, 0, hs, 1, -1); atomic_store(&c9, 1); }
static int run_cancel(void) {
    atomic_store(&c9, 0);
    uint32_t s = spawn(sleeper, (void *)(uintptr_t)200000000, 44, 0, 7);
    uint32_t w = spawn(handle_waiter, (void *)(uintptr_t)s, 44, 1, 7);
    uint64_t t0 = now_ns(); for (;;) { pthread_mutex_lock(&G); thr_t *t = h_get(w, O_THREAD); int k = t ? t->wkind : -1; pthread_mutex_unlock(&G); if (k == 4) break; if (now_ns() - t0 > 3000000000ull) fail("case 9: never parked"); main_idle(50); }
    SVC(0x19, w, 0, 0, 0);
    main_wait_until(&c9, 1, "case 9");
    join(w); join(s);
    return r9 == R_CANCELLED;
}

// ---- 10: lifetime ----
static word_t m10, k10;
GUEST static void short_waiter(uint64_t a) { (void)a; mtx_lock(&m10); cv_wait(&k10, &m10, -1); mtx_unlock(&m10); }
static int run_lifetime(int n) {
    for (int i = 0; i < n; i++) {
        uint32_t h = spawn(short_waiter, NULL, 40 + (i % 3) * 4, i % 3, 7);
        wait_parked(2, (uint64_t)(uintptr_t)&k10, 1, "case 10");
        cv_signal(&k10, 1);   // outside the mutex: a direct grant of the free lock, published right before the waiter runs to its exit
        join(h);
    }
    return atomic_load(&m10) == 0;
}

// ---- --bench: an RDR-like job convoy (one producer, four workers, one mutex and two condition variables) ----
static word_t mb, kjob, kdone; static _Atomic int bq, bdone, bquit; static int bjobs;
static uint64_t *blat; static _Atomic uint64_t bstart_ns, bnlat;
GUEST static void bench_worker(uint64_t a) {
    uint64_t rng = a;
    for (;;) {
        mtx_lock(&mb);
        while (!atomic_load(&bq) && !atomic_load(&bquit)) cv_wait(&kjob, &mb, -1);
        if (!atomic_load(&bq)) { mtx_unlock(&mb); return; }
        atomic_fetch_sub(&bq, 1);
        uint64_t l = now_ns() - atomic_load(&bstart_ns); uint64_t k = atomic_fetch_add(&bnlat, 1); blat[k] = l;   // batch start to this job taken
        mtx_unlock(&mb);
        for (int i = 0; i < 300; i++) rnd(&rng);   // the job (about a microsecond)
        mtx_lock(&mb);
        if (atomic_fetch_add(&bdone, 1) + 1 == bjobs) cv_signal(&kdone, 1);
        mtx_unlock(&mb);
    }
}
static int cmp64(const void *a, const void *b) { uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b; return x < y ? -1 : x > y; }
static void bench(int batches, int jobs) {
    bjobs = jobs; blat = calloc((size_t)batches * jobs, sizeof *blat); uint64_t *bt = calloc((size_t)batches, sizeof *bt);
    uint32_t h[4]; for (int i = 0; i < 4; i++) h[i] = spawn(bench_worker, (void *)(uintptr_t)(0x1234567 + i), 44, i % 3, 7);
    wait_parked(2, (uint64_t)(uintptr_t)&kjob, 4, "bench");
    atomic_store(&g_hold_ns, 0); atomic_store(&g_hold_n, 0); atomic_store(&g_hold_max, 0);
    struct rusage r0, r1; getrusage(RUSAGE_SELF, &r0); struct timespec c0, c1; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c0); uint64_t w0 = now_ns();
    for (int b = 0; b < batches; b++) {
        mtx_lock(&mb);
        atomic_store(&bdone, 0); atomic_store(&bstart_ns, now_ns()); atomic_store(&bq, jobs);
        cv_signal(&kjob, -1);   // RDR's even wakes of all four workers: a broadcast under the mutex
        while (atomic_load(&bdone) < jobs) cv_wait(&kdone, &mb, -1);
        bt[b] = now_ns() - atomic_load(&bstart_ns);
        mtx_unlock(&mb);
    }
    uint64_t wall = now_ns() - w0; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &c1); getrusage(RUSAGE_SELF, &r1);
    mtx_lock(&mb); atomic_store(&bquit, 1); cv_signal(&kjob, -1); mtx_unlock(&mb);
    for (int i = 0; i < 4; i++) join(h[i]);
    uint64_t cpu = (uint64_t)(c1.tv_sec - c0.tv_sec) * 1000000000ull + (uint64_t)(c1.tv_nsec - c0.tv_nsec);
    long vcs = r1.ru_nvcsw - r0.ru_nvcsw, ivcs = r1.ru_nivcsw - r0.ru_nivcsw; uint64_t nl = atomic_load(&bnlat), handoffs = (uint64_t)batches * jobs;
    qsort(blat, nl, sizeof *blat, cmp64); qsort(bt, (size_t)batches, sizeof *bt, cmp64);
    printf("BENCH batches %d jobs %d | wall %.1f ms | CPU %.1f ms = %.2f us per completed job | switches %ld vol %ld invol = %.2f per job | "
           "job pickup us p50 %.1f p99 %.1f p99.9 %.1f | batch us p50 %.1f p99 %.1f p99.9 %.1f max %.1f | G held %.0f times per job, %.2f us average, max %.1f us\n",
           batches, jobs, wall / 1e6, cpu / 1e6, cpu / 1e3 / handoffs, vcs, ivcs, (double)(vcs + ivcs) / handoffs,
           blat[nl / 2] / 1e3, blat[nl * 99 / 100] / 1e3, blat[nl * 999 / 1000] / 1e3, bt[batches / 2] / 1e3, bt[batches * 99 / 100] / 1e3, bt[batches * 999 / 1000] / 1e3, bt[batches - 1] / 1e3,
           (double)atomic_load(&g_hold_n) / handoffs, atomic_load(&g_hold_n) ? atomic_load(&g_hold_ns) / 1e3 / atomic_load(&g_hold_n) : 0, atomic_load(&g_hold_max) / 1e3);
}

int main(int argc, char **argv) {
    signal(SIGALRM, on_alarm); alarm(240);
    setenv("DM_PREEMPT", "0", 1);
    g_hold_m = &G;
    dm_test_pub_before = pub_hook;
    dm_test_direct_resumed = resumed_hook;
    svc_thread_main_init();
    if (argc > 1 && !strcmp(argv[1], "--bench")) { int b = argc > 2 ? atoi(argv[2]) : 20000, j = argc > 3 ? atoi(argv[3]) : 8; bench(b, j); fflush(stdout); _exit(0); }
    printf("     paths: futex fault %d, WAIT_DIRECT %d (in force %d), PICK_ONCE %d, WAITQ %d, LOCK_SPIN %d, SIG_DEFER %d, G_SPIN %d\n", g_futex_fault, g_direct, g_direct_on(), g_pick_once, g_waitq, g_rs_spin, g_rs_sigdefer, g_gspin);
    const char *why = "";
    check(run_cs(0, 8, 20000), "1 mutual exclusion: 8 threads x 20000 critical sections, at most one inside, the exact count, lock word 0 after");
    if (!getenv("SYNCDET_NO_NEGCTL")) check(!run_cs(1, 8, 20000), "1 negative control: the same oracle sees violations on a lock that does nothing");
    else printf("skip 1 negative control (SYNCDET_NO_NEGCTL: its race is deliberate, for ThreadSanitizer runs)\n");
    { int ok = run_order(0, &why); check(ok, "2 lock grant order by priority then arrival, exact lock words at every grant"); if (!ok) printf("     (%s)\n", why); }
    { int ok = run_order(1, &why); check(ok, "3 condition grant order with Signal(1) under the mutex, the condition key after each signal"); if (!ok) printf("     (%s)\n", why); }
    check(run_bcast(0, 1), "4 Broadcast to 40 waiters under the mutex: each acquires once, key 0, lock 0");
    check(run_bcast(1, 0), "4 Broadcast to 40 waiters with their own free mutexes (40 grants in one SVC): each acquires once");
    check(run_race(3000), "5 3000 timed waits against signals: one consumption per production, no timed-out wait owns the lock");
    check(run_deadline(), "6 a grant committed but unpublished at the deadline is returned, not dropped");
    if (g_direct_on()) check(run_stale(), "7 stale futex notifications during a later wait do not end it early");
    else printf("skip 7 (DM_RDR_WAIT_DIRECT not in force)\n");
    check(run_stop_before_pub(), "8 a stop of all threads between commit and publication completes; the grant arrives after the resume");
    if (g_direct_on()) {
        check(run_stopped_resume(3), "8b publication while every thread is stopped: no game code until the resume, then the grant");
        check(run_stopped_resume(4), "8c a stop between the token and the SVC's exit: no game code until the resume, then the grant");
    } else printf("skip 8b, 8c (DM_RDR_WAIT_DIRECT not in force)\n");
    check(run_cancel(), "9 CancelSynchronization of a handle wait: R_CANCELLED");
    check(run_lifetime(300), "10 300 waiters signalled and freed right away");
    printf(g_fail ? "FAILED: %d\n" : "all passed%.0d\n", g_fail); fflush(stdout);
    _exit(g_fail ? 1 : 0);
}
