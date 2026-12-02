//          0x10 GetCurrentProcessorNumber 0x25 GetThreadId 0x19 CancelSynchronization
// Thread and synchronization SVCs of the Horizon kernel, implemented natively: each guest thread = one host pthread, running on the guest stack given by the SDK.
// The SDK's nn::os runs as is; only the "kernel" underneath it is replaced by the host:
//   Threads    0x08 CreateThread 0x09 StartThread 0x0A ExitThread 0x0B SleepThread 0x0C/0x0D priority 0x0E/0x0F core mask
//              0x10 GetCurrentProcessorNumber 0x25 GetThreadId 0x19 CancelSynchronization
//   Locks      0x1A ArbitrateLock 0x1B ArbitrateUnlock (tag word = owner handle | 0x40000000 has waiters)
//   Condition  0x1C WaitProcessWideKeyAtomic 0x1D SignalProcessWideKey
//   Address    0x34 WaitForAddress 0x35 SignalToAddress
//   Events     0x45 CreateEvent 0x11 SignalEvent 0x12 ClearEvent 0x17 ResetSignal 0x18 WaitSynchronization 0x16 CloseHandle
// Semantics follow the public Horizon kernel behavior (KConditionVariable / KAddressArbiter / KSynchronization of Atmosphère mesosphère).
// All waits hang on one global lock G, with one condition variable per thread; correctness first, performance to be measured later.
#include "dm.h"
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <sys/mman.h>
#include <time.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdatomic.h>
#if defined(__linux__) || defined(__ANDROID__)
#include <linux/futex.h>
#include <sys/syscall.h>
#define DM_WAIT_DIRECT_OK 1   // SEASONS RDR (SZNSxAtlas K): DM_RDR_WAIT_DIRECT needs the futex syscall (Android, Linux; not Apple)
// SEASONS RDR (SZNSxAtlas K): the two futex operations block_direct / pub_flush use, through one place each (DM_TEST_HOOKS builds can inject failures:
// DM_TEST_FUTEX_FAULT=probe | wait | wake)
static int g_futex_fault, g_futex_probing;   // test builds only: 1 probe, 2 wait, 3 wake (2 and 3 after the probe: the runtime paths)
static long futex_wait_abs(uint32_t *a, uint32_t v, const struct timespec *abs) {
    if (g_futex_fault == 2 && !g_futex_probing) { errno = ENOSYS; return -1; }
    return syscall(SYS_futex, a, FUTEX_WAIT_BITSET_PRIVATE, v, abs, NULL, FUTEX_BITSET_MATCH_ANY);
}
static long futex_wake_n(uint32_t *a, int n) {
    if (g_futex_fault == 3 && !g_futex_probing) { errno = ENOSYS; return -1; }
    return syscall(SYS_futex, a, FUTEX_WAKE_PRIVATE, n, NULL, NULL, 0);
}
// The capability guard, once before any direct wait can register (rs_init): on a word of this process, FUTEX_WAIT_BITSET_PRIVATE must answer a value mismatch with
// EAGAIN and an absolute CLOCK_MONOTONIC deadline already past with ETIMEDOUT, and FUTEX_WAKE_PRIVATE must return a count. Anything else (ENOSYS, EPERM from a
// seccomp filter, EINVAL): DM_RDR_WAIT_DIRECT stays off and every wait keeps the condition-variable path
static int futex_probe(char *why, size_t n) {
    if (g_futex_fault == 1) { snprintf(why, n, "probe failure injected (test)"); return 0; }
    uint32_t w = 1; struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now); g_futex_probing = 1;
    errno = 0; long r = futex_wait_abs(&w, 0, &now);
    if (!(r == -1 && errno == EAGAIN)) { g_futex_probing = 0; snprintf(why, n, "FUTEX_WAIT_BITSET (value mismatch) answered %ld errno %d", r, errno); return 0; }
    errno = 0; r = futex_wait_abs(&w, 1, &now);
    if (!(r == -1 && errno == ETIMEDOUT)) { g_futex_probing = 0; snprintf(why, n, "FUTEX_WAIT_BITSET (deadline past) answered %ld errno %d", r, errno); return 0; }
    errno = 0; r = futex_wake_n(&w, 1); g_futex_probing = 0;
    if (r < 0) { snprintf(why, n, "FUTEX_WAKE answered %ld errno %d", r, errno); return 0; }
    return 1;
}
#endif

#define R_TIMEOUT     0xEA01u   // Kernel module 1, description 117
#define R_CANCELLED   0xEC01u   // 118
#define R_BAD_HANDLE  0xE401u   // 114
#define R_BAD_STATE   0xFA01u   // 125
#define R_OUT_OF_RES  0xCE01u   // 103
#define WAITERS_BIT   0x40000000u
#define H_CUR_THREAD  0xFFFF8000u

enum { O_FREE, O_THREAD, O_EVENT_R, O_EVENT_W };
// Service-layer SystemEvent bindings (see hle_bind_system_event): guest SystemEventType address → the write-end handle of its kernel event.
// An entry lives as long as that handle: CloseHandle on it removes the entry (se_unbind), so a SystemEvent destroyed and created again at the same address gets a new kernel event.
// Entries used to stay forever: the second bind returned early, the new event was never created and signals went to the closed handle (or to whatever event reused its number).
// Lock order: G, then g_se_lock (nothing takes G while holding g_se_lock)
static struct { void *ev; uint32_t wh; uint64_t id; } g_se[512];
static int g_nse;
static uint64_t g_next_se_id = 1;   // g_se_lock: binding identity survives neither address nor handle reuse
static pthread_mutex_t g_se_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t se_find(void *ev) {   // caller holds g_se_lock
    for (int i = 0; i < g_nse; i++) if (g_se[i].ev == ev) return g_se[i].wh;
    return 0;
}
static void se_unbind(uint32_t wh) {   // caller holds G
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; ) if (g_se[i].wh == wh) g_se[i] = g_se[--g_nse]; else i++;
    pthread_mutex_unlock(&g_se_lock);
}
typedef struct event { int signaled; int refs; } event_t;
typedef struct thr {
    uint32_t handle; uint64_t id;
    uint64_t entry, arg, stack_top; int prio, core; uint64_t mask;
    uint64_t born_ns, exit_ns; uint32_t born_tick, exit_tick;   // Time of creation / exit and the game tick at that time (for the state dump: did the job worker exit before the stall)
    int started, entered, exited, cancel;   // entered: its pthread has been dispatched and goes on to guest code
    pthread_t pt; pthread_cond_t cv;
    // Current wait: kind 0=none 1=lock 2=condition 3=address 4=synchronization object
    int wkind, woke; uint64_t waddr, wkey; uint32_t wtag; int64_t wres;
    _Atomic int sleeping;      // inside SleepThread's timed sleep (not runnable; used by dm_yield_to_core_peers)
    int yield_pending;         // this caller woke a higher-priority thread pinned to its core: hand off before returning to guest code
    _Atomic uint64_t hand_epoch;   // this thread's current handoff: threads it makes runnable belong to it until its next thread SVC returns (svc_thread)
    struct thr *start_by; uint64_t start_epoch;   // the lower-priority thread on this core whose StartThread holds for this thread, and that handoff (dm_thread_service_request)
    struct { struct thr *by; uint64_t epoch; } hand[4]; int nhand;   // the handoffs this thread was made runnable for (its waker's, then those the waker belonged to), until it blocks (note_runnable / hand_leave)
    _Atomic int *host_work;    // points at the thread's dm_host_work (registered when the thread starts)
    int native_wait;          // nesting depth of a blocking native HLE wait (G held)
    int host_owned;            // a guest thread the host created itself (dm_guest_thread_spawn): it waits in host code and is not one of the game's threads
    uint64_t wseq;             // Sequence number of wait registration: at equal priority first come, first woken (same order as the Horizon kernel's KThread wait tree)
    struct thr *next;          // Wait chain
    struct thr *all;           // All-threads chain (for the state dump)
    int last_svc; uint64_t last_lr;
    int closed;                // Handle closed: the object is freed only when this holds together with exited (Horizon: the thread object goes away with the last reference)
    uint64_t nsvc;             // SVC count (for the state dump)
    uint64_t nyield, nyield_seen, nbackoff, nbackoff_seen;   // Yields (SleepThread 0/-1/-2) and those the back-off turned into short sleeps, with both counts at the last power report (dm_yield_top)
    uint64_t nspin, nspin_seen, spin_site; const char *spin_mod;   // Spin wait passes (dm_spin_wait; those that yield count in nyield too) and where the last one was
    uint64_t srun_svc, srun_t0, spin_ret;     // Current spin wait: nsvc at its passes, when it began, when the last pass returned
    uint64_t cpu_seen_us;                     // CPU time (µs) at the last power report (dm_thread_cpu)
    uint64_t yrun_svc, yrun_t0, yrun_sig, yrun_sig2, poll_ret;   // Current run of yields: nsvc of the last yield, when the run began, and the caller's x19–x28 at the last two yields (a run lasts while no other SVC comes between two yields and those registers match one of the last two, thr_yield); when the last yield or short timed-out wait returned (poll_wait_begin)
    plat_thread_t mport;       // Host thread (to get CPU time, to stop it for a dump)
    _Atomic int qos_pending;   // SetThreadPriority from another thread changed prio: the thread applies the new class at its next SVC (only a thread can set its own QoS)
    uint32_t qos;
    // Pausing (SetThreadActivity, used by IL2CPP's garbage collector to stop the world): pause_req = requested, paused = stopped; when stopped inside an SVC the context comes from the gate frame svc_regs (registered on SVC entry),
    // when stopped in guest code the signal handler saves it into ctx_*; pcv lets the requester wait for "stopped" and the paused thread wait for "resume"
    _Atomic int pause_req; int paused;
    int world;                 // PEANUTS: this pause_req was set by dm_guest_stop_all (the companion runtime's stop of every game thread), not by the game's SetThreadActivity; under G
    uint64_t nat_sp;           // PEANUTS: a stack address of this thread at its entry into the outermost native HLE wait (dm_thread_native_wait): dm_guest_stopped_in scans its stack from there; under G
    uint64_t *_Atomic svc_regs; uint64_t svc_pc, svc_x18;   // svc_x18: the guest's x18 at SVC entry (its thread slot; the gate frame holds the Apple platform register)
    // SVC exit without G: bit 0 = inside an SVC, bit 1 = a pause was requested. The exit clears bit 0 with one compare-and-swap when bit 1 is clear, and takes G only otherwise;
    // the requester sets bit 1 and treats the thread as stopped only if bit 0 was set, so a thread it counts as stopped in an SVC cannot leave the SVC without G (svc_regs stays valid for GetThreadContext3)
    _Atomic int svc_state;
    const uint32_t *whs; int whn;   // WaitSynchronization's handle array (guest memory, valid while the thread waits there): a signal wakes only waiters that hold the signalled object
    int ctx_ok; uint64_t ctx_x[29], ctx_fp, ctx_lr, ctx_sp, ctx_pc; uint32_t ctx_pstate, ctx_fpcr, ctx_fpsr; __uint128_t ctx_v[32];
    pthread_cond_t pcv;
    uint32_t woke_by;          // the guest thread whose wake() ended the current wait (its handle; 0 = a host thread or a timeout)
    _Atomic int sig_pend;      // SEASONS RDR: DM_RDR_SIG_DEFER signals owed to this thread's cv after the waker lets G go (thr_free waits for 0)
    struct thr *qnext, *qprev; int qb;   // SEASONS RDR: DM_RDR_WAITQ bucket links (qb = bucket + 1 while indexed, 0 not); under G
    uint64_t gw_ns, gw_max_ns; uint32_t gw_max_by; int gw_max_kind;
    uint64_t gsl_ns, gnat_ns, gnat_t0;   // time in SleepThread's sleeps and in native HLE waits (dm_thread_native_wait) since the last dm_guest_wait_take   // time blocked in guest waits since the last dm_guest_wait_take, and the longest one (who ended it, its kind)
    // PEANUTS begin: for the state dump of a frozen game (svc_thread_dump), nothing here decides anything. w_t0 / w_ns: when the current guest wait began and its timeout
    // (block); w_dur: how long the last one lasted; held_by: the thread this one's same-core handoff is waiting for (dm_yield_to_core_peers); nmade: threads this one's
    // SVCs woke or moved to a mutex's queue (wake, lock_acquire_for); hist: its last synchronisation SVCs (svc_thread), written by the thread itself
    uint64_t w_t0, w_dur; int64_t w_ns; uint32_t held_by, nmade;
    struct { uint64_t t, a0, a1, dur; uint32_t res, by; uint16_t svc, n; } hist[8]; unsigned nhist;
    // PEANUTS end
    // SEASONS RDR: [rdr-sync], DM_RDR_LOCK_SPIN, DM_RDR_COND_SIGNAL (below "Guest synchronisation counters"). in_cv: inside pthread_cond_wait on cv now (under G);
    // spin_ns: this thread's current spin before it sleeps in a lock or condition wait; wake_ns: when wake() ended its wait (DM_RDR_TELEMETRY_FULL); slept: its SVC slept
    int in_cv, slept; uint32_t spin_ns; uint64_t wake_ns;
    uint32_t spin_ns_cv;   // SEASONS RDR (SZNSxAtlas I): DM_RDR_LOCK_SPIN_KIND: the condition waits' own spin (spin_ns then is the lock waits')
    // SEASONS RDR (SZNSxAtlas K): DM_RDR_WAIT_DIRECT (block_direct). wtok: the completion token, the generation of the last grant published to this thread (stored with
    // release by the granting thread after it let G go; the waiter resumes only on an acquire-load equal to its own wait's generation); wgen: this thread's wait
    // generation (under G); dparked: in a direct wait now (under G); pub_gen / pub_next: a committed grant awaiting publication on the granter's list (under G)
    uint32_t wtok; uint32_t wgen, pub_gen; int dparked; struct thr *pub_next;   // (wtok: only through __atomic builtins)
} thr_t;
static thr_t *g_all;
extern __thread _Atomic int dm_host_work;   // declared in hle.h too; defined in hle_nvn.c
static _Atomic uint64_t g_preempt_n, g_preempt_ns;   // same-core handoffs: count and total wait (svc_thread)
static int g_core_preempt;   // also check already-runnable peers after every thread SVC (profile / DM_PREEMPT)

static pthread_mutex_t G = PTHREAD_MUTEX_INITIALIZER;
// ---------- SEASONS RDR: guest synchronisation counters and fast paths ----------
// [rdr-sync] (DM_RDR_TELEMETRY=1; counters only): per frame, every 300 frames, the guest's thread and synchronisation SVCs by kind, how many of them slept on the host
// (a pthread_cond_wait on the thread's condition variable: a futex wait), how often taking the global lock G was contended (a futex wait in pthread_mutex_lock, counted
// by a trylock first), how many condition signals went to a thread really asleep and how many to one that was not (a futex wake for nothing: bionic's
// pthread_cond_signal always calls the kernel), the lock and condition outcomes (ArbitrateLock answered at once or waited, ArbitrateUnlock with no waiter or handed
// over, a signalled waiter that got its lock at once or was moved to the lock's queue because it was taken: the condition-to-lock convoy), the host thread state changes
// to sleeping (condition waits and nanosleeps), and the guest call sites (the SVC's return address: module+offset with the nearest symbol) that make the most calls.
// DM_RDR_TELEMETRY_FULL=1 adds the average time per call by kind and the wake-up latency (wake() to the woken thread running again under G).
// DM_RDR_LOCK_SPIN=1 (read once, default 0): a thread about to sleep in a lock wait (ArbitrateLock) or a condition wait (WaitProcessWideKeyAtomic), already linked in the
// wait list in the same place and order, lets G go and spins on its own woke flag for a short adaptive time (2-40 us, the processor's yield hint, no sched_yield),
// then takes G back and sleeps as before if it was not woken. To the guest this is a wait that returned from pthread_cond_wait early: the waiter's registration,
// priority order, the lock handoff and the wake result are the same; only how the host thread waits differs. A wake that finds the thread spinning makes no futex
// call. DM_RDR_COND_SIGNAL=1 (read once, default 0): wake() calls pthread_cond_signal only when the woken thread is inside pthread_cond_wait (in_cv, set and cleared
// under G around it); a thread that is not there holds or waits for G and reads woke before it could sleep, so the signal had nothing to do.
// DM_RDR_SYNC_VERIFY=1 (read once, default 0, a debug mode): after each lock and condition SVC checks under G that every waiter in the wait list is a real wait and is
// listed once, that a lock with waiters linked has its waiters bit set and another owner, and that a condition key with waiters linked is not 0; logs a mismatch
static int g_rs_tel, g_rs_full, g_rs_spin, g_rs_csig, g_rs_verify, g_rs_sigdefer, g_waitq, g_rs_fast;
static int g_rs_spin_kind, g_gspin;   // SEASONS RDR (SZNSxAtlas I): DM_RDR_LOCK_SPIN_KIND, DM_RDR_G_SPIN (tries before G's kernel wait)
// SEASONS RDR [engine] (SZNSxAtlas K): DM_RDR_SYNC_ATTR=1 (read once, default 0): attribution of the guest sync layer's host costs that keeps the lock policy in force.
// DM_RDR_TELEMETRY's counting lock (g_lock_count) replaces DM_RDR_G_SPIN's tries with trylock + lock, so its "G contended" cannot judge G_SPIN; this mode takes G the
// way the policy does (a first trylock, then G_SPIN's tries if on, then the kernel wait) and counts which of the three got it, separately for the re-take of G after
// a woken spin (block_wait: the cost Phase K's direct wait would remove). It also sorts every block() by outcome and length (lock / condition / other waits: ended
// in the spin, slept under 20 us, 20-100 us, 0.1-1 ms, longer, timed out) and times wake() to the woken thread holding G again. One [rdr-syncattr] line every 300
// frames (dm_rdr_sync_attr_report, hle_nvn.c power_line). Off: nothing of it runs (one predictable branch in G_LOCK)
static int g_sattr;
static int g_pick_once;   // SEASONS RDR (SZNSxAtlas K): DM_RDR_PICK_ONCE (pick_more)
static int g_direct;      // SEASONS RDR (SZNSxAtlas K): DM_RDR_WAIT_DIRECT (block_direct)
enum { SA_G_FAST, SA_G_SPIN, SA_G_KERNEL, SA_RE_FAST, SA_RE_SPIN, SA_RE_KERNEL, SA_N0 };
enum { SA_OUT_SPIN, SA_OUT_20, SA_OUT_100, SA_OUT_1M, SA_OUT_LONG, SA_OUT_TMO, SA_OUTS };
enum { SA_LAT_20, SA_LAT_100, SA_LAT_LONG, SA_LATS };
static _Atomic uint64_t sa_g[SA_N0], sa_out[3][SA_OUTS], sa_lat[SA_LATS], sa_lat_ns;
static __thread int t_sa_rewake;   // the next G_LOCK is block_wait's re-take after a wake
// SEASONS RDR: DM_LONGFRAME (read once in rs_init, on unless "0", as hle_nvn.c lf_on): with the long-frame log off nobody takes dm_guest_wait_take, so the sleep and
// native-wait clock reads that only feed it are skipped. The native wait nesting, the block() timing (the state dump's and the SVC history's) and the waits stay as they are
static int g_lf_diag = 1;
enum { RS_N = 0x80 };
static _Atomic uint64_t rs_n[RS_N], rs_ns[RS_N], rs_sleep[RS_N], rs_gcont[RS_N], rs_other;
static _Atomic uint64_t rs_lock_now, rs_lock_wait, rs_unl_free, rs_unl_hand, rs_cv_direct, rs_cv_requeue, rs_sig_asleep, rs_sig_awake, rs_sig_skip;
static _Atomic uint64_t rs_lat_ns, rs_lat_n, rs_lat_max, rs_spin_ok, rs_spin_fail, rs_spin_tns, rs_cvsleep, rs_nsleep;   // (rs_vbad: by pick)
static __thread int t_rs_svc;
static void rs_init(void) {
    const char *e;
    e = getenv("DM_LONGFRAME"); g_lf_diag = !(e && !strcmp(e, "0"));   // SEASONS RDR (g_lf_diag)
    e = getenv("DM_RDR_TELEMETRY"); g_rs_tel = e && !strcmp(e, "1");
    e = getenv("DM_RDR_TELEMETRY_FULL"); g_rs_full = g_rs_tel && e && atoi(e) != 0;
    e = getenv("DM_RDR_LOCK_SPIN"); g_rs_spin = e && atoi(e) != 0;
    e = getenv("DM_RDR_COND_SIGNAL"); g_rs_csig = e && atoi(e) != 0;
    e = getenv("DM_RDR_SYNC_VERIFY"); g_rs_verify = e && atoi(e) != 0;
    e = getenv("DM_RDR_SIG_DEFER"); g_rs_sigdefer = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas): sig_defer below
    e = getenv("DM_RDR_SYNC_FAST"); g_rs_fast = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas): ArbitrateLock answered without G (case 0x1A)
    e = getenv("DM_RDR_LOCK_SPIN_KIND"); g_rs_spin_kind = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas I): block_wait
    e = getenv("DM_RDR_PICK_ONCE"); g_pick_once = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas K): pick_more
    if (g_pick_once) LOG("[rdr-sync] DM_RDR_PICK_ONCE: the lock handoff and the condition signal find their waiter and whether another waits in one walk");
#ifdef DM_WAIT_DIRECT_OK
    e = getenv("DM_RDR_WAIT_DIRECT"); g_direct = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas K): block_direct
#ifdef DM_TEST_HOOKS
    { const char *f = getenv("DM_TEST_FUTEX_FAULT"); g_futex_fault = !f ? 0 : !strcmp(f, "probe") ? 1 : !strcmp(f, "wait") ? 2 : !strcmp(f, "wake") ? 3 : 0; }
#endif
    if (g_direct) { char why[160] = ""; if (!futex_probe(why, sizeof why)) { g_direct = 0; LOG("[RED] [rdr-sync] DM_RDR_WAIT_DIRECT: the futex check failed (%s): the usual condition-variable waits", why); } }
    if (g_direct) LOG("[rdr-sync] DM_RDR_WAIT_DIRECT: lock and condition waits park on a per-thread futex token published after the granter lets G go; a woken waiter resumes without taking G");
#else
    e = getenv("DM_RDR_WAIT_DIRECT"); if (e && atoi(e)) LOG("[RED] [rdr-sync] DM_RDR_WAIT_DIRECT: no futex on this platform: the usual waits");
#endif
    e = getenv("DM_RDR_SYNC_ATTR"); g_sattr = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas K): g_lock_attr, [rdr-syncattr]
    if (g_sattr) LOG("[rdr-syncattr] DM_RDR_SYNC_ATTR: G acquisitions, block outcomes and wake latency counted with the lock policy kept%s", g_rs_tel ? " ([RED] DM_RDR_TELEMETRY's counting lock takes precedence: G_SPIN is not in force)" : "");
    e = getenv("DM_RDR_G_SPIN"); g_gspin = e && atoi(e) > 0 ? (atoi(e) == 1 ? 40 : (atoi(e) > 1000 ? 1000 : atoi(e))) : 0;   // SEASONS RDR (SZNSxAtlas I): g_lock_spin
    if (g_rs_spin_kind && g_rs_spin) LOG("[rdr-sync] DM_RDR_LOCK_SPIN_KIND: lock and condition waits adapt their spin separately");
    if (g_gspin) LOG("[rdr-sync] DM_RDR_G_SPIN: up to %d tries for the global lock before its kernel wait", g_gspin);
    e = getenv("DM_RDR_WAITQ"); g_waitq = e && atoi(e) != 0;   // SEASONS RDR (SZNSxAtlas): the wait index (wq_*); read before any guest thread waits
    if (g_waitq) LOG("[rdr-sync] DM_RDR_WAITQ: waiters looked up by address in 512 buckets%s", g_rs_verify ? " (checked against the full list: DM_RDR_SYNC_VERIFY)" : "");
    if (g_rs_sigdefer) LOG("[rdr-sync] DM_RDR_SIG_DEFER: the lock and condition SVCs wake a sleeping waiter after letting the global lock go");
    if (g_rs_spin || g_rs_csig || g_rs_verify) LOG("[rdr-sync] on:%s%s%s", g_rs_spin ? " DM_RDR_LOCK_SPIN (spin 2-40 us before a lock or condition sleep)" : "",
                                                   g_rs_csig ? " DM_RDR_COND_SIGNAL (signal only threads asleep)" : "", g_rs_verify ? " DM_RDR_SYNC_VERIFY (state checked after each lock op)" : "");
}
static void g_lock_count(void) {   // G with its contention counted (a trylock that fails means pthread_mutex_lock will wait in the kernel)
    if (pthread_mutex_trylock(&G)) { int s = t_rs_svc; atomic_fetch_add_explicit(&rs_gcont[s > 0 && s < RS_N ? s : 0], 1, memory_order_relaxed); pthread_mutex_lock(&G); }
}
// SEASONS RDR [engine] (SZNSxAtlas I): DM_RDR_G_SPIN. G is held about a microsecond, but a contended pthread_mutex_lock sleeps in the kernel at once and the holder's
// unlock then makes a FUTEX_WAKE: two syscalls and a context switch each way (~50 a frame in RDR's job convoy, [rdr-sync] "G contended"). A few trylocks with the
// processor's spin hint first (40 by default, about 1-2 us) take G as soon as it is let go; past them the plain lock as before. Nothing the guest sees changes: G only
// orders the host's own bookkeeping
static void g_lock_spin(void) {
    for (int i = 0; i < g_gspin; i++) {
        if (!pthread_mutex_trylock(&G)) return;
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ volatile("yield");
#endif
    }
    pthread_mutex_lock(&G);
}
// SEASONS RDR (SZNSxAtlas K): DM_RDR_SYNC_ATTR: the same policy as the plain / G_SPIN paths (a trylock first is what both do), counted by which step took G
#define SA_ADD(x) atomic_fetch_add_explicit(&(x), 1, memory_order_relaxed)
static void g_lock_attr(void) {
    int re = t_sa_rewake; t_sa_rewake = 0;
    if (!pthread_mutex_trylock(&G)) { SA_ADD(sa_g[re ? SA_RE_FAST : SA_G_FAST]); return; }
    for (int i = 1; i < g_gspin; i++) {
#if defined(__x86_64__)
        __builtin_ia32_pause();
#elif defined(__aarch64__)
        __asm__ volatile("yield");
#endif
        if (!pthread_mutex_trylock(&G)) { SA_ADD(sa_g[re ? SA_RE_SPIN : SA_G_SPIN]); return; }
    }
    pthread_mutex_lock(&G); SA_ADD(sa_g[re ? SA_RE_KERNEL : SA_G_KERNEL]);
}
#define G_LOCK() do { if (g_rs_tel) g_lock_count(); else if (g_sattr) g_lock_attr(); else if (g_gspin) g_lock_spin(); else pthread_mutex_lock(&G); } while (0)
#define RS_ADD(x) atomic_fetch_add_explicit(&(x), 1, memory_order_relaxed)
// Call sites: the SVC number and the guest return address, counted in a table filled without a lock (a full table drops new sites)
enum { RS_SITES = 2048 };
static _Atomic uint64_t rs_site_k[RS_SITES], rs_site_n[RS_SITES], rs_site_s[RS_SITES];
static void rs_site(int num, uint64_t lr, int slept) {
    uint64_t k = ((uint64_t)num << 56) ^ (lr & 0x00ffffffffffffffull); if (!k) return;
    for (unsigned i = (unsigned)((k * 0x9e3779b97f4a7c15ull) >> 53) & (RS_SITES - 1), n = 0; n < 64; n++, i = (i + 1) & (RS_SITES - 1)) {
        uint64_t c = atomic_load_explicit(&rs_site_k[i], memory_order_relaxed);
        if (!c && atomic_compare_exchange_strong(&rs_site_k[i], &c, k)) c = k;
        if (c == k) { RS_ADD(rs_site_n[i]); if (slept) RS_ADD(rs_site_s[i]); return; }
    }
}
#define MAX_H 4096
static struct { int type; void *obj; } g_h[MAX_H];
static pthread_key_t g_keythr;
static uint64_t g_next_id = 0x51;
static thr_t *g_wait;          // All waiting threads (lock / condition / address / synchronization)

static uint32_t h_new(int type, void *obj) {     // Caller holds G
    for (int i = 1; i < MAX_H; i++) if (!g_h[i].type) { g_h[i].type = type; g_h[i].obj = obj; return 0x1000 + i; }
    die("handle table full");
}
static void *h_peek(uint32_t h, int type) {      // Lookup only, no report
    if (h == H_CUR_THREAD && type == O_THREAD) return pthread_getspecific(g_keythr);
    unsigned i = h - 0x1000;
    if (i == 0 || i >= MAX_H || g_h[i].type != type) return NULL;
    return g_h[i].obj;
}
static void *h_get(uint32_t h, int type) {       // Reports if not found (a wrong handle is a real error)
    void *o = h_peek(h, type);
    if (!o) LOG("invalid handle %#x (wanted type %d)", h, type);
    return o;
}
static thr_t *cur(void) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) die("thread SVC called from a non-guest thread");
    return t;
}
// PEANUTS begin: a resource the SDK leaves to Horizon's cores to keep apart (hle_fontll.c's font engines, docs/reference/threads.md "Two threads of one core in a
//   font engine"): dm_core_excl_held says the calling thread holds one, dm_core_excl_release gives back what it holds. A thread blocks at its SVCs and in native HLE
//   waits (thr_svc_enter, dm_thread_native_wait), and on Horizon its core then runs another thread
__thread int dm_core_excl_held;
void (*dm_core_excl_release)(void);
uint64_t dm_thread_id_self(void) { thr_t *t = pthread_getspecific(g_keythr); return t ? t->id : 0; }
// PEANUTS end
// Horizon's per-core priority ordering: a woken higher-priority thread pinned to
// the caller's core runs until it blocks before the signalling thread continues.
// See docs/reference/threads.md, "Same-core wake handoffs", for the movie lifetime failure this prevents.
// svc_thread calls it after waking such a thread. Wait for guest blocking, not a host dispatch snapshot or a wall-clock deadline: neither establishes that the work has finished.
void dm_thread_mark_host(void) { thr_t *t = pthread_getspecific(g_keythr); if (t) t->host_owned = 1; }
// Holding G. wake() clears wkind before the pthread resumes; it must already count as runnable in that window, even if Mach still reports WAITING / STOPPED.
// Explicit host GPU work and contended native codec locks do not occupy a guest core. Ordinary host dispatch delays and HLE calls do, until a guest wait / sleep / exit or a service request (dm_thread_service_request) says otherwise.
static int thr_runnable(const thr_t *t) {
    // PEANUTS: a thread held by a stop of all threads (world, dm_guest_stop_all) still counts as runnable: it has not blocked, and its waker is stopped with it. Counted
    // as blocked (as a thread the game itself paused is, rightly: Horizon does not schedule it), the waker of a same-core handoff found it "not runnable" during the stop,
    // ended the handoff, and after the resume ran game code beside the higher-priority thread it had woken (t_peanuts_syncstress.c, part 1, case 3)
    return !t->wkind && !t->sleeping && !t->native_wait && !(t->pause_req && !t->world) && !(t->host_work && *t->host_work);
}
// Holding G. Whether t was made runnable for self's current handoff (by self, or by a thread that was) and has not blocked since
static int thr_in_handoff(const thr_t *t, const thr_t *self) {
    for (int i = 0; i < t->nhand; i++) if (t->hand[i].by == self && t->hand[i].epoch == self->hand_epoch) return 1;
    return 0;
}
// Holding G. t blocked (a guest wait, a timed sleep, YieldToAnyThread): it gave its core back, so it no longer holds the threads whose handoff made it runnable
static void hand_leave(thr_t *t) { t->nhand = 0; t->start_by = NULL; }
// Connecting to a service takes the caller a few round trips, and threads it started on other cores run meanwhile. Mario Tennis Fever's boot stub builds its last decoder thread's arguments on its stack
// (main+0x97c), starts that thread and calls nn::ro::Initialize, then reuses the same stack slots for a string (main+0xa04): on Horizon the thread has read them long before. The host's Initialize
// returned at once, and the pthread started too late and read null (main+0x1dc0, once in a dozen boots on the Mac; nxnative b6dbb851). So this waits until the threads started so far have been
// dispatched into guest code, then for a round trip. As in dm_thread_service_request, it models a time; the bound is for a thread the host cannot run
#define SERVICE_CONNECT_WAIT_NS 50000000
void dm_thread_service_connect(void) {
    uint64_t end = now_ns() + SERVICE_CONNECT_WAIT_NS;
    for (;;) {
        int waiting = 0;
        G_LOCK();
        for (thr_t *t = g_all; t; t = t->all) if (t->started && !t->entered && !t->exited && !t->host_owned) waiting = 1;
        pthread_mutex_unlock(&G);
        if (!waiting || now_ns() >= end) break;
        usleep(50);
    }
    usleep(200);
}
// A file system call is a request to fsp-srv on Horizon: svcSendSyncRequest blocks the caller until the service replies, and a lower-priority thread of its core runs meanwhile (ported from nxnative 411223c6).
// The host answers in the caller's own thread, so without this the caller never gives up its core and its waker stays held until it blocks or exits. Digimon Story Cyber Sleuth's
// save manager (main+0x16cdf0 and its neighbours) sets its busy flag after StartThread returns, and its priority-38 worker clears it last thing: on Horizon the worker's first request lets
// the priority-44 main thread set the flag long before the worker ends. Held until the worker exited, main set the flag afterwards, for good, and every later slot read was refused.
// The first request of a started thread also waits until its starter is back in guest code, then for about a service round trip; only that time gives this order on Horizon
// too. The wait is bounded: the starter may itself wait for a peer that needs this thread, and it is no error for this thread to go first
#define SERVICE_START_WAIT_NS 5000000
#define SERVICE_ROUND_TRIP_NS 200000
void dm_thread_service_request(void) {
    thr_t *me = pthread_getspecific(g_keythr);
    if (!me) return;
    G_LOCK();
    if (!me->nhand) { pthread_mutex_unlock(&G); return; }
    thr_t *by = me->start_by; uint64_t epoch = me->start_epoch;
    hand_leave(me);
    me->start_by = by;   // thr_free clears it if the starter goes away during the wait
    me->native_wait++;   // not runnable meanwhile: with core_preempt the starter waits for every runnable peer of its core, not only for this handoff
    uint64_t t0 = by ? now_ns() : 0; int back = 0;
    while (me->start_by && now_ns() - t0 < SERVICE_START_WAIT_NS) {
        if (atomic_load(&me->start_by->hand_epoch) != epoch) { back = 1; break; }
        pthread_mutex_unlock(&G);
        { struct timespec ts = {0, 50000}; nanosleep(&ts, 0); }
        G_LOCK();
    }
    me->start_by = NULL; me->native_wait--;
    pthread_mutex_unlock(&G);
    if (back) { struct timespec ts = {0, SERVICE_ROUND_TRIP_NS}; nanosleep(&ts, 0); }
}
// A native HLE condition wait is a guest blocking boundary, like a kernel wait.
// Called with the HLE's condition mutex held: the waiter cannot miss a signal
// between publishing its blocked state and pthread_cond_wait releasing that
// mutex. On return it is runnable before it goes back to guest code.
void dm_thread_native_wait(int entering) {
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t) return;
    if (entering && dm_core_excl_held && dm_core_excl_release) dm_core_excl_release();   // PEANUTS: it blocks (dm_core_excl_held above); before G, which the release does not take
    G_LOCK();
    // PEANUTS: where this thread's stack is while it waits (dm_guest_stopped_in), noted inside the entering branch. As a statement of its own between the two branches it
    // took the else below for itself: a wait entered inside another counted down instead of up, and the outer wait's end died on "unbalanced native HLE wait"
    if (entering) { if (!t->native_wait++ && g_lf_diag) t->gnat_t0 = now_ns(); hand_leave(t);   // SEASONS RDR: timed only for the long-frame log (g_lf_diag)
        if (t->native_wait == 1) t->nat_sp = (uint64_t)(uintptr_t)__builtin_frame_address(0); }
    else { if (!t->native_wait) die("unbalanced native HLE wait"); if (!--t->native_wait && g_lf_diag) t->gnat_ns += now_ns() - t->gnat_t0; }
    pthread_mutex_unlock(&G);
}

// The peers a handoff waits for are the ones it made runnable, not every runnable higher-priority thread of the core. The host runs a
// lower-priority thread beside busy higher-priority threads of its core all the time (it has no per-core scheduler; core_preempt aside),
// and waiting for those threads at a wake had no bound: Tears of the Kingdom's BootupBackgroundWorkThread (priority 58) waited at each
// wake for its core's busy loaders and workers (issue #247: black screen, no texture loaded), and Donkey Kong Country: Tropical Freeze's
// priority-58 job thread for threads that poll with short sleeps (issue #259). all = 1 (core_preempt): every runnable higher-priority peer
// A caller whose affinity mask allows another core does not wait: Horizon's scheduler moves a preempted thread to another core of its mask that runs nothing of higher
// priority (Mesosphere's KScheduler migrates suggested threads), and the host never counts peers the wake did not make runnable as busy. Batman: Arkham Knight's job workers
// (priority 43, mask 0x5) finish a job and signal the main thread (priority 29, core 0), which then spin-waits for the next two jobs it hands them; waiting for it to block
// left both workers in this loop for good, and the game stopped presenting as New Story loaded
int dm_yield_to_core_peers(int all) {
    thr_t *self = pthread_getspecific(g_keythr); if (!self) return 0;
    uint64_t bit = 1ull << (self->core & 63); int waited = 0;
    if (self->mask & ~bit) return 0;
    for (;;) {
        int busy = 0;
        G_LOCK();
        for (thr_t *t = g_all; t && !busy; t = t->all)
            if (t != self && t->started && !t->exited && !t->host_owned && t->mask == bit && t->prio < self->prio && thr_runnable(t) && (all || thr_in_handoff(t, self))) { busy = 1; self->held_by = t->handle; }   // PEANUTS: held_by, for the state dump
        if (!busy) self->held_by = 0;   // PEANUTS
        pthread_mutex_unlock(&G);
        if (!busy) return waited;
        { struct timespec ts = {0, 50000}; nanosleep(&ts, 0); } waited = 1;
    }
}
// Take a host lock that an HLE call holds while it runs guest code. A guest thread waiting for it is in a native HLE wait (dm_thread_native_wait), blocked as it would be
// on the guest-visible lock the SDK's own code uses there, so it does not hold a same-core handoff: Kirby and the Forgotten Land's guide movies froze the game when the movie decoder's decode lock was held across the
// "input available" SignalEvent, the signal woke the priority-44 movie threads of core 0, and the signaller (a priority-46 job worker) waited for its woken input thread,
// which was itself waiting for that lock (hle_movie.c md_pump)
void dm_host_lock(pthread_mutex_t *m) {
    if (!pthread_mutex_trylock(m)) return;
    dm_thread_native_wait(1);
    pthread_mutex_lock(m);
    dm_thread_native_wait(0);
}

// ---------- Wait primitives (called holding G) ----------
// SEASONS RDR [engine] (SZNSxAtlas): DM_RDR_WAITQ=1 (read once, default 0). Every waiter stays in g_wait (the state dump, the clock and pause paths walk it), and
// is also indexed by what it waits on, as the kernel's futex hash buckets index waiters by key: lock waits (kind 1) by address, condition waits (2) by key,
// address waits (3) by address, WaitSynchronization (4) in a list of their own. pick(), lock_handoff's "more waiters", SignalProcessWideKey's "any left",
// SignalToAddress's waiter count and wake_sync_waiters then walk one bucket instead of every waiting thread; a bucket holds every waiter of its key (other keys
// that hash there are skipped by the same match), so they choose exactly as before (priority, then the order they began waiting). The index changes only where
// g_wait does or a waiter changes what it waits on, all under G: block (in), wait_unlink (out), lock_acquire_for (a condition waiter becomes a lock waiter).
// With DM_RDR_SYNC_VERIFY=1 pick() also runs the full scan and logs any difference, and rs_verify checks every listed waiter sits in its own bucket
enum { WQ_N = 512 };
static thr_t *g_wq[WQ_N];
static inline uint64_t wq_key(const thr_t *t) { return t->wkind == 2 ? t->wkey : t->wkind == 4 ? 0 : t->waddr; }
static inline unsigned wq_hash(int kind, uint64_t key) { uint64_t h = (key ^ (key >> 29) ^ ((uint64_t)kind << 56)) * 0x9E3779B97F4A7C15ull; return (unsigned)(h >> 55) & (WQ_N - 1); }
static void wq_in(thr_t *t) {
    if (!g_waitq || t->wkind < 1 || t->wkind > 4) return;
    unsigned b = wq_hash(t->wkind, wq_key(t));
    t->qprev = NULL; t->qnext = g_wq[b]; if (g_wq[b]) g_wq[b]->qprev = t; g_wq[b] = t; t->qb = (int)b + 1;
}
static void wq_out(thr_t *t) {
    if (!t->qb) return;
    unsigned b = (unsigned)t->qb - 1;
    if (t->qprev) t->qprev->qnext = t->qnext; else g_wq[b] = t->qnext;
    if (t->qnext) t->qnext->qprev = t->qprev;
    t->qnext = t->qprev = NULL; t->qb = 0;
}
static inline thr_t *wq_first(int kind, uint64_t key) { return g_wq[wq_hash(kind, key)]; }   // walk with ->qnext, matching kind and key
static inline int wq_match(const thr_t *t, int kind, uint64_t key) { return t->wkind == kind && (kind == 2 ? t->wkey : t->waddr) == key; }
static void wait_unlink(thr_t *t) {
    wq_out(t);   // SEASONS RDR: DM_RDR_WAITQ
    for (thr_t **p = &g_wait; *p; p = &(*p)->next) if (*p == t) { *p = t->next; break; }
    t->next = NULL;
}
// Pick a waiter in kernel order: numerically lower priority first, at equal priority the earlier registered first (holding G). kind 1 matches by lock address, 2 by condition key, 3 by address
static uint64_t g_wseq;
static thr_t *pick_all(int kind, uint64_t a) {   // (the full scan: the path without DM_RDR_WAITQ, and its check)
    thr_t *b = NULL;
    for (thr_t *t = g_wait; t; t = t->next) {
        if (t->wkind != kind || (kind == 2 ? t->wkey : t->waddr) != a) continue;
        if (!b || t->prio < b->prio || (t->prio == b->prio && t->wseq < b->wseq)) b = t;
    }
    return b;
}
static _Atomic uint64_t rs_vbad;
// SEASONS RDR [engine] (SZNSxAtlas K): DM_RDR_PICK_ONCE=1 (read once, default 0). lock_handoff picked the waiter, then walked the waiters again to learn whether
// another waits on the same lock (the waiters bit it writes); SignalProcessWideKey picked waiter after waiter, then walked again for a waiter left on the key (the key
// word it clears). pick_more makes the same choice as pick (the same order: lower priority number first, then the earlier registered) and tells in the same walk
// whether another matching waiter is there, in both selectors (the full list and DM_RDR_WAITQ's buckets). The lock words, keys and the order are unchanged; with
// DM_RDR_SYNC_VERIFY each answer is checked against the second walk
static thr_t *pick_more(int kind, uint64_t a, int *more) {
    thr_t *b = NULL; int n = 0;
    if (g_waitq) { for (thr_t *t = wq_first(kind, a); t; t = t->qnext) { if (!wq_match(t, kind, a)) continue; n++;
                       if (!b || t->prio < b->prio || (t->prio == b->prio && t->wseq < b->wseq)) b = t; } }
    else for (thr_t *t = g_wait; t; t = t->next) { if (t->wkind != kind || (kind == 2 ? t->wkey : t->waddr) != a) continue; n++;
                       if (!b || t->prio < b->prio || (t->prio == b->prio && t->wseq < b->wseq)) b = t; }
    *more = n > 1;
    return b;
}
static thr_t *pick(int kind, uint64_t a) {
    if (!g_waitq) return pick_all(kind, a);
    thr_t *b = NULL;   // SEASONS RDR: DM_RDR_WAITQ: the same choice among the bucket's waiters of this key
    for (thr_t *t = wq_first(kind, a); t; t = t->qnext) {
        if (!wq_match(t, kind, a)) continue;
        if (!b || t->prio < b->prio || (t->prio == b->prio && t->wseq < b->wseq)) b = t;
    }
    if (g_rs_verify) { thr_t *r = pick_all(kind, a); if (r != b) { uint64_t n = atomic_fetch_add(&rs_vbad, 1); if (n < 16) LOG("[RED] [rdr-sync] DM_RDR_WAITQ: kind %d key %#llx picked %#x, the full scan %#x", kind, (unsigned long long)a, b ? b->handle : 0, r ? r->handle : 0); } }
    return b;
}
// Holding G. Starting a thread makes it runnable just as waking a waiter does;
// neither operation promises that an equal-priority or other-core peer has run.
// t joins the waker's current handoff and those the waker is part of: Metroid Dread's main thread (priority 44) waits for its movie dispatcher (30),
// and for the worker (30) the dispatcher wakes in turn, though the dispatcher's wake of an equal-priority thread is no handoff of its own
static void note_runnable(thr_t *t) {
    thr_t *self = pthread_getspecific(g_keythr);
    t->nhand = 0;
    if (!self || self == t || t->host_owned) return;
    t->hand[t->nhand].by = self; t->hand[t->nhand++].epoch = self->hand_epoch;
    for (int i = 0; i < self->nhand && t->nhand < 4; i++)
        if (self->hand[i].by != t && self->hand[i].by->hand_epoch == self->hand[i].epoch) t->hand[t->nhand++] = self->hand[i];   // only handoffs still in progress
    if (t->prio < self->prio && t->mask == 1ull << (self->core & 63) && !(self->mask & ~t->mask)) self->yield_pending = 1;   // a waker that can run on another core is not held (dm_yield_to_core_peers)
}
// SEASONS RDR [engine] (SZNSxAtlas): DM_RDR_SIG_DEFER=1 (read once, default 0). wake() runs holding G and signalled the waiter's cv at once; a waiter asleep in
// pthread_cond_wait(&t->cv, &G) then woke only to find G still held by the waker and slept again on G's own futex (a second sleep and wake for every hand-off: part of
// [rdr-sync]'s "G contended"). With the switch, inside ArbitrateLock / ArbitrateUnlock / WaitProcessWideKeyAtomic / SignalProcessWideKey (the four hot SVCs, which
// set sig_defer and own their unlock), the signal is queued and sent right after the SVC lets G go (sig_flush); the wake itself (woke, wres, the wait list) is still
// decided under G as before, so a waiter that is not in pthread_cond_wait any more reads woke under G and nothing is lost; a signal that lands after the waiter left
// is a spurious wakeup its wait loop absorbs (it waits again while woke is 0). A waker that goes on to wait itself sends its queue first (block_wait: after letting G go
// for DM_RDR_LOCK_SPIN, else still holding G, as before). sig_pend pins the waiter: thr_free waits until no queued signal can still reach its cv
static __thread thr_t *t_sigq[16]; static __thread int t_nsig, t_sigdefer;
static void sig_flush(void) {   // the queued signals (G held or not)
    for (int i = 0; i < t_nsig; i++) { pthread_cond_signal(&t_sigq[i]->cv); atomic_fetch_sub_explicit(&t_sigq[i]->sig_pend, 1, memory_order_release); }
    t_nsig = 0;
}
// SEASONS RDR [engine] (SZNSxAtlas K): DM_RDR_WAIT_DIRECT's publications. wake() of a direct waiter (block_direct) commits the grant under G as for any waiter (unlinked,
// woke, wres, the lock word written by lock_handoff / lock_acquire_for) and then, instead of a condition-variable signal, pins the waiter (sig_pend: thr_free, which
// holds G, waits for it to drop) and links it on this thread's list (pub_next: intrusive, so a broadcast of any size fits; a waiter is on at most one list, because it
// cannot start another wait before its token arrives). pub_flush runs only after this thread let G go, i.e. after its whole synchronisation transaction: per waiter
// it stores the generation with release (the waiter's permission to resume), wakes the futex (advisory: the waiter re-checks the token after every return) and drops
// the pin last; it never takes G, so it completes while a thread destruction holds G and waits for the pins. t_g_dropped: block_direct returned without G (its caller
// then must not unlock it). Tests: t_peanuts_syncdet.c
static __thread thr_t *t_pub; static __thread int t_g_dropped;
#ifdef DM_TEST_HOOKS
void (*dm_test_pub_before)(thr_t *t, uint32_t gen);   // unit test: between letting G go and publishing (a committed grant not yet published)
void (*dm_test_direct_resumed)(thr_t *t);              // unit test: a direct waiter saw its token and has not left its SVC yet
#endif
#ifdef DM_WAIT_DIRECT_OK
static _Atomic int g_futex_wake_bad;   // a FUTEX_WAKE failed: every direct wait polls its token from now on (block_direct)
static void futex_wake1(uint32_t *a) {   // a failure is logged once; waiters asleep see the token at their next 50 ms re-check, then poll
    if (futex_wake_n(a, 1) < 0) { if (!atomic_exchange(&g_futex_wake_bad, 1)) LOG("[RED] [rdr-sync] DM_RDR_WAIT_DIRECT: FUTEX_WAKE failed (errno %d): direct waits poll their token every 100 us from now on", errno); }
}
#endif
static void pub_flush(void) {
    thr_t *p = t_pub; t_pub = NULL;
    while (p) {
        thr_t *n = p->pub_next; uint32_t g = p->pub_gen;   // read before the token: once published the waiter may resume and be linked anew elsewhere
#ifdef DM_TEST_HOOKS
        if (dm_test_pub_before) dm_test_pub_before(p, g);
#endif
        __atomic_store_n(&p->wtok, g, __ATOMIC_RELEASE);
#if defined(DM_WAIT_DIRECT_OK) && !defined(DM_TEST_DIRECT_MUTANT_NOWAKE)
        futex_wake1(&p->wtok);
#endif
        atomic_fetch_sub_explicit(&p->sig_pend, 1, memory_order_release);   // the pin goes last: p may be freed after this
        p = n;
    }
}
#define SIG_DEFER_BEGIN() (t_sigdefer = g_rs_sigdefer)
#define G_UNLOCK_SIG() do { t_sigdefer = 0; pthread_mutex_unlock(&G); if (t_nsig) sig_flush(); if (t_pub) pub_flush(); } while (0)
// SEASONS RDR (SZNSxAtlas K): after block() in ArbitrateLock / WaitProcessWideKeyAtomic: G is let go unless block_direct already did (t_g_dropped); the verify mode takes it
// back for its check, as it runs under G
#define G_RELEASE_AFTER_BLOCK(VERIFY) do { if (t_g_dropped) { t_g_dropped = 0; t_sigdefer = 0; if (g_rs_verify) { G_LOCK(); VERIFY; G_UNLOCK_SIG(); } else { if (t_nsig) sig_flush(); if (t_pub) pub_flush(); } } \
                                           else { if (g_rs_verify) VERIFY; G_UNLOCK_SIG(); } } while (0)
static void wake(thr_t *t, int64_t res) {
    { thr_t *self = pthread_getspecific(g_keythr); t->woke_by = self ? self->handle : 0; if (self) self->nmade++; }   // PEANUTS: nmade, for the state dump
    wait_unlink(t); t->wkind = 0; t->wres = res; __atomic_store_n(&t->woke, 1, __ATOMIC_RELEASE);   // SEASONS RDR: an atomic store (DM_RDR_LOCK_SPIN reads it without G)
    if (g_rs_full || g_sattr) t->wake_ns = now_ns();   // (SEASONS RDR SZNSxAtlas K: DM_RDR_SYNC_ATTR too)
    if (t->dparked) {   // SEASONS RDR (SZNSxAtlas K): DM_RDR_WAIT_DIRECT: committed here; published by pub_flush once this thread lets G go
        t->dparked = 0; t->pub_gen = t->wgen; atomic_fetch_add_explicit(&t->sig_pend, 1, memory_order_relaxed); t->pub_next = t_pub; t_pub = t;
        if (g_rs_tel) RS_ADD(rs_sig_asleep);
        note_runnable(t);
        return;
    }
    if (t->in_cv) {   // SEASONS RDR: asleep in pthread_cond_wait: the signal is needed (DM_RDR_SIG_DEFER: sent once the SVC lets G go)
        if (t_sigdefer && t_nsig < 16) { atomic_fetch_add_explicit(&t->sig_pend, 1, memory_order_relaxed); t_sigq[t_nsig++] = t; } else pthread_cond_signal(&t->cv);
        if (g_rs_tel) RS_ADD(rs_sig_asleep); }
    else if (g_rs_csig || g_rs_spin) { if (g_rs_tel) RS_ADD(rs_sig_skip); }              // DM_RDR_COND_SIGNAL / DM_RDR_LOCK_SPIN: not asleep, it reads woke before it sleeps
    else { pthread_cond_signal(&t->cv); if (g_rs_tel) RS_ADD(rs_sig_awake); }             // a futex wake with no sleeper (as before)
    note_runnable(t);
}
// PEANUTS begin: a guest wait's timeout runs on the monotonic clock on Android. pthread_cond_timedwait takes its deadline on the wall clock unless the condition
// variable says otherwise, and Android's wall clock is set while a game runs (network time, the user): set back by an hour during a 2 ms TimedWait, the wait's
// timeout came an hour late; to a game that polls with timed waits that is a thread that never wakes (t_peanuts_syncstress.c, part 1, case 5). The thread's wait
// condition variable (cv) is made for CLOCK_MONOTONIC and block_wait takes its deadline there. Apple has no pthread_condattr_setclock: as it was there
#ifdef __ANDROID__
#define WAIT_CLOCK CLOCK_MONOTONIC
static void wait_cv_init(pthread_cond_t *cv) { pthread_condattr_t a; pthread_condattr_init(&a); pthread_condattr_setclock(&a, WAIT_CLOCK); pthread_cond_init(cv, &a); pthread_condattr_destroy(&a); }
#else
#define WAIT_CLOCK CLOCK_REALTIME
static void wait_cv_init(pthread_cond_t *cv) { pthread_cond_init(cv, NULL); }
#endif
// PEANUTS end
// Suspend until woken or timed out (ns<0 infinite, 0 immediate timeout); returns wres or R_TIMEOUT
static int64_t block_wait(thr_t *t, int kind, int64_t ns);
static int64_t block(thr_t *t, int kind, int64_t ns) {
    t->wkind = kind; t->woke = 0; t->next = g_wait; g_wait = t; t->wseq = ++g_wseq; wq_in(t);   // SEASONS RDR: wq_in (DM_RDR_WAITQ)
    if (ns == 0) { wait_unlink(t); t->wkind = 0; return R_TIMEOUT; }
    // The time blocked, for the [longframe] line (dm_guest_wait_take): a frame whose presenting thread stood in a guest wait names the kind and the thread that ended it
    uint64_t t0 = now_ns(); t->woke_by = 0;
    t->w_t0 = t0; t->w_ns = ns;   // PEANUTS: since when and with what timeout, for the state dump
    int64_t r = block_wait(t, kind, ns);
    uint64_t d = now_ns() - t0; t->gw_ns += d;
    if (g_sattr) {   // SEASONS RDR (SZNSxAtlas K): DM_RDR_SYNC_ATTR: the outcome by kind and length
        int k = kind == 1 ? 0 : kind == 2 ? 1 : 2, o = r == R_TIMEOUT ? SA_OUT_TMO : !t->slept ? SA_OUT_SPIN : d < 20000 ? SA_OUT_20 : d < 100000 ? SA_OUT_100 : d < 1000000 ? SA_OUT_1M : SA_OUT_LONG;
        RS_ADD(sa_out[k][o]); }
    t->w_dur += d;   // PEANUTS: for the thread's SVC history (svc_thread)
    if (d > t->gw_max_ns) { t->gw_max_ns = d; t->gw_max_by = t->woke ? t->woke_by : 0; t->gw_max_kind = kind; }
    return r;
}
#ifdef DM_WAIT_DIRECT_OK
// SEASONS RDR [engine] (SZNSxAtlas K): DM_RDR_WAIT_DIRECT=1 (read once, default 0): a lock (kind 1) or condition (kind 2) wait without the deterministic clock, on
// Android / Linux, with DM_PREEMPT off. Entered holding G, already linked by block() in its usual place and order. A new wait generation (never equal to a stale
// token: generations differ from the last published one, and a waiter never starts a wait while a publication to it is pending, so a 32-bit wrap cannot alias), then
// G is let go and this thread's own pending signals and publications are sent (its transaction, e.g. WaitProcessWideKeyAtomic's release of the lock, is complete).
// It spins (DM_RDR_LOCK_SPIN's adaptive budget) and sleeps on the token with an absolute CLOCK_MONOTONIC deadline; every return re-checks the token. A timeout is
// settled under G: no grant committed = unlinked and R_TIMEOUT with G held, as before; a grant committed (woke) but not yet published = it waits, without a deadline,
// for that publication and returns the grant. A woken waiter returns without G (t_g_dropped): the grant, the lock word and wres were all written under the granter's G
static int64_t block_direct(thr_t *t, int kind, int64_t ns) {
    uint32_t gen = t->wgen + 1; if (gen == __atomic_load_n(&t->wtok, __ATOMIC_RELAXED)) gen++;
    t->wgen = gen; t->dparked = 1; t->slept = 0;
    struct timespec dl; int timed = ns > 0;
    if (timed) { clock_gettime(CLOCK_MONOTONIC, &dl); dl.tv_sec += ns / 1000000000; dl.tv_nsec += ns % 1000000000; if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; } }
    t_sigdefer = 0;
    pthread_mutex_unlock(&G);
    if (t_nsig) sig_flush();
    if (t_pub) pub_flush();
    if (g_rs_spin) {   // DM_RDR_LOCK_SPIN's adaptive spin, on the token
        uint32_t *sp = g_rs_spin_kind && kind == 2 ? &t->spin_ns_cv : &t->spin_ns;
        uint64_t lim = *sp ? *sp : 10000; if (timed && (uint64_t)ns < lim) lim = (uint64_t)ns;
        uint64_t s0 = now_ns(), el = 0; int got = 0;
        for (unsigned i = 1;; i++) {
            if (__atomic_load_n(&t->wtok, __ATOMIC_ACQUIRE) == gen) { got = 1; break; }
#if defined(__x86_64__)
            __builtin_ia32_pause();
#elif defined(__aarch64__)
            __asm__ volatile("yield");
#endif
            if (!(i & 15) && (el = now_ns() - s0) >= lim) break;
        }
        el = now_ns() - s0;
        if (got) { *sp = (uint32_t)(lim + lim / 4 + 1000 > 40000 ? 40000 : lim + lim / 4 + 1000); if (g_rs_tel) RS_ADD(rs_spin_ok); }
        else { *sp = (uint32_t)(lim / 2 < 2000 ? 2000 : lim / 2); if (g_rs_tel) RS_ADD(rs_spin_fail); }
        if (g_rs_tel) atomic_fetch_add_explicit(&rs_spin_tns, el, memory_order_relaxed);
    }
    // Each sleep ends at the deadline or after a 50 ms slice, whichever is first, so a lost or failed wake cannot strand the waiter (it re-checks the token);
    // an unexpected futex error turns this wait into 100 us polls of the token with the same deadline (no busy retry, no grant or timeout lost)
    int degraded = 0;
    for (;;) {
        uint32_t v = __atomic_load_n(&t->wtok, __ATOMIC_ACQUIRE);
        if (v == gen) break;
        t->slept = 1; if (g_rs_tel) RS_ADD(rs_cvsleep);
        struct timespec now, sl; clock_gettime(CLOCK_MONOTONIC, &now);
        int at_deadline = timed && (now.tv_sec > dl.tv_sec || (now.tv_sec == dl.tv_sec && now.tv_nsec >= dl.tv_nsec));
        long rc = -1;
        if (at_deadline) errno = ETIMEDOUT;
        else if (degraded || atomic_load_explicit(&g_futex_wake_bad, memory_order_relaxed)) { struct timespec ps = {0, 100000}; nanosleep(&ps, NULL); continue; }
        else {
#ifndef DM_TEST_DIRECT_MUTANT_NOWAKE
            sl = now; sl.tv_nsec += 50000000; if (sl.tv_nsec >= 1000000000) { sl.tv_sec++; sl.tv_nsec -= 1000000000; }
            if (timed && (dl.tv_sec < sl.tv_sec || (dl.tv_sec == sl.tv_sec && dl.tv_nsec < sl.tv_nsec))) sl = dl;
            rc = futex_wait_abs(&t->wtok, v, &sl);
#else
            rc = futex_wait_abs(&t->wtok, v, timed ? &dl : NULL);   // negative control: no slices, so a missing wake strands the waiter
#endif
            if (rc == -1 && errno != EAGAIN && errno != EINTR && errno != ETIMEDOUT) {
                degraded = 1; static _Atomic int said; if (!atomic_exchange(&said, 1)) LOG("[RED] [rdr-sync] DM_RDR_WAIT_DIRECT: FUTEX_WAIT failed (errno %d): this wait polls its token every 100 us", errno);
                continue;
            }
            if (!(rc == -1 && errno == ETIMEDOUT)) continue;
            clock_gettime(CLOCK_MONOTONIC, &now);
            at_deadline = timed && (now.tv_sec > dl.tv_sec || (now.tv_sec == dl.tv_sec && now.tv_nsec >= dl.tv_nsec));
            if (!at_deadline) continue;   // a slice ended: re-check the token
        }
        if (at_deadline && timed) {
            G_LOCK();
#ifndef DM_TEST_DIRECT_MUTANT_TIMEOUT
            if (!t->woke) { wait_unlink(t); t->wkind = 0; t->dparked = 0; return R_TIMEOUT; }   // no grant: G held, as the usual path returns
#else
            if (1) { if (t->wkind) wait_unlink(t); t->wkind = 0; t->dparked = 0; return R_TIMEOUT; }   // negative control: a committed grant dropped at the deadline
#endif
            pthread_mutex_unlock(&G); timed = 0;   // committed, publication on its way: wait for it, no deadline
        }
    }
    if (g_sattr && t->wake_ns) { uint64_t l = now_ns() - t->wake_ns; t->wake_ns = 0; atomic_fetch_add_explicit(&sa_lat_ns, l, memory_order_relaxed);
        RS_ADD(sa_lat[l < 20000 ? SA_LAT_20 : l < 100000 ? SA_LAT_100 : SA_LAT_LONG]); }
#ifdef DM_TEST_HOOKS
    if (dm_test_direct_resumed) dm_test_direct_resumed(t);   // unit test: the token seen, the SVC not yet left (a stop of all threads here)
#endif
    t_g_dropped = 1;
    return t->wres;
}
#endif
static int64_t block_wait(thr_t *t, int kind, int64_t ns) {
    (void)kind;
    hand_leave(t);
#ifdef DM_WAIT_DIRECT_OK
    if (g_direct && (kind == 1 || kind == 2) && !g_core_preempt && !(ns > 0 && dm_detclock_enabled())) return block_direct(t, kind, ns);   // SEASONS RDR (SZNSxAtlas K)
#endif
    // SEASONS RDR (SZNSxAtlas K): grants this thread committed in its SVC (e.g. a timed condition wait under the deterministic clock that handed its lock to a direct
    // waiter) are published before it sleeps here: G let go, published, taken back (the window DM_RDR_LOCK_SPIN also opens while the wait is linked)
    if (t_pub) { pthread_mutex_unlock(&G); if (t_nsig) sig_flush(); pub_flush(); G_LOCK(); }
    struct timespec dl;
    int det_wait = ns > 0 && dm_detclock_enabled();
    uint64_t guest_deadline = det_wait ? guest_ns() + (uint64_t)ns : 0;
    if (ns > 0 && !det_wait) { clock_gettime(WAIT_CLOCK, &dl); dl.tv_sec += ns / 1000000000; dl.tv_nsec += ns % 1000000000;   // PEANUTS: the clock of the thread's cv (WAIT_CLOCK above)
                  if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; } }
    int spin = g_rs_spin && !det_wait && (kind == 1 || kind == 2) && ns != 0 && !t->woke;
    t_sigdefer = 0; if (t_nsig && !spin) sig_flush();   // SEASONS RDR: DM_RDR_SIG_DEFER: this waker waits now: its queue goes first (holding G, as before)
    if (spin) {   // SEASONS RDR: DM_RDR_LOCK_SPIN (above)
        // SEASONS RDR (SZNSxAtlas I): DM_RDR_LOCK_SPIN_KIND: a condition wait (kind 2, often a long sleep that the spin cannot catch) adapts its own budget, so it no
        // longer halves the lock waits' (kind 1, often a short hold) down to the 2 us floor
        uint32_t *sp = g_rs_spin_kind && kind == 2 ? &t->spin_ns_cv : &t->spin_ns;
        uint64_t lim = *sp ? *sp : 10000; if (ns > 0 && (uint64_t)ns < lim) lim = (uint64_t)ns;
        pthread_mutex_unlock(&G);
        if (t_nsig) sig_flush();   // SEASONS RDR: DM_RDR_SIG_DEFER: G let go: the queued signals now
        uint64_t s0 = now_ns(), el = 0;
        for (unsigned i = 1;; i++) {
            if (__atomic_load_n(&t->woke, __ATOMIC_ACQUIRE)) break;
#if defined(__x86_64__)
            __builtin_ia32_pause();       // (host unit tests on x86, which define __aarch64__ to build the Android paths)
#elif defined(__aarch64__)
            __asm__ volatile("yield");   // the processor's spin hint
#endif
            if (!(i & 15) && (el = now_ns() - s0) >= lim) break;
        }
        el = now_ns() - s0;
        if (g_sattr && __atomic_load_n(&t->woke, __ATOMIC_ACQUIRE)) t_sa_rewake = 1;   // SEASONS RDR (SZNSxAtlas K): DM_RDR_SYNC_ATTR: the re-take after a woken spin
        G_LOCK();
        if (t->woke) { *sp = (uint32_t)(lim + lim / 4 + 1000 > 40000 ? 40000 : lim + lim / 4 + 1000); if (g_rs_tel) RS_ADD(rs_spin_ok); }
        else { *sp = (uint32_t)(lim / 2 < 2000 ? 2000 : lim / 2); if (g_rs_tel) RS_ADD(rs_spin_fail); }
        if (g_rs_tel) atomic_fetch_add_explicit(&rs_spin_tns, el, memory_order_relaxed);
    }
    while (!t->woke) {
        int rc;
        if (det_wait) {
            uint64_t now = guest_ns();
            if (now >= guest_deadline) { wait_unlink(t); t->wkind = 0; return R_TIMEOUT; }
            (void)(guest_deadline - now);
            t->in_cv = 1; t->slept = 1; if (g_rs_tel) RS_ADD(rs_cvsleep);   // SEASONS RDR: asleep in pthread_cond_wait from here (G held until it lets G go)
            rc = pthread_cond_wait(&t->cv, &G);
        } else { t->in_cv = 1; t->slept = 1; if (g_rs_tel) RS_ADD(rs_cvsleep);   // SEASONS RDR: (as above)
                 rc = ns > 0 ? pthread_cond_timedwait(&t->cv, &G, &dl) : pthread_cond_wait(&t->cv, &G); }
        t->in_cv = 0;   // SEASONS RDR: (G held again)
        if (g_sattr && !g_rs_full && t->woke && t->wake_ns) {   // SEASONS RDR (SZNSxAtlas K): DM_RDR_SYNC_ATTR: wake() to holding G again (scheduler wake-up + G)
            uint64_t l = now_ns() - t->wake_ns; t->wake_ns = 0; atomic_fetch_add_explicit(&sa_lat_ns, l, memory_order_relaxed);
            RS_ADD(sa_lat[l < 20000 ? SA_LAT_20 : l < 100000 ? SA_LAT_100 : SA_LAT_LONG]); }
        if (g_rs_full && t->woke && t->wake_ns) { uint64_t l = now_ns() - t->wake_ns; t->wake_ns = 0; atomic_fetch_add_explicit(&rs_lat_ns, l, memory_order_relaxed); RS_ADD(rs_lat_n);
            uint64_t m = atomic_load_explicit(&rs_lat_max, memory_order_relaxed); while (l > m && !atomic_compare_exchange_weak(&rs_lat_max, &m, l)) {} }
        if (rc == ETIMEDOUT && !t->woke && (!det_wait || guest_ns() >= guest_deadline)) { wait_unlink(t); t->wkind = 0; return R_TIMEOUT; }
    }
    return t->wres;
}

// ---------- Locks ----------
static inline uint32_t ld32(uint64_t a) { return __atomic_load_n((uint32_t *)a, __ATOMIC_SEQ_CST); }
static inline uint64_t ld64(uint64_t a) { return __atomic_load_n((uint64_t *)a, __ATOMIC_SEQ_CST); }
static inline void st32(uint64_t a, uint32_t v) { __atomic_store_n((uint32_t *)a, v, __ATOMIC_SEQ_CST); }
static inline int cas32(uint64_t a, uint32_t *exp, uint32_t v) { return __atomic_compare_exchange_n((uint32_t *)a, exp, v, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST); }

// Release the lock at addr: hand it to the first thread waiting on it, or clear it to zero (holding G)
static void lock_handoff(uint64_t addr) {
    if (g_pick_once) {   // SEASONS RDR (SZNSxAtlas K): DM_RDR_PICK_ONCE: one walk (pick_more)
        int more = 0; thr_t *w = pick_more(1, addr, &more);
        if (g_rs_verify) { thr_t *r = pick(1, addr); int m2 = 0; if (w) for (thr_t *t = g_wait; t; t = t->next) if (t != w && t->wkind == 1 && t->waddr == addr) { m2 = 1; break; }
            if (r != w || m2 != more) { uint64_t n = atomic_fetch_add(&rs_vbad, 1); if (n < 16) LOG("[RED] [rdr-sync] DM_RDR_PICK_ONCE: lock %#llx picked %#x more %d, the two walks %#x more %d", (unsigned long long)addr, w ? w->handle : 0, more, r ? r->handle : 0, m2); } }
        if (g_rs_tel) { if (w) RS_ADD(rs_unl_hand); else RS_ADD(rs_unl_free); }
        if (!w) { st32(addr, 0); return; }
        st32(addr, w->wtag | (more ? WAITERS_BIT : 0));
        wake(w, 0);
        return;
    }
    thr_t *w = pick(1, addr); int more = 0;
    if (g_rs_tel) { if (w) RS_ADD(rs_unl_hand); else RS_ADD(rs_unl_free); }   // SEASONS RDR: [rdr-sync]
    if (!w) { st32(addr, 0); return; }
    if (g_waitq) { for (thr_t *t = wq_first(1, addr); t; t = t->qnext) if (t != w && wq_match(t, 1, addr)) { more = 1; break; } }   // SEASONS RDR: DM_RDR_WAITQ
    else for (thr_t *t = g_wait; t; t = t->next) if (t != w && t->wkind == 1 && t->waddr == addr) { more = 1; break; }
    st32(addr, w->wtag | (more ? WAITERS_BIT : 0));
    wake(w, 0);
}
// Make t take the lock at addr: if free, it gets it directly and is woken, otherwise set the waiters bit and turn into a lock wait (holding G)
static void lock_acquire_for(thr_t *t, uint64_t addr, uint32_t tag) {
    uint32_t v = ld32(addr);
    for (;;) {
        if (v == 0) { if (cas32(addr, &v, tag)) { if (g_rs_tel) RS_ADD(rs_cv_direct); wake(t, 0); return; } continue; }   // SEASONS RDR: counted
        if (cas32(addr, &v, v | WAITERS_BIT)) break;
    }
    if (g_rs_tel) RS_ADD(rs_cv_requeue);   // SEASONS RDR: the lock was taken: the signalled waiter queues for it (the condition-to-lock convoy)
    wq_out(t); t->wkind = 1; t->waddr = addr; t->wtag = tag; wq_in(t);      // Still in g_wait, changed to a lock wait (SEASONS RDR: and to the lock's bucket, DM_RDR_WAITQ)
    t->wseq = ++g_wseq;                                  // The kernel inserts it anew into the lock owner's wait queue: at equal priority it goes after the existing lock waiters
    { thr_t *self = pthread_getspecific(g_keythr); if (self) self->nmade++; }   // PEANUTS: a waiter moved to the mutex's queue counts for the signaller's SVC history too
}

// ---------- Threads ----------
extern void dm_thread_enter(uint64_t entry, uint64_t arg, uint64_t sp);   // entry.S
uint32_t (*dm_thread_tick_fn)(void);   // Gets the current game tick; registered when diag.c initializes (unit tests do not register it, the tick number is recorded as 0)
void crash_thread_init(void);
void guest_thread_init(void);   // thread.c: the single place that sets the per-thread TSD slots (x18, TLS, TLR)
void guest_thread_set_id(uint64_t id);   // thread.c: the thread's ID in its TLR
void guest_gate_stack(int own_stack);   // thread.c: the thread's gate slot and the stack its SVCs run on
// Switch priority → QoS class (DM_QOS_MAP=1; off by default until a phone A/B shows it saves power without dropping frames). Otherwise every guest thread runs at user-interactive
// whatever its priority, and the performance controller keeps all of them on fast cores at high clocks. Bands: priority <= e1 (the main thread is 44) user-interactive, <= e2 user-initiated,
// above that utility; DM_QOS_EDGES=e1,e2 moves them (default 44,59). Read once in svc_thread_main_init, before any other guest thread exists
static int g_qos_map, g_qos_e1 = 44, g_qos_e2 = 59;
static void qos_map_init(void) {
    const char *e = getenv("DM_QOS_MAP"), *d = getenv("DM_QOS_EDGES"); g_qos_map = e && atoi(e);
    if (d) sscanf(d, "%d,%d", &g_qos_e1, &g_qos_e2);
    if (g_qos_map) LOG("DM_QOS_MAP=1: guest threads get QoS by priority (≤%d interactive, ≤%d user-initiated, the rest utility)", g_qos_e1, g_qos_e2);
}
int dm_qos_map_on(void) { return g_qos_map; }
static plat_qos_t prio_qos(int prio) {
    if (!g_qos_map) return PLAT_QOS_USER_INTERACTIVE;
    return prio <= g_qos_e1 ? PLAT_QOS_USER_INTERACTIVE : prio <= g_qos_e2 ? PLAT_QOS_USER_INITIATED : PLAT_QOS_UTILITY;
}
static void qos_apply(thr_t *t) {   // on the thread itself, holding G (prio and qos are shared with scheduler readers)
    plat_qos_t q = prio_qos(t->prio);
    if ((uint32_t)q != t->qos && !plat_qos_set_self(q)) t->qos = (uint32_t)q;
}
// A host helper thread (audio notify / silent sink, vsync, movie decode) created from a guest thread inherits that thread's class; under DM_QOS_MAP it sets its own instead
void dm_host_helper_qos(plat_qos_t q) { if (g_qos_map) plat_qos_set_self(q); }
static const char *thr_name(thr_t *t, char *buf, size_t n);
static void *thread_main(void *p) {
    thr_t *t = p;
    pthread_setspecific(g_keythr, t);
    // CreateThread may already have linked t into g_all: readers and SetThreadPriority hold G.
    G_LOCK();
    plat_qos_set_self(prio_qos(t->prio));
    t->qos = (uint32_t)plat_qos_of(pthread_self());
    t->mport = plat_thread_of(pthread_self()); t->host_work = &dm_host_work;
    pthread_mutex_unlock(&G);
    crash_thread_init();
    guest_thread_init(); guest_thread_set_id(t->id);
    guest_gate_stack(1);   // the guest runs on its own stack from dm_thread_enter on: this pthread's stack below this frame is where its SVCs run
    G_LOCK(); while (!t->started) pthread_cond_wait(&t->cv, &G); t->entered = 1; pthread_mutex_unlock(&G);
    { char nb[48], hn[64]; snprintf(hn, sizeof hn, "%#x %s", t->handle, thr_name(t, nb, sizeof nb)); plat_thread_set_name(hn); }   // the guest's name (set before StartThread) for sample / Instruments
    dm_thread_enter(t->entry, t->arg, t->stack_top);   // Does not return: the guest must exit through ExitThread
    die("guest thread entry returned");
}
static void thr_free(thr_t *t) {   // Holding G; unlink from the all-threads chain and free
    for (thr_t **p = &g_all; *p; p = &(*p)->all) if (*p == t) { *p = t->all; break; }
    for (thr_t *u = g_all; u; u = u->all)   // no handoff entry may point at the freed object (note_runnable reads the waker's epoch)
    {
        for (int i = 0; i < u->nhand; ) if (u->hand[i].by == t) u->hand[i] = u->hand[--u->nhand]; else i++;
        if (u->start_by == t) u->start_by = NULL;
    }
    while (atomic_load_explicit(&t->sig_pend, memory_order_acquire)) sched_yield();   // SEASONS RDR: DM_RDR_SIG_DEFER: a signal still on its way to t->cv (sent without G)
    pthread_cond_destroy(&t->cv); pthread_cond_destroy(&t->pcv); free(t);
}
static void wake_sync_waiters(const void *obj);
static void thread_exit(thr_t *t) {
    t->exit_ns = now_ns(); t->exit_tick = dm_thread_tick_fn ? dm_thread_tick_fn() : 0;
    // No logging here: the exit happens on the guest thread's own stack (some are only a dozen or so KiB), and a printf with floating point would blow the stack (real-device smoke test: SIGBUS when LibcurlResolver exits, backtrace fprintf → __dtoa). Only the time is recorded, and it is printed later in the state dump
    G_LOCK();
    t->exited = 1;
    wake_sync_waiters(t);   // Synchronization waiters on this thread re-check
    pthread_setspecific(g_keythr, NULL);
    if (t->closed) thr_free(t);
    pthread_mutex_unlock(&G);
    pthread_exit(NULL);
}
void dm_thread_returned(void) { die("guest thread entry function returned (Horizon requires ExitThread)"); }

// IL2CPP's Boehm garbage collector stops the world: SetThreadActivity(handle, paused) on each thread, GetThreadContext3 to read registers for roots, scan the stack, then resume. Both used to be placeholders that reported success:
// threads kept running and the context was empty, so the collector missed pointers held only in registers and freed objects still in use (finalizers releasing native resources with them). They now really stop, as on Horizon:
//   · inside an SVC (the gate frame holds every register): stopped at once, context = the gate frame; if still paused when the SVC returns, the thread waits at the exit for the resume;
//   · running guest code: send SIGUSR2; the handler saves the ucontext and waits there for the resume (guest code holds no host locks, so the handler may take G);
//   · inside host code (HLE functions etc.): the handler does not stop it; the requester resends every 100 µs until the thread is back in guest code or enters an SVC.
module_t *module_of(const void *p);
// PEANUTS begin: guest code outside the modules. A companion package's helper (dm/peanuts/rt/peanuts_helper.cpp) is code of the package that a patched call of the game runs on
// the game's own thread, in pages beside main that belong to no module. Without this the pause signal took a thread in it for one in host code and never stopped it there: a
// stop requested while the helper waited (for one of the game's locks, say) could not complete. The helper holds no host lock, so it stops as game code does.
// One range, set once before any thread can be in it and never changed: read without a lock, also from the signal handler
static _Atomic uint64_t g_xcode_lo, g_xcode_hi;
void dm_guest_code_range(uint64_t lo, uint64_t hi) { atomic_store(&g_xcode_hi, hi); atomic_store(&g_xcode_lo, lo); }
static int guest_code_extra(uint64_t pc) { uint64_t lo = atomic_load(&g_xcode_lo); return lo && pc >= lo && pc < atomic_load(&g_xcode_hi); }
// PEANUTS end
static void on_pause_sig(int sig, siginfo_t *si, void *uc_) {
    (void)sig; (void)si;
    thr_t *t = pthread_getspecific(g_keythr);
    if (!t || !atomic_load(&t->pause_req) || atomic_load(&t->svc_regs)) return;
    ucontext_t *uc = uc_;
    if (!module_of((void *)PLAT_UC_PC(uc)) && !guest_code_extra(PLAT_UC_PC(uc))) return;   // in host code: do not stop; the requester resends   // PEANUTS: a companion's helper code is guest code too (guest_code_extra)
    pthread_mutex_lock(&G);
    if (t->pause_req) {
        for (int i = 0; i < 29; i++) t->ctx_x[i] = PLAT_UC_X(uc, i);
        // x18 is the Apple platform register: the rewriter keeps the guest's x18 in its thread slot (patch_nso.py K18), and compiled game code may hold an object pointer there,
        // which a collector scanning this context (IL2CPP's, through GetThreadContext3) would otherwise not see. The rewriter's x18 sequences also park two registers up to 24 bytes
        // below sp for a few instructions, so the reported sp is 32 bytes lower: the collector scans the stack upward from it, and a few extra words cost a conservative scan nothing
        t->ctx_x[18] = (uint64_t)(uintptr_t)dm_slot_get(18);
        t->ctx_fp = PLAT_UC_FP(uc); t->ctx_lr = PLAT_UC_LR(uc);
        t->ctx_sp = PLAT_UC_SP(uc) - 32; t->ctx_pc = PLAT_UC_PC(uc); t->ctx_pstate = (uint32_t)PLAT_UC_CPSR(uc);
        memcpy(t->ctx_v, PLAT_UC_V(uc), sizeof t->ctx_v); t->ctx_fpcr = PLAT_UC_FPCR(uc); t->ctx_fpsr = PLAT_UC_FPSR(uc);
        t->ctx_ok = 1; t->paused = 1; pthread_cond_broadcast(&t->pcv);
        while (t->pause_req) pthread_cond_wait(&t->pcv, &G);
        t->paused = 0; t->ctx_ok = 0;
    }
    pthread_mutex_unlock(&G);
}
// called by the gate on SVC entry / exit (gate_dispatch in hle.c)
void thr_svc_enter(uint64_t *regs, uint64_t pc) {
    thr_t *t = pthread_getspecific(g_keythr); if (!t) return;
    if (dm_core_excl_held && dm_core_excl_release) dm_core_excl_release();   // PEANUTS: an SVC is where a thread blocks (dm_core_excl_held above)
    t->svc_pc = pc; t->svc_x18 = (uint64_t)(uintptr_t)dm_slot_get(18); atomic_store(&t->svc_regs, regs); atomic_fetch_or(&t->svc_state, 1);
    if (atomic_load_explicit(&t->qos_pending, memory_order_relaxed) && atomic_exchange(&t->qos_pending, 0)) {
        G_LOCK(); qos_apply(t); pthread_mutex_unlock(&G);
    }
    if (atomic_load(&t->pause_req)) { G_LOCK(); if (t->pause_req && !t->paused) { t->paused = 1; pthread_cond_broadcast(&t->pcv); } pthread_mutex_unlock(&G); }
}
void thr_svc_leave(void) {
    thr_t *t = pthread_getspecific(g_keythr); if (!t) return;
    int in = 1; if (atomic_compare_exchange_strong(&t->svc_state, &in, 0)) { atomic_store(&t->svc_regs, NULL); return; }   // no pause requested: G is not needed (every other thread's SVC takes it)
    G_LOCK();
    while (t->pause_req) { t->paused = 1; pthread_cond_broadcast(&t->pcv); pthread_cond_wait(&t->pcv, &G); }
    t->paused = 0; atomic_fetch_and(&t->svc_state, ~1); atomic_store(&t->svc_regs, NULL);
    pthread_mutex_unlock(&G);
}
static void pause_install(void) {
    struct sigaction sa = {.sa_sigaction = on_pause_sig, .sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART};
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, NULL);
}
// PEANUTS begin: every game thread stopped, for the companion runtime's writes "with the guest stopped" (dm/peanuts: a package's write batch checks values and stores several
// words; Eden suspends the emulated threads around it). Built on the pause above (SetThreadActivity), so a stopped thread is where that leaves it:
//   - in game code (or a companion helper's), between two instructions, held in the pause signal's handler: it holds no host lock;
//   - inside an SVC: it may still finish the SVC's host work, but cannot return to game code (thr_svc_leave needs G, which the caller of dm_guest_stop_all holds);
//   - in a native HLE wait (native_wait): it cannot come back from it for the same reason (dm_thread_native_wait takes G).
// A thread in other host code (an HLE call) is not stopped there: the signal is sent again every 100 us until it is back in game code or enters an SVC, as for SetThreadActivity.
// That is what Eden gives under NCE (a signal stops a thread between two instructions, anywhere), with one thing less: Eden waits for a thread's SVC to end, here an SVC
// that copies into the game's memory without G (a file read into a game buffer, hle_fs.c; the memory SVCs' answers, hle_svc.c) may still do so during the stop.
// Not stopped: the calling thread, threads the host made for itself (host_owned: the audio renderer's, the movie player's), and every host thread (audio output, GPU workers).
// A thread the game itself pauses (IL2CPP's collector, SetThreadActivity) is the game's: this waits for that pause to be complete like for its own, and does not resume it.
// Threads are looked at again on every pass, G being given up between passes: a thread started meanwhile is asked to stop too, one that exits is gone.
// 0: all are stopped and G IS HELD until dm_guest_resume_all (so the caller must not call anything that takes G: no thread SVC, no thread list or dump);
// -1: not all stopped within timeout_ns; -2: another stop was under way for all of timeout_ns. After -1 and -2 every thread runs again and nothing is held.
// One stop at a time (g_world_mu): a second caller waits for the first, within its own bound
static pthread_mutex_t g_world_mu = PTHREAD_MUTEX_INITIALIZER;
static void world_release(void) {   // holding G: the threads this stop paused run again
    for (thr_t *t = g_all; t; t = t->all) if (t->world) {
        // (paused of a thread held in the signal handler is the handler's to clear when it leaves: until then it is still there, and a new stop finds it so)
        t->world = 0; if (!t->ctx_ok) t->paused = 0; atomic_store(&t->pause_req, 0); atomic_fetch_and(&t->svc_state, ~2); pthread_cond_broadcast(&t->pcv);
    }
}
int dm_guest_stop_all(uint64_t timeout_ns) {
    thr_t *me = pthread_getspecific(g_keythr);
    uint64_t t0 = now_ns();
    while (pthread_mutex_trylock(&g_world_mu)) {
        if (now_ns() - t0 >= timeout_ns) return -2;
        struct timespec ts = {0, 100000}; nanosleep(&ts, 0);
    }
    G_LOCK();
    for (;;) {
        int pending = 0;
        for (thr_t *t = g_all; t; t = t->all) {
            if (t == me || !t->started || t->exited || t->host_owned) continue;
            if (!t->world && !atomic_load(&t->pause_req)) {   // not asked yet (also: started since the last pass)
                t->world = 1; atomic_store(&t->pause_req, 1);
                // Inside an SVC: stopped as far as game code goes. Still in the signal handler of the stop before this one (resumed, not yet woken): it sees the new
                // request and stays. Else not stopped yet, whatever an earlier pause left in the flag
                t->paused = (atomic_fetch_or(&t->svc_state, 2) & 1) != 0 || t->ctx_ok;
            }
            // Ours or the game's own pause under way (pause_req without world): either way not stopped until it says so
            if (!t->paused && !t->native_wait) { pending++; pthread_kill(t->pt, SIGUSR2); }   // holding G: a thread not yet exited under G is still there to signal
        }
        if (!pending) return 0;   // G and g_world_mu stay held
        if (now_ns() - t0 >= timeout_ns) break;
        pthread_mutex_unlock(&G);   // the handlers and the SVC gates need G to report
        { struct timespec ts = {0, 100000}; nanosleep(&ts, 0); }
        G_LOCK();
    }
    world_release();
    pthread_mutex_unlock(&G); pthread_mutex_unlock(&g_world_mu);
    return -1;
}
void dm_guest_resume_all(void) { world_release(); pthread_mutex_unlock(&G); pthread_mutex_unlock(&g_world_mu); }
// Between dm_guest_stop_all and dm_guest_resume_all: how many game threads may be executing in [lo, hi) of code or come back into it, for a writer of several
// instructions there. Conservative: a thread counts when its pc, its link register, any of its general registers or any 8-byte word of its stack from the saved sp to the
// stack's top lies in the range (a return address of a caller's frame, a saved register). A wrong hit costs the writer a retry; a miss would let a thread run half of an
// old sequence and half of a new one. Registers and sp: the pause signal's saved context, the SVC gate's frame, or for a thread in a native wait the stack address it
// recorded on entry (nat_sp, less 1 KiB for the frames of the wait itself; its registers were saved by the host frames above that or are not known: the stack is what is
// looked at). A thread of which none of these is known counts as inside. Threads the host made for itself run on and are not looked at
static int in_range(uint64_t v, uint64_t lo, uint64_t hi) { return v >= lo && v < hi; }
static int stack_in_range(uint64_t sp, uint64_t top, uint64_t lo, uint64_t hi) {
    // Read through the kernel, page by page, and ended by the first page that cannot be read: the thread may stand on a stack that is not the one it was created with
    // (a game's fibers), so nothing is assumed mapped between sp and a top. To the thread's own top when sp lies under it within 8 MB, else 1 MB up from sp
    sp &= ~7ull;
    uint64_t end = top > sp && top - sp <= (8ull << 20) ? top : sp + (1ull << 20), buf[512];
    for (uint64_t p = sp; p < end; ) {
        size_t n = 4096 - (size_t)(p & 4095); if (n > end - p) n = (size_t)(end - p);
        if (plat_mem_read(p, buf, n)) break;
        for (size_t i = 0; i + 8 <= n; i += 8) if (in_range(buf[i / 8], lo, hi)) return 1;
        p += n;
    }
    return 0;
}
int dm_guest_stopped_in(uint64_t lo, uint64_t hi) {
    thr_t *me = pthread_getspecific(g_keythr); int n = 0;
    for (thr_t *t = g_all; t; t = t->all) {
        if (t == me || !t->started || t->exited || t->host_owned) continue;
        const uint64_t *r = atomic_load(&t->svc_regs); int hit = 0; uint64_t sp = 0;
        if (r) { hit = in_range(t->svc_pc, lo, hi); for (int i = 0; i < 31 && !hit; i++) hit = in_range(r[i], lo, hi); sp = r[99]; }
        else if (t->ctx_ok) { hit = in_range(t->ctx_pc, lo, hi) || in_range(t->ctx_lr, lo, hi) || in_range(t->ctx_fp, lo, hi); for (int i = 0; i < 29 && !hit; i++) hit = in_range(t->ctx_x[i], lo, hi); sp = t->ctx_sp; }
        else if (t->native_wait && t->nat_sp) sp = t->nat_sp - 1024;
        else hit = 1;
        if (!hit && sp) hit = stack_in_range(sp, t->stack_top, lo, hi);
        n += hit;
    }
    return n;
}
// PEANUTS end
// Horizon svc::ThreadContext (arm64, 0x320 bytes)
typedef struct { uint64_t r[29], fp, lr, sp, pc; uint32_t pstate, pad; __uint128_t v[32]; uint32_t fpcr, fpsr; uint64_t tpidr; } hz_ctx_t;
_Static_assert(sizeof(hz_ctx_t) == 0x320, "ThreadContext");
static void ctx_fill(const thr_t *t, hz_ctx_t *o) {   // holding G, t is stopped
    memset(o, 0, sizeof *o);
    const uint64_t *r = atomic_load(&t->svc_regs);
    if (r) {   // gate frame: x0..x30 at +0, q0..q31 at +256, nzcv / fpsr / fpcr at +768 / +776 / +784, the gate block's sp at +792 (the guest's sp before the gate block's push less 16)
        for (int i = 0; i < 29; i++) o->r[i] = r[i];
        o->r[18] = t->svc_x18;   // the gate frame's x18 is the host's (see on_pause_sig)
        o->fp = r[29]; o->lr = r[30]; o->sp = r[99]; o->pc = t->svc_pc; o->pstate = (uint32_t)r[96];
        memcpy(o->v, r + 32, sizeof o->v); o->fpsr = (uint32_t)r[97]; o->fpcr = (uint32_t)r[98];
    } else if (t->ctx_ok) {
        memcpy(o->r, t->ctx_x, sizeof o->r); o->fp = t->ctx_fp; o->lr = t->ctx_lr; o->sp = t->ctx_sp; o->pc = t->ctx_pc; o->pstate = t->ctx_pstate;
        memcpy(o->v, t->ctx_v, sizeof o->v); o->fpcr = t->ctx_fpcr; o->fpsr = t->ctx_fpsr;
    }
}

// DM_HITCH_DUMP=<ms>[:<s>] (diagnostic): when no frame has been presented for <ms>, from <s> seconds after the start on, log every guest thread once per stall: priority, core and
// mask, what it waits on, its last SVC and call site, and where it is (pc, lr and the frame-pointer chain: up to 8 guest frames, the host frames above them; x0-x2 and x19-x25
// when it runs guest code), read with the thread suspended for a moment. At most 24 stalls per run. It found Breath of the Wild's job queue poll (patch_nso.py "Spin waits")
_Atomic uint64_t dm_present_ns;   // nvn_mtl.m present_enqueue (every graphics API): when the last present was made (host monotonic ns)
typedef struct {   // what one dump line needs, copied under G so that a thread that exits meanwhile is not read
    uint32_t handle, svc; int prio, core, rs, sleeping, host_work, wkind;
    uint64_t mask, waddr, wkey, lr;
    char name[48];
    int have, npc, guest;   // have: the registers were read; guest: pc is in a guest module
    uint64_t x[10], pc[24];   // x0-x2, x19-x25; the pc, the lr and the frame-pointer chain
} hitch_t;
// Holding G (thr_free and the exit flag need it, so no thread in the list is freed or leaves meanwhile). Between the suspend and the resume only mach calls and memory reads
// run: no malloc, no stdio, no dladdr (the suspended thread may hold their locks). The symbols are looked up after every thread runs again
static void hitch_grab(thr_t *t, hitch_t *h) {
    memset(h, 0, sizeof *h);
    h->handle = t->handle; h->svc = t->last_svc; h->prio = t->prio; h->core = t->core; h->mask = t->mask; h->wkind = t->wkind & 7; h->waddr = t->waddr; h->wkey = t->wkey;
    h->lr = t->last_lr; h->sleeping = t->sleeping; h->host_work = t->host_work && *t->host_work; h->rs = -1;
    char nb[48]; snprintf(h->name, sizeof h->name, "%s", thr_name(t, nb, sizeof nb));
    if (!t->mport) return;
    h->rs = plat_thread_run_state(t->mport);
    if (plat_thread_suspend(t->mport)) return;
    plat_regs_t st;
    if (!plat_thread_get_regs(t->mport, &st)) {
        uint64_t pc = st.pc, fp = st.fp;
        h->have = 1; h->guest = module_of((void *)pc) != NULL;
        h->x[0] = st.x[0]; h->x[1] = st.x[1]; h->x[2] = st.x[2]; for (int i = 19; i <= 25; i++) h->x[3 + i - 19] = st.x[i];
        h->pc[h->npc++] = pc; h->pc[h->npc++] = st.lr;
        while (h->npc < 24) {
            uint64_t fr[2]; if (!fp || plat_mem_read(fp, fr, 16)) break;
            h->pc[h->npc++] = fr[1]; fp = fr[0];
        }
    }
    plat_thread_resume(t->mport);
}
static void hitch_log(const hitch_t *h) {
    static const char *kinds[] = {"run", "mutex", "condvar", "address", "sync"};
    char w[900]; size_t q = 0, n = sizeof w; w[0] = 0;
    if (h->have) {
        if (h->guest) { q += (size_t)snprintf(w + q, n - q, " [x0=%#llx x1=%#llx x2=%#llx", (unsigned long long)h->x[0], (unsigned long long)h->x[1], (unsigned long long)h->x[2]);
            for (int i = 0; i < 7; i++) q += (size_t)snprintf(w + q, n - q, " x%d=%#llx", 19 + i, (unsigned long long)h->x[3 + i]);
            q += (size_t)snprintf(w + q, n - q, "]"); }
        for (int k = 0, g = 0; k < h->npc && g < 8 && q < n - 80; k++) {
            uint64_t a = h->pc[k]; module_t *m = module_of((void *)a); Dl_info di;
            if (m) { q += (size_t)snprintf(w + q, n - q, " %s+%#llx", m->name, (unsigned long long)(a - (uint64_t)m->base)); g++; }
            else if (k > 5) continue;
            else if (dladdr((void *)a, &di) && di.dli_sname) q += (size_t)snprintf(w + q, n - q, " %s", di.dli_sname);
            else q += (size_t)snprintf(w + q, n - q, " %#llx", (unsigned long long)a);
        }
    }
    module_t *m = module_of((void *)h->lr);
    LOG("  %#x '%s' prio %d core %d mask %#llx %s %#llx/%#llx%s%s state %d svc %#x lr=%s+%#llx at:%s", h->handle, h->name, h->prio, h->core, (unsigned long long)h->mask,
        kinds[h->wkind], (unsigned long long)h->waddr, (unsigned long long)h->wkey, h->sleeping ? " sleeping" : "", h->host_work ? " host-work" : "", h->rs, h->svc, m ? m->name : "?",
        (unsigned long long)(m ? h->lr - (uint64_t)m->base : h->lr), w);
}
static void *hitch_main(void *arg) {
    plat_thread_set_name("dm hitch dump");
    const char *e = arg; uint64_t lim = (uint64_t)atoi(e) * 1000000ull, seen = 0, skip = 0; int n = 0;
    if (strchr(e, ':')) skip = (uint64_t)atoi(strchr(e, ':') + 1) * 1000000000ull;
    extern uint64_t g_t0_ns;
    static hitch_t hs[256];
    while (n < 24) {
        { struct timespec ts = {0, 2000000}; nanosleep(&ts, 0); }
        uint64_t p = atomic_load(&dm_present_ns), now = now_ns();
        if (!p || p == seen || now - p < lim || now - g_t0_ns < skip) continue;
        seen = p; n++;
        LOG("hitch dump %d: no present for %.1f ms", n, (now - p) / 1e6);
        int nt = 0;
        G_LOCK(); for (thr_t *t = g_all; t && nt < 256; t = t->all) if (t->started && !t->exited) hitch_grab(t, &hs[nt++]); pthread_mutex_unlock(&G);
        for (int k = 0; k < nt; k++) hitch_log(&hs[k]);
    }
    return NULL;
}
static void hitch_init(void) {
    const char *e = getenv("DM_HITCH_DUMP"); if (!e || atoi(e) <= 0) return;
    pthread_t th; pthread_create(&th, NULL, hitch_main, (void *)e); pthread_detach(th);
    LOG("DM_HITCH_DUMP=%s: the guest threads are logged when no frame is presented for that many ms", e);
}
// Register the main thread and return its handle (passed to nnosInitialize as the main thread handle)
uint32_t svc_thread_main_init(void) {
    pthread_key_create(&g_keythr, NULL);
    qos_map_init();
    rs_init();   // SEASONS RDR: [rdr-sync] and its switches
    { const char *e = getenv("DM_PREEMPT"); g_core_preempt = e ? atoi(e) != 0 : DM_GAME_CORE_PREEMPT; }
    pause_install();
    hitch_init();
    thr_t *t = calloc(1, sizeof *t);
    wait_cv_init(&t->cv); pthread_cond_init(&t->pcv, NULL);   // PEANUTS: wait_cv_init (WAIT_CLOCK)
    // Its affinity is its ideal core alone, as Horizon creates every thread (Mesosphere KThread::Initialize); it was 7, which a same-core handoff now takes for a thread that can run elsewhere (dm_yield_to_core_peers)
    t->started = t->entered = 1; t->prio = 44; t->core = 0; t->mask = 1; t->pt = pthread_self(); t->mport = plat_thread_of(t->pt); t->host_work = &dm_host_work;
    // The iOS boot pthread inherits default QoS. Apply the guest policy before
    // publishing the main thread, just as workers do before running guest code.
    qos_apply(t);
    t->qos = (uint32_t)plat_qos_of(pthread_self());
    G_LOCK(); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; t->all = g_all; g_all = t; pthread_mutex_unlock(&G);
    pthread_setspecific(g_keythr, t);
    guest_thread_set_id(t->id);   // main.c ran guest_thread_init before this, and no guest code has run yet
    plat_thread_set_name("0x1001 main thread");
    LOG("main guest thread QoS %#x (priority %d)", t->qos, t->prio);
    return t->handle;
}

static uint64_t g_main_yield_n, g_main_yield_ns;   // Written only by the guest main thread; the diagnostic line reads it on the same thread
void dm_main_yield_stats(uint64_t *n, uint64_t *ns) { *n = g_main_yield_n; *ns = g_main_yield_ns; }
uint32_t dm_guest_work_qos(unsigned *count) {
    uint32_t qos = PLAT_QOS_UNSPECIFIED; unsigned n = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) {
        if (t->handle == 0x1001) continue;
        if (!n) qos = t->qos; else if (qos != t->qos) qos = UINT32_MAX;
        n++;
    }
    pthread_mutex_unlock(&G);
    if (count) *count = n;
    return qos;
}

// ---------- Synchronization objects ----------
static int sig_obj(uint32_t h, int *bad) {    // 1 = signaled (holding G)
    unsigned i = h - 0x1000;
    if (h == H_CUR_THREAD) return 0;
    if (i == 0 || i >= MAX_H) { *bad = 1; return 0; }
    switch (g_h[i].type) {
    case O_THREAD: return ((thr_t *)g_h[i].obj)->exited;
    case O_EVENT_R: return ((event_t *)g_h[i].obj)->signaled;
    default: *bad = 1; return 0;
    }
}
// A synchronization object became signaled (an event, or a thread that exited): wake the WaitSynchronization waiters whose handle set holds it, so they re-check (holding G).
// It used to wake every such waiter on every signal; each then re-checked its handles and went back to sleep, a wake-up per waiting thread per signal
static void wake_sync_waiters(const void *obj) {
    if (g_waitq) {   // SEASONS RDR: DM_RDR_WAITQ: the WaitSynchronization waiters only (wake unlinks w; its successor stays linked)
        for (thr_t *w = wq_first(4, 0); w; ) { thr_t *n = w->qnext;
            if (w->wkind == 4) { int hit = !w->whs;
                for (int i = 0; i < w->whn && !hit; i++) { unsigned k = w->whs[i] - 0x1000; hit = k > 0 && k < MAX_H && g_h[k].obj == obj; }
                if (hit) wake(w, -1); }
            w = n; }
        return;
    }
    for (thr_t *w = g_wait; w; ) { thr_t *n = w->next;
        if (w->wkind == 4) { int hit = !w->whs;
            for (int i = 0; i < w->whn && !hit; i++) { unsigned k = w->whs[i] - 0x1000; hit = k > 0 && k < MAX_H && g_h[k].obj == obj; }
            if (hit) wake(w, -1); }
        w = n; }
}

static int64_t now_mono_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return ts.tv_sec * 1000000000ll + ts.tv_nsec; }
void dm_guest_clock_advanced(void) {
    if (!dm_detclock_enabled()) return;
    G_LOCK();
    for (thr_t *t = g_wait; t; t = t->next) if (t->wkind) pthread_cond_signal(&t->cv);
    pthread_mutex_unlock(&G);
}

// Handle thread / synchronization SVCs; returns 1 = handled
static const char *thr_name(thr_t *t, char *nb, size_t n) {   // SDK ThreadType+0x1a0 = name pointer
    if (!t->arg) return t->handle == 0x1001 ? "main thread" : "?";
    uint64_t np = 0;
    if (plat_mem_read(t->arg + 0x1a0, &np, 8) || !np || plat_mem_read(np, nb, n - 1)) return "?";
    nb[n - 1] = 0; return nb;
}
// PEANUTS begin: for hle_fontll.c (dm_core_excl_held above). Whether the caller leaves such a resource to guest thread `owner` between two of its uses, as its core
//   would on Horizon: both pinned to the same core, and owner alive, runnable and of the same or a higher priority (a core runs no lower-priority thread beside it,
//   and one of the same priority only once it blocks). 0 for a host thread, an owner gone, or threads Horizon could put on different cores
int dm_thread_core_excl_wait(uint64_t owner) {
    thr_t *self = pthread_getspecific(g_keythr); if (!self || !owner) return 0;
    int r = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) if (t->id == owner) {
        r = t != self && t->started && !t->exited && thr_runnable(t) && t->mask == self->mask && !(self->mask & (self->mask - 1)) && t->prio <= self->prio;
        break;
    }
    pthread_mutex_unlock(&G);
    return r;
}
void dm_thread_describe(uint64_t id, char *buf, size_t n) {
    snprintf(buf, n, "a host thread");
    if (!id) return;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) if (t->id == id) {
        char nb[32]; snprintf(buf, n, "'%s' (priority %d, core %d, mask %#llx)", thr_name(t, nb, sizeof nb), t->prio, t->core, (unsigned long long)t->mask); break; }
    pthread_mutex_unlock(&G);
}
// PEANUTS end
// The calling thread's time in guest waits since its last call (hle_nvn.c's [longframe] attribution): in all, the longest one, its kind and the name of the thread
// that ended it ("host" for a host thread's signal, "timeout" when none did); SleepThread's sleeps; native HLE waits (a service's blocking call). 0 = not a guest thread
static const char *const g_wkname[] = {"", "mutex", "condvar", "address", "sync"};
int dm_guest_wait_take(uint64_t *total_ns, uint64_t *max_ns, uint64_t *sleep_ns, uint64_t *native_ns, char *what, size_t n) {
    thr_t *t = pthread_getspecific(g_keythr); if (!t) return 0;
    G_LOCK();
    *total_ns = t->gw_ns; *max_ns = t->gw_max_ns; *sleep_ns = t->gsl_ns; *native_ns = t->gnat_ns; t->gsl_ns = t->gnat_ns = 0;
    static _Thread_local int rdr_diag = -1;
    if (rdr_diag < 0) {
        const char *e = getenv("DM_RDR_TELEMETRY");
        rdr_diag = e && !strcmp(e, "1");
    }
    if (n && t->gw_max_ns < (rdr_diag ? 2000000ull : 20000000ull)) what[0] = 0;   // (only a long wait is named: the presenting thread calls this every frame)
    else if (n) {
        thr_t *by = t->gw_max_by ? h_peek(t->gw_max_by, O_THREAD) : NULL; char nb[48]; int k = t->gw_max_kind >= 0 && t->gw_max_kind <= 4 ? t->gw_max_kind : 0;
        if (!t->gw_max_ns) what[0] = 0;
        else if (by) snprintf(what, n, "%s, ended by %#x '%s'", g_wkname[k], by->handle, thr_name(by, nb, sizeof nb));
        else snprintf(what, n, "%s, ended by %s", g_wkname[k], t->gw_max_by ? "an exited thread" : "a host thread or its timeout");
    }
    t->gw_ns = t->gw_max_ns = 0; t->gw_max_by = 0; t->gw_max_kind = 0;
    pthread_mutex_unlock(&G);
    return 1;
}
// All live guest threads (used by the sampler DM_SAMPLE=ms:*): fill the pthreads into out, return the count
int thr_list(pthread_t *out, int max) {
    int n = 0;
    G_LOCK();
    for (thr_t *t = g_all; t && n < max; t = t->all) if (!t->exited && t->started) out[n++] = t->pt;
    pthread_mutex_unlock(&G);
    return n;
}
// Soak readings (DM_SOAK): handle table usage, live guest threads, total thread objects (including exited but not yet freed)
void thr_counts(int *handles, int *live, int *objs) {
    int nh = 0, nl = 0, no = 0;
    G_LOCK();
    for (int i = 1; i < MAX_H; i++) nh += g_h[i].type != O_FREE;
    for (thr_t *t = g_all; t; t = t->all) { no++; nl += t->started && !t->exited; }
    pthread_mutex_unlock(&G);
    *handles = nh; *live = nl; *objs = no;
}
// The game's threads that hold a slot of the process's thread resource limit, as Horizon counts them: created (started or not) and not yet exited (GetInfo FreeThreadCount, hle_svc.c).
// Guest threads the host spawns for itself are not the game's
int thr_limit_used(void) {
    int n = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) n += !t->exited && !t->host_owned;
    pthread_mutex_unlock(&G);
    return n;
}
// Get the guest thread name by pthread (used by per-thread CPU sampling DM_THRCPU, memstat.m): returns 0 if not a guest thread
int thr_name_of(pthread_t pt, char *out, size_t n) {
    int ok = 0; char nb[64];
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) if (t->pt == pt && !t->exited) { snprintf(out, n, "%#x %s", t->handle, thr_name(t, nb, sizeof nb)); ok = 1; break; }
    pthread_mutex_unlock(&G);
    return ok;
}
uint32_t thr_cur_handle(void) { thr_t *t = pthread_getspecific(g_keythr); return t ? t->handle : 0; }   // Only reads TSD, usable in a signal handler
// Find a live guest thread by thread name (used by the sampler); returns 0 if not found
int thr_find_by_name(const char *name, pthread_t *out) {
    char nb[32]; int ok = 0;
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) if (!t->exited && !strcmp(thr_name(t, nb, sizeof nb), name)) { *out = t->pt; ok = 1; break; }
    pthread_mutex_unlock(&G);
    return ok;
}
// State dump (called from crash.c on watchdog / crash; read-only, takes no lock): what each guest thread is waiting on and where its most recent SVC was issued from
// During a state dump, take the backtrace of other guest threads: suspend → read registers → walk the frame pointer chain (both guest code and gate blocks keep the x29 chain) → resume; only main / sdk frames are printed
static void thr_bt(thr_t *t) {
    if (!t->mport || t->exited || t->mport == plat_thread_self()) return;
    if (plat_thread_suspend(t->mport)) return;
    plat_regs_t st;
    if (!plat_thread_get_regs(t->mport, &st)) {
        // Threads not waiting in a system call (running guest code, possibly spinning on a condition): print the callee-saved registers x19–x28, plus 128 bytes of the memory pointed to by each of x19 / x20.
        // A thread spinning on a condition is told apart by its callee-saved registers (often the object it waits on) and the memory they point to
        if (t->wkind == 0) { char rl[400]; int q = snprintf(rl, sizeof rl, "[dm]   %#x registers pc=", t->handle); uint64_t pc = st.pc; module_t *pm = module_of((void *)pc);
            q += pm ? snprintf(rl + q, sizeof rl - q, "%s+%#llx", pm->name, pc - (uint64_t)pm->base) : snprintf(rl + q, sizeof rl - q, "%#llx", pc);
            for (int i = 19; i <= 28; i++) q += snprintf(rl + q, sizeof rl - q, " x%d=%#llx", i, st.x[i]);
            fprintf(stderr, "%s\n", rl);
            for (int i = 19; i <= 20; i++) { uint8_t raw[128]; uint64_t a = st.x[i];
                if (a < 0x100000000ull || plat_mem_read(a, raw, sizeof raw)) continue;
                char hx[420]; int h = 0; for (int k = 0; k < 128; k += 4) h += snprintf(hx + h, sizeof hx - h, "%08x ", *(uint32_t *)(raw + k));
                uint64_t vt = *(uint64_t *)raw; module_t *vm_ = module_of((void *)vt); char vs[64] = ""; if (vm_) snprintf(vs, sizeof vs, " (first 8 bytes = %s+%#llx)", vm_->name, vt - (uint64_t)vm_->base);
                fprintf(stderr, "[dm]   %#x x%d → 128 bytes from %#llx%s: %s\n", t->handle, i, a, vs, hx); } }
        uint64_t fp = st.fp, lr = st.lr;
        // Threads running guest code: print the 1 KiB above the stack top as is (the registers saved by the outer frames are in there, so the wait object and resource address can be recovered afterwards)
        if (t->wkind == 0 && module_of((void *)st.pc)) { uint64_t sp = st.sp, stk[128];   // Printed only if pc is inside a guest module: a thread in sleep / yield has its pc in a system library, and the stack is not worth looking at
            if (sp > 0x100000000ull && !plat_mem_read(sp, stk, sizeof stk))
                for (int r = 0; r < 128; r += 8) fprintf(stderr, "[dm]   %#x stack sp+%#05x: %016llx %016llx %016llx %016llx %016llx %016llx %016llx %016llx\n", t->handle, r * 8,
                        stk[r], stk[r + 1], stk[r + 2], stk[r + 3], stk[r + 4], stk[r + 5], stk[r + 6], stk[r + 7]); }
        char line[1024]; int p = snprintf(line, sizeof line, "[dm]   %#x backtrace:", t->handle), nf = 0;
        for (int k = 0; k < 64 && fp && nf < 20 && p < (int)sizeof line - 40; k++) {
            module_t *m = module_of((void *)lr);
            if (m) { p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, lr - (uint64_t)m->base); nf++; }
            uint64_t fr[2];
            if (plat_mem_read(fp, fr, 16) || fr[0] <= fp) break;
            fp = fr[0]; lr = fr[1];
        }
        fprintf(stderr, "%s\n", line);
    }
    plat_thread_resume(t->mport);
}
__attribute__((weak)) void dm_audren_dump(void);   // PEANUTS: hle_audren.c (a unit that links this file without it has none)
void svc_thread_dump(void) {
    static const char *kinds[] = {"running/not waiting", "mutex", "condvar", "address", "sync object"};
    int nh = 0; for (int i = 1; i < MAX_H; i++) nh += g_h[i].type != O_FREE;
    fprintf(stderr, "[dm] handle table use %d / %d, threads created so far %llu\n", nh, MAX_H, g_next_id - 0x51);
    fprintf(stderr, "[dm] same-core handoffs %llu, total %.1f ms\n", (unsigned long long)g_preempt_n, g_preempt_ns / 1e6);
    if (dm_audren_dump) dm_audren_dump();   // PEANUTS: the audio renderer's state; its render thread (host-created, listed below) is what a stalled audio clock hangs on
    for (thr_t *t = g_all; t; t = t->all) {
        module_t *m = module_of((void *)t->last_lr);
        // Thread name: SDK ThreadType+0x1a0 is the name pointer (ThreadManager::SetInitialThreadNameUnsafe 0x34a2a4); x2 of CreateThread = ThreadType*
        char nb[32]; const char *nm = thr_name(t, nb, sizeof nb);
        double cpu = -1;
        if (t->mport && !t->exited) { int64_t us = plat_thread_cpu_us(t->mport); if (us >= 0) cpu = us / 1e6; }
        char own[96] = ""; if (t->wkind == 1 && t->waddr) { uint32_t w = 0;   // 0x40000000 | Lock wait: lock word = owner handle | 0x40000000
            if (!plat_mem_read(t->waddr, &w, 4)) snprintf(own, sizeof own, " owner %#x", w & ~WAITERS_BIT); }
        if (t->wkind == 2 && t->waddr) { uint32_t w = 0, k = 0;              // Condition wait: current values of the associated lock word and the condition key (the deadlock dump lacked this item)
            plat_mem_read(t->waddr, &w, 4); plat_mem_read(t->wkey, &k, 4);
            snprintf(own, sizeof own, " lock word %#x condvar key %#llx=%#x wait #%llu", w, t->wkey, k, (unsigned long long)t->wseq); }   // wait #: the order the waiters arrived in, which SignalProcessWideKey wakes them in at equal priority
        uint8_t raw[64];                                                   // Raw 64 bytes of the object being waited on (the structure holding the read-write lock / condition variable): to see the counts and the owner
        int have_raw = (t->wkind == 1 || t->wkind == 2 || t->wkind == 3) && t->waddr && !plat_mem_read(t->waddr & ~0xfull, raw, 64);
        char life[96]; uint64_t nowns = now_ns();
        if (t->exited) snprintf(life, sizeof life, " created at tick %u, exited at tick %u (%.1f s ago)", t->born_tick, t->exit_tick, (nowns - t->exit_ns) / 1e9); else if (!t->born_ns) snprintf(life, sizeof life, " present since process start"); else snprintf(life, sizeof life, " created at tick %u (%.1f s ago)", t->born_tick, (nowns - t->born_ns) / 1e9);
        fprintf(stderr, "[dm] thread %#x '%s'%s priority %d core %d mask %#llx CPU %.2fs svc %llu %s%s%s waits:%s addr=%#llx%s last svc %#x lr=%s+%#llx\n", t->handle, nm, t->host_owned ? " (host-created)" : "", t->prio, t->core, (unsigned long long)t->mask,   // PEANUTS: host-created marked
                cpu, t->nsvc, t->exited ? "exited" : "", t->started ? "" : "not started", life, kinds[t->wkind & 7], t->waddr, own, t->last_svc,
                m ? m->name : "?", m ? t->last_lr - (uint64_t)m->base : t->last_lr);
        if (have_raw) { char hx[200]; int q = 0; for (int i = 0; i < 64; i += 4) q += snprintf(hx + q, sizeof hx - q, "%08x ", *(uint32_t *)(raw + i));
                        fprintf(stderr, "[dm]   %#x waited-for object, 64 bytes from %#llx: %s\n", t->handle, t->waddr & ~0xfull, hx); }
        // PEANUTS begin: what a frozen game's dump did not say (a hunt for a lost wake-up had only "waits: condvar" and "sync object addr=0" to go on).
        //   wait:    how long the thread has waited and with what timeout; for WaitSynchronization each handle, its kind and whether it is signalled now (a waiter
        //            parked on a signalled object is a lost wake-up, there on the page), and a cancel left pending;
        //   sched:   what the same-core handoff makes of the thread: whether it counts as runnable (and why not), whose handoffs it is part of, and the thread its
        //            own handoff is waiting for (a waker held for good shows here);
        //   history: its last synchronisation SVCs, newest first (svc_thread): age, SVC, x0, x1, result, time blocked, who ended the wait (0 = a host thread or
        //            the timeout), threads it woke or moved to a mutex's queue. "0x1d ... made 0" just before the freeze is a signal that reached nobody
        if (!t->exited && t->started) {
            char ln[1500]; int q = 0;
            if (t->wkind) {
                q = snprintf(ln, sizeof ln, "waiting %.3f s, timeout ", (nowns - t->w_t0) / 1e9);
                q += t->w_ns < 0 ? snprintf(ln + q, sizeof ln - q, "none") : snprintf(ln + q, sizeof ln - q, "%.3f ms", t->w_ns / 1e6);
                if (t->wkind == 4) { const uint32_t *whs = t->whs; int whn = t->whn; uint32_t hv[16];
                    if (whn > 16) whn = 16;
                    if (whs && whn > 0 && !plat_mem_read((uint64_t)(uintptr_t)whs, hv, (size_t)whn * 4)) for (int i = 0; i < whn && q < (int)sizeof ln - 80; i++) {
                        unsigned k = hv[i] - 0x1000; int ty = k > 0 && k < MAX_H ? g_h[k].type : -1; void *o = ty > 0 ? g_h[k].obj : NULL;
                        if (ty == O_EVENT_R && o) q += snprintf(ln + q, sizeof ln - q, "; handle %#x event %p signalled %d", hv[i], o, ((event_t *)o)->signaled);
                        else if (ty == O_THREAD && o) q += snprintf(ln + q, sizeof ln - q, "; handle %#x thread exited %d", hv[i], ((thr_t *)o)->exited);
                        else q += snprintf(ln + q, sizeof ln - q, "; handle %#x of no waitable kind (%d)", hv[i], ty); } }
                fprintf(stderr, "[dm]   %#x wait: %s%s\n", t->handle, ln, t->cancel ? "; a cancel is pending" : "");
            }
            q = snprintf(ln, sizeof ln, "%s", thr_runnable(t) ? "runnable" : "not runnable");
            if (t->sleeping) q += snprintf(ln + q, sizeof ln - q, ", sleeping");
            if (t->native_wait) q += snprintf(ln + q, sizeof ln - q, ", in a native wait (depth %d)", t->native_wait);
            if (t->pause_req) q += snprintf(ln + q, sizeof ln - q, ", pause asked for by %s (%s)", t->world ? "a stop of all threads" : "the game", t->paused ? "stopped" : "not stopped yet");
            if (t->host_work && *t->host_work) q += snprintf(ln + q, sizeof ln - q, ", in host GPU work");
            if (t->cancel && !t->wkind) q += snprintf(ln + q, sizeof ln - q, ", a cancel is pending");
            for (int i = 0; i < t->nhand && i < 4; i++) { thr_t *by = t->hand[i].by; int live = 0; uint32_t bh = 0;
                for (thr_t *u = g_all; u; u = u->all) if (u == by) { bh = u->handle; live = atomic_load(&u->hand_epoch) == t->hand[i].epoch; break; }
                q += snprintf(ln + q, sizeof ln - q, ", in the handoff of %#x (%s)", bh, live ? "under way" : "over"); }
            if (t->yield_pending || t->held_by) q += snprintf(ln + q, sizeof ln - q, ", its own handoff %s %#x", t->held_by ? "waits for" : "is pending, last waited for", t->held_by);
            if (t->wkind || !thr_runnable(t) || t->nhand || t->yield_pending || t->held_by || t->cancel) fprintf(stderr, "[dm]   %#x sched: %s\n", t->handle, ln);
            q = 0; ln[0] = 0;
            for (unsigned i = 0; i < 8 && i < t->nhist && q < (int)sizeof ln - 160; i++) { unsigned k = (t->nhist - 1 - i) & 7;
                q += snprintf(ln + q, sizeof ln - q, " | -%.3fs %#x(%#llx, %#llx) = %#x", (nowns - t->hist[k].t) / 1e9, t->hist[k].svc, (unsigned long long)t->hist[k].a0, (unsigned long long)t->hist[k].a1, t->hist[k].res);
                if (t->hist[k].dur) q += snprintf(ln + q, sizeof ln - q, " blocked %.3f ms ended by %#x", t->hist[k].dur / 1e6, t->hist[k].by);
                if (t->hist[k].svc == 0x11 || t->hist[k].svc == 0x1B || t->hist[k].svc == 0x1C || t->hist[k].svc == 0x1D || t->hist[k].svc == 0x35 || t->hist[k].n) q += snprintf(ln + q, sizeof ln - q, " made %u", t->hist[k].n); }
            if (q) fprintf(stderr, "[dm]   %#x history (age, svc(x0, x1) = result; of %u):%s\n", t->handle, t->nhist, ln);
        }
        // PEANUTS end
        // A thread in an SVC: the guest code that called it, from its stack. Engines built without frame pointers (Batman: Arkham Knight's Unreal Engine 3) leave the frame-pointer backtrace
        // at the SVC wrapper, so the words of its stack that point into a module are listed, nearest first, with x19-x28. The gate block's sp (regs[99]) holds the x29 / x30 the block
        // pushed (x30 = the return address into the wrapper's caller, which the backtrace skips: the wrappers are leaf functions), the guest stack at the SVC follows at +16.
        // Read page by page up to the first unreadable one: a thread waiting near its stack top (a shallow worker) has PROT_NONE stack region above it, and one read would fail whole
        uint64_t *sr = atomic_load(&t->svc_regs);
        if (sr && t->wkind) { uint64_t stk[160]; size_t got = 0; uint64_t sa = sr[99], pg = plat_page_size();
            while (got < sizeof stk) { size_t n = sizeof stk - got, room = pg - ((sa + got) & (pg - 1)); if (n > room) n = room;
                if (plat_mem_read(sa + got, (uint8_t *)stk + got, n)) break;
                got += n; }
            if (got >= 16 && atomic_load(&t->svc_regs) == sr) {   // still in that SVC: the words are its stack, not a later frame's
                char sl[1100]; int q = snprintf(sl, sizeof sl, "[dm]   %#x guest stack:", t->handle), nfr = 0;
                for (int i = 0; i < (int)(got / 8) && nfr < 16 && q < (int)sizeof sl - 40; i++) { module_t *m2 = module_of((void *)stk[i]);
                    if (m2 && stk[i] - (uint64_t)m2->base < m2->text_end) { q += snprintf(sl + q, sizeof sl - q, " [%d]%s+%#llx", i * 8, m2->name, stk[i] - (uint64_t)m2->base); nfr++; } }
                q += snprintf(sl + q, sizeof sl - q, " | x19=%#llx x20=%#llx x21=%#llx x22=%#llx x23=%#llx x24=%#llx x25=%#llx x26=%#llx x27=%#llx x28=%#llx", sr[19], sr[20], sr[21], sr[22], sr[23], sr[24], sr[25], sr[26], sr[27], sr[28]);
                fprintf(stderr, "%s\n", sl); } }
        thr_bt(t);
    }
    // Threads created by the host itself (graphics present, audio, movie decoding, etc.): not in the guest thread table, enumerated as mach threads, the first 12 frames symbolized with dladdr
    plat_thread_t *ths; unsigned nth = 0;
    if (!plat_threads(&ths, &nth)) {
        for (unsigned i = 0; i < nth; i++) {
            int guest = 0; for (thr_t *t = g_all; t; t = t->all) if (t->mport == ths[i]) { guest = 1; break; }
            char tname[40] = "";
#if defined(__ANDROID__)
            if (!guest) { char cp[64], nm[32] = ""; snprintf(cp, sizeof cp, "/proc/self/task/%u/comm", (unsigned)ths[i]); int cfd = open(cp, O_RDONLY);   // its name (vk-replay, vk-enc ...), read before it is suspended
              if (cfd >= 0) { ssize_t k = read(cfd, nm, sizeof nm - 1); close(cfd); if (k > 0) { nm[k] = 0; nm[strcspn(nm, "\n")] = 0; snprintf(tname, sizeof tname, " '%s'", nm); } } }
#endif
            if (!guest && ths[i] != plat_thread_self() && !plat_thread_suspend(ths[i])) {
                plat_regs_t st;
                if (!plat_thread_get_regs(ths[i], &st)) {
                    char line[1200]; int p = snprintf(line, sizeof line, "[dm] host thread %#x:", (unsigned)ths[i]);
                    p += snprintf(line + p, sizeof line - p, "%s", tname);
                    uint64_t fp = st.fp, pc = st.pc;
                    for (int k = 0; k < 12 && p < (int)sizeof line - 80; k++) {
                        Dl_info di; module_t *m = module_of((void *)pc);
#if defined(__ANDROID__)
                        if (!m && pc >> 39) pc &= (1ull << 39) - 1;   // a return address signed by pointer authentication: its high bits are the code, not the address (39-bit user addresses)
#endif
                        if (m) p += snprintf(line + p, sizeof line - p, " %s+%#llx", m->name, pc - (uint64_t)m->base);
                        else if (dladdr((void *)pc, &di) && di.dli_sname) p += snprintf(line + p, sizeof line - p, " %s+%#lx", di.dli_sname, (unsigned long)(pc - (uint64_t)di.dli_saddr));
                        else if (dladdr((void *)pc, &di) && di.dli_fname && di.dli_fbase) { const char *b = strrchr(di.dli_fname, '/'); p += snprintf(line + p, sizeof line - p, " %s+%#lx", b ? b + 1 : di.dli_fname, (unsigned long)(pc - (uint64_t)di.dli_fbase)); }   // a stripped library: its offset, for addr2line on the unstripped one
                        else p += snprintf(line + p, sizeof line - p, " %#llx", pc);
                        uint64_t fr[2];
                        if (!fp || plat_mem_read(fp, fr, 16) || fr[0] <= fp) break;
                        fp = fr[0]; pc = fr[1];
                    }
                    fprintf(stderr, "%s\n", line);
                }
                plat_thread_resume(ths[i]);
            }
        }
        plat_threads_release(ths, nth);
    }
}

// Same-core wake handoffs apply to every game. core_preempt additionally checks
// already-runnable peers after every thread SVC; DM_PREEMPT overrides that option.
// These are cooperative boundaries, not an asynchronous guest-core scheduler.
static int svc_thread_impl(int num, uint64_t *regs);
// Yield back-off: on the Switch a yield with nothing else runnable costs nothing, but a guest loop that polls the tick and yields (Three Houses' frame limiter main+0x5be430 waited out each 33 ms frame this way:
// 228,105 yields per frame on an iPhone, a P-core at full clock; a per-build cut in its patches.py now makes it sleep) becomes a host busy spin. A run of yields with no other SVC between them (and no progress, thr_yield) is let through as plain sched_yield for its first 2 ms;
// after that each yield sleeps an eighth of the run so far, between 10 and 250 µs (a 23 ms limiter wait: about 90 sleeps instead of 200k yields, ending at most 250 µs late; idle workers polling for jobs the same).
// The back-off used to start after 200 µs: that also caught Tears of the Kingdom's main thread waiting for its ModuleSystem workers (about 350 yields a frame, runs of a few hundred µs on the
// frame's critical path). A sleep that overran the moment the workers finished pushed frames past 33 ms, and the game then drops itself to present interval 3 (20 fps) for a while:
// Mac frame p95 34.5 → 41 ms with 7 drops per 300 frames; on the iPhone the threads also looked idle to the performance controller, which kept them on efficiency cores at 1.5 GHz.
// Waits under 2 ms are handoffs between threads that do work; waits beyond it are limiters and idle polls. Returns the sleep for a yield whose run started `run_ns` ago (0 = plain yield).
// DM_YIELD_BACKOFF=0 turns it off; DM_YIELD_BACKOFF=<cap µs>[:<start µs>] sets the cap and the run length after which it starts (default 250:2000)
// SEASONS RDR: DM_RDR_SPIN_BACKOFF=1 (read once, default 0). A guest wait spun or sched_yield-ed for its first 2 ms (the back-off's start, DM_SPIN_POLL): a busy core
// that heats the phone and looks busy to the governor. With the switch a wait spins for RDR_SB_SPIN_NS only, then sleeps a step of an eighth of its run so far, between
// 20 and 100 µs, so a wait ends at most about 100 µs (and the timer slack) after its condition holds; from the back-off's start on the plain back-off applies (up to its cap)
enum { RDR_SB_SPIN_NS = 50000, RDR_SB_MIN_NS = 20000, RDR_SB_MAX_NS = 100000 };
int dm_rdr_spin_backoff(void) { static int v = -1; if (v < 0) { const char *e = getenv("DM_RDR_SPIN_BACKOFF"); v = e && atoi(e) != 0; if (v) LOG("DM_RDR_SPIN_BACKOFF: guest waits spin 50 µs, then sleep 20-100 µs steps"); } return v; }
static uint64_t yield_backoff_ns(uint64_t run_ns) {
    static int64_t cap = -1, start = 2000000;
    if (cap < 0) { const char *e = getenv("DM_YIELD_BACKOFF"); cap = 250000;
        if (e && *e) { cap = atoll(e) * 1000; const char *c = strchr(e, ':'); if (c) start = atoll(c + 1) * 1000; }
        if (!cap) LOG("DM_YIELD_BACKOFF=0: no back-off on repeated yields (plain sched_yield spin)"); else if (e && *e) LOG("DM_YIELD_BACKOFF: back off after %lld µs of repeated yields, sleeping at most %lld µs at a time", (long long)(start / 1000), (long long)(cap / 1000)); }
    if (cap && run_ns < (uint64_t)start && run_ns >= RDR_SB_SPIN_NS && dm_rdr_spin_backoff()) {   // SEASONS RDR (above)
        uint64_t s = run_ns / 8; return s < RDR_SB_MIN_NS ? RDR_SB_MIN_NS : s > RDR_SB_MAX_NS ? RDR_SB_MAX_NS : s;
    }
    if (!cap || run_ns < (uint64_t)start) return 0;
    uint64_t s = run_ns / 8; if (s < 10000) s = 10000;
    return s < (uint64_t)cap ? s : (uint64_t)cap;
}
// sched_yield, or a short sleep once the wait has lasted run_ns past the back-off's start
static void yield_for(thr_t *me, uint64_t run_ns) {
    uint64_t bo = yield_backoff_ns(run_ns);
    if (bo) { me->nbackoff++; me->sleeping = 1; if (g_rs_tel) RS_ADD(rs_nsleep); struct timespec ts = {0, (long)bo}; nanosleep(&ts, 0); me->sleeping = 0; }   // SEASONS RDR: counted
    else sched_yield();
}
// One yield SVC of the calling thread (me may be NULL); regs = the guest registers at the SVC.
// A run of yields is a wait only while the loop makes no progress: it also starts again when the caller's callee-saved registers x19–x28 differ from the last yield's. The SDK's
// YieldThread reaches the SVC through tail branches only (SDK 20: nn::os::YieldThread → ThreadManagerImplByHorizon::YieldThread, mov x0,#-1 → the svc stub), so they are the loop's own:
// a poll keeps its pointers and deadline there (Three Houses' limiter: x19 points at the last frame end, x23 is the target, the time passed is in x8; Galaxy 2's Hagi sleep poll keeps
// its state behind x19), while a loop that yields between steps of work moves its counters, and such a yield returns at once, with no host call, as one with no other thread of its
// priority to run does on the Switch. Animal Crossing: New Horizons' SaveProc builds a new island in grid walks that yield once per cell (main+0x157d020, cell x and y in w21 / w20):
// with the back-off each yield slept 250 µs, about 2,600 cells a second, and the screen stayed black with the loading icon for 77 s after the opening movie (now about 10 s).
// Breath of the Wild's PlacementMgr and RadarMgr yield once per item of their batches too (a list pointer and a count move; RadarMgr's batch is 94,263 items, which the back-off
// stretched to about 30 s): standing outdoors on the Mac, CPU energy 0.35–0.74 → 0.21–0.34 W at 60 fps, CPU 76–83% → 96–106% of a core, frame interval p99 19 → 20–21 ms.
// With sched_yield on each such yield (about 200,000 a second) it was 108–121% of a core and 0.38–0.70 W.
// A loop that waits at two yields comes back to the registers of the yield before last: Hades' NetworkPollThread (main+0x27aaa0) yields between its passes (w23 = 0) and once
// in each pass's wait for the nifm request (w23 = 2,000, its retry count), and spun a host core as one that moved on at every yield
static void thr_yield(thr_t *me, const uint64_t *regs) {
    if (!me) { sched_yield(); return; }
    uint64_t y0 = now_ns(), sig = 0xcbf29ce484222325ull;
    for (int i = 19; i <= 28; i++) sig = (sig ^ regs[i]) * 0x100000001b3ull;
    int moved = me->yrun_svc + 1 == me->nsvc && me->yrun_sig != sig && me->yrun_sig2 != sig;   // the loop moved on since its last two yields
    me->nyield++; if (me->yrun_svc + 1 != me->nsvc || moved) me->yrun_t0 = y0; me->yrun_svc = me->nsvc; me->yrun_sig2 = me->yrun_sig; me->yrun_sig = sig;
    if (!moved) yield_for(me, y0 - me->yrun_t0);
    me->poll_ret = now_ns();
    if (me->handle == 0x1001) { g_main_yield_ns += me->poll_ret - y0; g_main_yield_n++; }
}
// Spin waits (patch_nso.py "Spin waits"): a guest loop that polls memory with no SVC, which the rewriter has made go through a spin gate on every pass after the first. On the Switch
// such a poll costs nothing while another thread of its core has work (a higher-priority one preempts it); here it takes a host core from the threads doing the work: Paper Mario:
// The Thousand-Year Door's three job workers (main+0xa8e680) spun at 94% of a core each in Rogueport on an iPhone, which ran at 24 fps. The gate alone slows the poll down, and on the
// Mac that was the whole gain (the workers' CPU fell about tenfold, see docs/development.md): most waits are short handoffs between workers. A wait (passes with no SVC between them
// and at most SPIN_GAP_NS of guest work between two) therefore polls on for its first DM_SPIN_POLL µs (2000, the yield back-off's start), and then sleeps as a run of yields does
// (yield_backoff_ns, DM_YIELD_BACKOFF), which leaves the core to the threads doing the work. A sched_yield on every pass instead (DM_SPIN_POLL=0) raised the Mac's frame p95 by 2-5 ms,
// as a yield there hands the core to other processes. DM_SPIN=0: no sleeps either. gate = the gate's address, site = the loop head (module offset)
#define SPIN_GAP_NS 20000
void dm_spin_wait(uint64_t gate, uint64_t site) {
    static int on = -1; static uint64_t poll_ns;
    if (on < 0) { const char *e = getenv("DM_SPIN"), *p = getenv("DM_SPIN_POLL"); poll_ns = (p && *p ? strtoull(p, 0, 10) : 2000) * 1000; on = !(e && *e && atoi(e) == 0);
                  if (!on) LOG("DM_SPIN=0: spin waits do not yield or sleep"); else if (p && *p) LOG("DM_SPIN_POLL: spin waits poll for %llu µs, then yield", (unsigned long long)(poll_ns / 1000)); }
    thr_t *me = pthread_getspecific(g_keythr);
    if (!me) return;
    uint64_t now = now_ns();
    if (me->srun_svc != me->nsvc || now - me->spin_ret > SPIN_GAP_NS) me->srun_t0 = now;   // a new wait
    me->srun_svc = me->nsvc; me->nspin++;
    if (site != me->spin_site || !me->spin_mod) { const module_t *m = module_of((void *)gate); me->spin_mod = m ? m->name : "?"; me->spin_site = site; }
    if (on && (now - me->srun_t0 >= poll_ns || (now - me->srun_t0 >= RDR_SB_SPIN_NS && dm_rdr_spin_backoff()))) { me->nyield++; yield_for(me, now - me->srun_t0); }   // SEASONS RDR: DM_RDR_SPIN_BACKOFF
    me->spin_ret = now_ns();
}
// Short timed waits as polls. A wait with a timeout under 20 µs (a condition variable, WaitSynchronization or WaitForAddress) that times out is a poll, as a SleepThread that short is
// (case 0x0B): Hyrule Warriors: Definitive Edition (KTGL, SDK 3.5.1) waits out its frames in two such loops, its main thread with TimedWaitEvent(30 ns) and SleepThread(1 µs) in turn
// (main+0x2acdc0; 3,400 passes a frame at 60 fps), its update thread with TimedWaitEvent(500 ns) alone (main+0x2ad224). The waits were SVCs between the yields, so every yield began a new run
// and the back-off never started: 4.6 W of CPU on the Mac in its first battle. Such a wait is now a step of the run of yields: it continues the run when the SVC before it was one of the
// run's steps and under SPIN_GAP_NS of guest work came after it (as for spin waits; a loop that works between its waits starts a new run each time), and once the run has lasted the
// back-off's start its timeout becomes the back-off's sleep (yield_backoff_ns), which, unlike the sleep, ends at once when the wait is signalled. The yields' register test does not
// apply: at the SVC the SDK's own frames hold the time left (SDK 3.5.1 InternalConditionVariableImplByHorizon::TimedWait, x21). → the timeout to wait with
static int64_t poll_wait_begin(int64_t ns) {
    if (ns <= 0 || ns >= 20000 || dm_detclock_enabled()) return ns;
    thr_t *me = pthread_getspecific(g_keythr); if (!me) return ns;
    uint64_t now = now_ns();
    if (me->yrun_svc + 1 != me->nsvc || now - me->poll_ret > SPIN_GAP_NS) me->yrun_t0 = now;   // a new run
    me->yrun_svc = me->nsvc;
    uint64_t bo = yield_backoff_ns(now - me->yrun_t0);
    if (bo <= (uint64_t)ns) return ns;
    me->nyield++; me->nbackoff++;   // counted as a yield that backed off (the power line)
    return (int64_t)bo;
}
// After the wait (ns: the guest's timeout): a signalled wait ends the run, the loop moves on
static void poll_wait_end(int64_t ns, int64_t r) {
    if (ns <= 0 || ns >= 20000 || dm_detclock_enabled()) return;
    thr_t *me = pthread_getspecific(g_keythr); if (!me) return;
    if (r == R_TIMEOUT) me->poll_ret = now_ns(); else me->yrun_svc = 0;
}
// The threads that yielded or passed through spin waits most since the last call (the power line every 300 frames, hle_nvn.c): "handle name N (back-off sleeps M)", at most two,
// N the yields (spin wait passes that yielded among them), with the spin wait passes and the last one's site ("; spin passes K, last at main+0x…")
void dm_yield_top(char *out, size_t n) {
    thr_t *top[2] = {0}; uint64_t d[2] = {0}, b[2] = {0}, s[2] = {0}, r[2] = {0};
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) {
        uint64_t y = t->nyield - t->nyield_seen, bo = t->nbackoff - t->nbackoff_seen, sp = t->nspin - t->nspin_seen, k = y + sp;
        t->nyield_seen = t->nyield; t->nbackoff_seen = t->nbackoff; t->nspin_seen = t->nspin;
        if (k > r[0]) { top[1] = top[0]; d[1] = d[0]; b[1] = b[0]; s[1] = s[0]; r[1] = r[0]; top[0] = t; d[0] = y; b[0] = bo; s[0] = sp; r[0] = k; }
        else if (k > r[1]) { top[1] = t; d[1] = y; b[1] = bo; s[1] = sp; r[1] = k; }
    }
    size_t o = 0; char nb[32];
    for (int i = 0; i < 2 && top[i] && o < n; i++) {
        o += snprintf(out + o, n - o, "%s%#x '%s' %llu times (back-off sleeps %llu", i ? ", " : "", top[i]->handle, thr_name(top[i], nb, sizeof nb), (unsigned long long)d[i], (unsigned long long)b[i]);
        if (o < n && s[i]) o += snprintf(out + o, n - o, "; spin passes %llu, last at %s+%#llx", (unsigned long long)s[i], top[i]->spin_mod, (unsigned long long)top[i]->spin_site);
        if (o < n) o += snprintf(out + o, n - o, ")");
    }
    pthread_mutex_unlock(&G);
    if (!o && n) snprintf(out, n, "none");
}
// CPU time of the guest threads since the last call, by Switch priority band (<= 44: the main thread's level and above; 45-59; >= 60) and the three busiest threads with their priority.
// For the power line (hle_nvn.c power_line): it shows which threads a priority-to-QoS mapping would move and how much CPU they use. secs = the window length
void dm_thread_cpu(char *out, size_t n, double secs) {
    thr_t *top[3] = {0}; double d[3] = {0}, band[3] = {0};
    G_LOCK();
    for (thr_t *t = g_all; t; t = t->all) {
        if (!t->mport || t->exited) continue;
        int64_t cus = plat_thread_cpu_us(t->mport); if (cus < 0) continue;
        uint64_t us = (uint64_t)cus;
        double ms = t->cpu_seen_us && us > t->cpu_seen_us ? (us - t->cpu_seen_us) / 1e3 / secs : 0; t->cpu_seen_us = us;   // ms per second; a thread's first report only takes its baseline
        band[t->prio <= 44 ? 0 : t->prio < 60 ? 1 : 2] += ms;
        for (int i = 0; i < 3; i++) if (ms > d[i]) { for (int j = 2; j > i; j--) { top[j] = top[j - 1]; d[j] = d[j - 1]; } top[i] = t; d[i] = ms; break; }
    }
    size_t o = (size_t)snprintf(out, n, "by guest priority ≤44 %.0f / 45–59 %.0f / ≥60 %.0f ms/s; top: ", band[0], band[1], band[2]); char nb[32];
    for (int i = 0; i < 3 && top[i] && o < n; i++)
        o += (size_t)snprintf(out + o, n - o, "%s%#x '%s' priority %d %.0f ms/s%s", i ? ", " : "", top[i]->handle, thr_name(top[i], nb, sizeof nb), top[i]->prio, d[i], top[i]->host_owned ? " (host-created)" : "");
    if (!top[0] && o < n) snprintf(out + o, n - o, "none");
    pthread_mutex_unlock(&G);
}
// Sleep until dl (host monotonic ns) on time: macOS nanosleep / mach_wait_until carry timer slack; measured, 33 ms sleeps take about 36.4 ms, 5 ms take 6.1 ms, 1 ms take 1.26 ms (the same at any QoS).
// Metroid Dread's sound thread sleeps "33 ms minus this round's work" (main+0xf95b0), and on the host its period became 36.9 ms; cutscenes render a frame whenever the audio play position that thread updates moves, so they ran at about 27 fps (30 on the Switch).
// Each step sleeps only 3/4 of the remaining time (the slack is at most about 25%, so it never oversleeps), looping until within 20 µs: a 33 ms sleep takes about 4 system calls with an error of tens of microseconds, and nothing spins
static void sleep_precise(uint64_t dl) {
    for (int i = 0; i < 16; i++) {
        uint64_t now = now_ns(); if (now + 20000 >= dl) return;
        uint64_t rem = dl - now, s = rem < 100000 ? rem : rem - rem / 4;
        struct timespec ts = {(time_t)(s / 1000000000u), (long)(s % 1000000000u)}; nanosleep(&ts, 0);
    }
}
// A guest thread sleeps ns nanoseconds the way SleepThread does: on the guest clock under the deterministic clock, else on time (sleep_precise). Also for host hooks that stand for a
// call which blocks on hardware (hle_net.c: Poll / Select with nothing to wait on)
int dm_is_guest_thread(void) { return pthread_getspecific(g_keythr) != NULL; }   // a guest thread (a thread record): hle_os.c's suspend gate stops only these
__attribute__((weak)) void dm_guest_suspend_wait(void) {}   // hle_os.c's suspend gate; the unit tests that link this file without it never suspend
void dm_guest_sleep_ns(int64_t ns) {
    if (ns <= 0) return;
    dm_guest_suspend_wait();   // a suspended app does not sleep on host time (hle_os.c dm_guest_suspend); the host hooks that call this are not SVCs
    if (dm_detclock_enabled()) {
        uint64_t deadline = guest_ns() + (uint64_t)ns;
        while (guest_ns() < deadline) { struct timespec ts = {0, 1000000}; nanosleep(&ts, 0); }
        return;
    }
    thr_t *me = pthread_getspecific(g_keythr); if (me) me->sleeping = 1;
    if (g_rs_tel) RS_ADD(rs_nsleep);   // SEASONS RDR: counted
    sleep_precise(now_ns() + (uint64_t)ns);
    if (me) me->sleeping = 0;
}
// PEANUTS begin: each thread's last eight synchronisation SVCs, for the state dump (svc_thread_dump): what it was called with, what it returned, when, how long it
// blocked, who ended the wait, and how many threads it woke or moved to a mutex's queue. A frozen game shows its last steps there: a signal that reached nobody,
// a wait that ended in a timeout, the wait a thread never came back from. Yields and sleeps are left out (a thread that polls would fill the list with them)
static int hist_svc(int num) {
    return num == 0x09 || num == 0x11 || num == 0x12 || num == 0x17 || num == 0x18 || num == 0x19 || num == 0x1A || num == 0x1B || num == 0x1C || num == 0x1D || num == 0x32 || num == 0x34 || num == 0x35;
}
// PEANUTS end
// SEASONS RDR: DM_RDR_SYNC_VERIFY (above): the wait list and the lock / condition words, checked under G after an operation on addr / key (0: none)
static void rs_verify(uint64_t addr, uint64_t key, const char *op) {
    char why[200]; why[0] = 0;
    for (thr_t *w = g_wait; w && !why[0]; w = w->next) {
        if (!w->wkind) snprintf(why, sizeof why, "thread %#x is in the wait list with no wait", w->handle);
        else if (w->woke) snprintf(why, sizeof why, "thread %#x is in the wait list already woken", w->handle);
        for (thr_t *u = w->next; u && !why[0]; u = u->next) if (u == w) snprintf(why, sizeof why, "thread %#x is in the wait list twice", w->handle);
        if (!why[0] && w->wkind == 1 && addr && w->waddr == addr) {
            uint32_t v = ld32(addr);
            if (!(v & WAITERS_BIT) || (v & ~WAITERS_BIT) == w->wtag) snprintf(why, sizeof why, "lock %#llx = %#x with thread %#x (tag %#x) waiting on it", (unsigned long long)addr, v, w->handle, w->wtag);
        }
        if (!why[0] && w->wkind == 2 && key && w->wkey == key && !ld32(key)) snprintf(why, sizeof why, "condition key %#llx = 0 with thread %#x waiting on it", (unsigned long long)key, w->handle);
        if (!why[0] && g_waitq && w->wkind >= 1 && w->wkind <= 4) {   // SEASONS RDR: DM_RDR_WAITQ: in its own bucket
            unsigned b = wq_hash(w->wkind, wq_key(w)); int in = 0; for (thr_t *u = g_wq[b]; u && !in; u = u->qnext) in = u == w;
            if (w->qb != (int)b + 1 || !in) snprintf(why, sizeof why, "thread %#x (kind %d) is not in its wait bucket", w->handle, w->wkind);
        }
    }
    if (!why[0] && g_waitq) {   // SEASONS RDR: DM_RDR_WAITQ: nothing in the buckets that is not waiting
        int nb = 0, nl = 0; for (int b = 0; b < WQ_N; b++) for (thr_t *u = g_wq[b]; u; u = u->qnext) nb++;
        for (thr_t *w = g_wait; w; w = w->next) if (w->wkind >= 1 && w->wkind <= 4) nl++;
        if (nb != nl) snprintf(why, sizeof why, "%d threads in the wait buckets, %d waiting", nb, nl);
    }
    if (why[0]) { uint64_t n = atomic_fetch_add(&rs_vbad, 1); if (n < 16 || !(n & (n - 1))) LOG("[RED] [rdr-sync] verify after %s: %s (%llu mismatches so far)", op, why, (unsigned long long)n + 1); }
}
static const char *rs_svc_name(int n) {
    switch (n) {
    case 0x08: return "CreateThread"; case 0x09: return "StartThread"; case 0x0A: return "ExitThread"; case 0x0B: return "SleepThread/yield"; case 0x0C: return "GetThreadPriority";
    case 0x0D: return "SetThreadPriority"; case 0x0E: return "GetThreadCoreMask"; case 0x0F: return "SetThreadCoreMask"; case 0x10: return "GetCurrentProcessorNumber";
    case 0x11: return "SignalEvent"; case 0x12: return "ClearEvent"; case 0x16: return "CloseHandle"; case 0x17: return "ResetSignal"; case 0x18: return "WaitSynchronization";
    case 0x19: return "CancelSynchronization"; case 0x1A: return "ArbitrateLock"; case 0x1B: return "ArbitrateUnlock"; case 0x1C: return "WaitProcessWideKeyAtomic";
    case 0x1D: return "SignalProcessWideKey"; case 0x25: return "GetThreadId"; case 0x32: return "SetThreadActivity"; case 0x33: return "GetThreadContext3";
    case 0x34: return "WaitForAddress"; case 0x35: return "SignalToAddress"; case 0x45: return "CreateEvent"; default: return NULL;
    }
}
static void rs_site_name(uint64_t lr, char *o, size_t on) {   // module+offset (symbol+offset)
    module_t *m = module_of((void *)lr);
    if (!m) { snprintf(o, on, "%#llx", (unsigned long long)lr); return; }
    uint64_t off = lr - (uint64_t)(uintptr_t)m->base; const char *best = NULL; uint64_t bv = 0;
    if (m->symtab && m->strtab) for (unsigned i = 0; i < m->nsym; i++) { const Elf64_Sym *s = &m->symtab[i];
        if ((s->st_info & 0xf) != 2 || !s->st_value || s->st_value > off || s->st_value < bv) continue;
        if (s->st_size && off >= s->st_value + s->st_size) continue;
        bv = s->st_value; best = m->strtab + s->st_name; }
    if (best) snprintf(o, on, "%s+%#llx (%s+%#llx)", m->name, (unsigned long long)off, best, (unsigned long long)(off - bv));
    else snprintf(o, on, "%s+%#llx", m->name, (unsigned long long)off);
}
// SEASONS RDR [engine] (SZNSxAtlas K): DM_RDR_SYNC_ATTR's line every 300 frames (hle_nvn.c power_line), per frame since the last
void dm_rdr_sync_attr_report(uint64_t frame) {
    if (!g_sattr) return;
    static uint64_t pf, pg[SA_N0], po[3][SA_OUTS], pl[SA_LATS], plns;
    uint64_t g[SA_N0], o[3][SA_OUTS], l[SA_LATS], lns = atomic_load(&sa_lat_ns);
    for (int i = 0; i < SA_N0; i++) g[i] = atomic_load(&sa_g[i]);
    for (int k = 0; k < 3; k++) for (int i = 0; i < SA_OUTS; i++) o[k][i] = atomic_load(&sa_out[k][i]);
    for (int i = 0; i < SA_LATS; i++) l[i] = atomic_load(&sa_lat[i]);
    if (pf && frame > pf) {
        double nf = (double)(frame - pf); char b[3][200]; const char *nm[3] = {"lock", "condition", "other"};
        for (int k = 0; k < 3; k++) snprintf(b[k], sizeof b[k], "%s: spin %.1f, slept <20us %.1f, 20-100us %.1f, 0.1-1ms %.1f, >1ms %.1f, timed out %.1f", nm[k],
            (o[k][0] - po[k][0]) / nf, (o[k][1] - po[k][1]) / nf, (o[k][2] - po[k][2]) / nf, (o[k][3] - po[k][3]) / nf, (o[k][4] - po[k][4]) / nf, (o[k][5] - po[k][5]) / nf);
        uint64_t nl = l[0] + l[1] + l[2] - pl[0] - pl[1] - pl[2];
        LOG("[rdr-syncattr] per frame: G taken at once %.1f, in the spin %.1f, after a kernel wait %.1f; re-taken after a woken spin: at once %.1f, spin %.1f, kernel %.1f; "
            "blocks %s; %s; %s; wake to G again %.1f a frame: <20us %.1f, 20-100us %.1f, longer %.1f, %.1f us average",
            (g[0] - pg[0]) / nf, (g[1] - pg[1]) / nf, (g[2] - pg[2]) / nf, (g[3] - pg[3]) / nf, (g[4] - pg[4]) / nf, (g[5] - pg[5]) / nf, b[0], b[1], b[2],
            nl / nf, (l[0] - pl[0]) / nf, (l[1] - pl[1]) / nf, (l[2] - pl[2]) / nf, nl ? (lns - plns) / 1e3 / (double)nl : 0);
    }
    pf = frame; memcpy(pg, g, sizeof pg); memcpy(po, o, sizeof po); memcpy(pl, l, sizeof pl); plns = lns;
}
// Every 300 frames (vka_rdr.c summary, with DM_RDR_TELEMETRY=1): the [rdr-sync] lines, per frame since the last
void dm_rdr_sync_report(uint64_t frame, int first) {
    if (!g_rs_tel) return;
    static uint64_t pf, pn[RS_N], pns[RS_N], psl[RS_N], pgc[RS_N], po, pv[20], psn[RS_SITES];
    _Atomic uint64_t *vv[20] = {&rs_lock_now, &rs_lock_wait, &rs_unl_free, &rs_unl_hand, &rs_cv_direct, &rs_cv_requeue, &rs_sig_asleep, &rs_sig_awake, &rs_sig_skip,
                                &rs_lat_ns, &rs_lat_n, &rs_spin_ok, &rs_spin_fail, &rs_spin_tns, &rs_cvsleep, &rs_nsleep, &rs_vbad, &rs_gcont[0], &rs_other, &rs_lat_max};
    uint64_t v[20]; for (int i = 0; i < 20; i++) v[i] = atomic_load(vv[i]);
    uint64_t n[RS_N], ns[RS_N], sl[RS_N], gc[RS_N]; for (int i = 0; i < RS_N; i++) { n[i] = atomic_load(&rs_n[i]); ns[i] = atomic_load(&rs_ns[i]); sl[i] = atomic_load(&rs_sleep[i]); gc[i] = atomic_load(&rs_gcont[i]); }
    if (!first && frame > pf) {
        double nf = (double)(frame - pf); char line[1800]; size_t o = 0; uint64_t tot = 0, totsl = 0, totgc = 0;
        int ord[RS_N], k = 0; for (int i = 1; i < RS_N; i++) if (n[i] > pn[i]) ord[k++] = i;
        for (int a = 0; a < k; a++) for (int b = a + 1; b < k; b++) if (n[ord[b]] - pn[ord[b]] > n[ord[a]] - pn[ord[a]]) { int x = ord[a]; ord[a] = ord[b]; ord[b] = x; }
        for (int j = 0; j < k && o + 1 < sizeof line; j++) { int i = ord[j]; uint64_t c = n[i] - pn[i]; const char *nm = rs_svc_name(i); char nb[16]; if (!nm) { snprintf(nb, sizeof nb, "svc %#x", i); nm = nb; }
            tot += c; totsl += sl[i] - psl[i]; totgc += gc[i] - pgc[i];
            o += (size_t)snprintf(line + o, sizeof line - o, "%s %s %.0f (slept %.0f, G contended %.0f", j ? ";" : "", nm, c / nf, (sl[i] - psl[i]) / nf, (gc[i] - pgc[i]) / nf);
            if (g_rs_full && o + 1 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, ", %.1f us a call", c ? (ns[i] - pns[i]) / 1e3 / c : 0);
            if (o + 1 < sizeof line) o += (size_t)snprintf(line + o, sizeof line - o, ")"); }
        LOG("[rdr-sync] per frame: %.0f thread and synchronisation SVCs, %.0f of them slept, G contended in %.0f (+%.0f outside an SVC); other SVCs %.0f; by kind:%s",
            tot / nf, totsl / nf, totgc / nf, (v[17] - pv[17]) / nf, (v[18] - pv[18]) / nf, line);
        double sa = (v[6] - pv[6]) / nf, sw = (v[7] - pv[7]) / nf, ss = (v[8] - pv[8]) / nf, so = (v[11] - pv[11]) / nf, sf = (v[12] - pv[12]) / nf;
        LOG("[rdr-sync] per frame: ArbitrateLock answered at once %.0f, waited %.0f; ArbitrateUnlock with no waiter %.0f, handed to a waiter %.0f; signalled condition waiters "
            "given their lock at once %.0f, queued behind a taken lock (convoy) %.0f; wakes of threads asleep %.0f (futex wake), of threads not asleep %.0f signalled for nothing, "
            "%.0f not signalled (DM_RDR_COND_SIGNAL / DM_RDR_LOCK_SPIN); state changes to sleeping: %.0f condition waits, %.0f nanosleeps; spins (DM_RDR_LOCK_SPIN) woken %.0f, "
            "slept after %.0f, %.1f us a spin%s; verify mismatches %llu",
            (v[0] - pv[0]) / nf, (v[1] - pv[1]) / nf, (v[2] - pv[2]) / nf, (v[3] - pv[3]) / nf, (v[4] - pv[4]) / nf, (v[5] - pv[5]) / nf, sa, sw, ss, (v[14] - pv[14]) / nf,
            (v[15] - pv[15]) / nf, so, sf, so + sf > 0 ? (v[13] - pv[13]) / 1e3 / ((so + sf) * nf) : 0, "", (unsigned long long)v[16]);
        if (g_rs_full) LOG("[rdr-sync] wake-up latency (wake to running again under G): %.1f us average over %.0f wakes a frame, longest %.1f us since start",
                           v[10] > pv[10] ? (v[9] - pv[9]) / 1e3 / (double)(v[10] - pv[10]) : 0, (v[10] - pv[10]) / nf, v[19] / 1e3);
        int top[12], nt = 0;   // call sites by calls since the last report
        for (int i = 0; i < RS_SITES; i++) { uint64_t c = atomic_load(&rs_site_n[i]) - psn[i]; if (!c) continue;
            int j = nt < 12 ? nt++ : 11; if (j == 11 && nt == 12 && c <= atomic_load(&rs_site_n[top[11]]) - psn[top[11]]) continue;
            top[j] = i; for (; j > 0 && atomic_load(&rs_site_n[top[j]]) - psn[top[j]] > atomic_load(&rs_site_n[top[j - 1]]) - psn[top[j - 1]]; j--) { int x = top[j]; top[j] = top[j - 1]; top[j - 1] = x; } }
        o = 0;
        for (int j = 0; j < nt && o + 1 < sizeof line; j++) { int i = top[j]; uint64_t key = atomic_load(&rs_site_k[i]); char nm[160]; rs_site_name(key & 0x00ffffffffffffffull, nm, sizeof nm);
            const char *sn = rs_svc_name((int)(key >> 56)); char nb[16]; if (!sn) { snprintf(nb, sizeof nb, "svc %#x", (int)(key >> 56)); sn = nb; }
            o += (size_t)snprintf(line + o, sizeof line - o, "%s %s from %s %.0f", j ? ";" : "", sn, nm, (atomic_load(&rs_site_n[i]) - psn[i]) / nf); }
        if (nt) LOG("[rdr-sync] top call sites per frame:%s", line);
    }
    for (int i = 0; i < RS_SITES; i++) psn[i] = atomic_load(&rs_site_n[i]);
    pf = frame; memcpy(pn, n, sizeof pn); memcpy(pns, ns, sizeof pns); memcpy(psl, sl, sizeof psl); memcpy(pgc, gc, sizeof pgc); memcpy(pv, v, sizeof pv); (void)po;
}
int svc_thread(int num, uint64_t *regs) {
    // PEANUTS: the call's arguments, before the result overwrites them (the history above)
    thr_t *hme = hist_svc(num) ? pthread_getspecific(g_keythr) : NULL; uint64_t ha0 = regs[0], ha1 = regs[1]; uint32_t hn0 = 0;
    if (hme) { hn0 = hme->nmade; hme->w_dur = 0; hme->woke_by = 0; }
    thr_t *rme = g_rs_tel ? pthread_getspecific(g_keythr) : NULL; uint64_t rlr = regs[30], rt0 = g_rs_full ? now_ns() : 0;   // SEASONS RDR: [rdr-sync]
    if (rme) { rme->slept = 0; t_rs_svc = num; }
    int r = svc_thread_impl(num, regs);
    if (t_pub || t_g_dropped) {   // SEASONS RDR (SZNSxAtlas K): DM_RDR_WAIT_DIRECT: every grant is published by its SVC's own unlock; this would be a path that missed it
        static _Atomic int said; if (!atomic_exchange(&said, 1)) LOG("[RED] [rdr-sync] DM_RDR_WAIT_DIRECT: svc %#x left with %s", num, t_pub ? "unpublished grants (published now)" : "G already let go by a direct wait");
        if (t_pub) pub_flush(); t_g_dropped = 0;
    }
    if (g_rs_tel) {   // SEASONS RDR: [rdr-sync]: counted by kind (the thread SVCs this file answers; the others only as a total) and by call site
        if (r && num > 0 && num < RS_N) { RS_ADD(rs_n[num]); if (rt0) atomic_fetch_add_explicit(&rs_ns[num], now_ns() - rt0, memory_order_relaxed);
                                          int sl = rme && rme->slept; if (sl) RS_ADD(rs_sleep[num]); if (rme) rs_site(num, rlr, sl); }
        else if (!r) RS_ADD(rs_other);
        t_rs_svc = 0;
    }
    if (hme) {   // PEANUTS: written by the thread itself, read by the dump without a lock (a line of it may be half new)
        unsigned k = hme->nhist++ & 7;
        hme->hist[k].t = now_ns(); hme->hist[k].a0 = ha0; hme->hist[k].a1 = ha1; hme->hist[k].dur = hme->w_dur; hme->hist[k].res = (uint32_t)regs[0];
        hme->hist[k].by = hme->woke_by; hme->hist[k].svc = (uint16_t)num; hme->hist[k].n = (uint16_t)(hme->nmade - hn0);
    }
    thr_t *me = pthread_getspecific(g_keythr);
    // The default path hands off only after a wake. The optional broader mode
    // also checks peers that were already runnable, without serializing every
    // game's SVCs behind unrelated busy workers by default.
    if (me && (g_core_preempt || me->yield_pending)) {
        uint64_t t0 = now_ns(); int w = dm_yield_to_core_peers(g_core_preempt);
        if (w) { g_preempt_n++; g_preempt_ns += now_ns() - t0; }
    }
    if (me) { me->yield_pending = 0; me->hand_epoch++; }   // the handoff is complete: threads this one made runnable no longer hold it
    return r;
}
static int svc_thread_impl(int num, uint64_t *regs) {
    { thr_t *me = pthread_getspecific(g_keythr); if (me) { me->last_svc = num; me->last_lr = regs[30]; me->nsvc++; } }
    if (g_flag.thr && num != 0x0B) { thr_t *me = pthread_getspecific(g_keythr); LOG("[%#x] svc %#x x0=%#llx x1=%#llx x2=%#llx x3=%#llx", me ? me->handle : 0, num, regs[0], regs[1], regs[2], regs[3]); }
    switch (num) {
    case 0x08: {  // CreateThread(→w1 handle; x1 entry, x2 argument, x3 stack top, w4 priority, w5 core)
        thr_t *t = calloc(1, sizeof *t);
        wait_cv_init(&t->cv); pthread_cond_init(&t->pcv, NULL);   // PEANUTS: wait_cv_init (WAIT_CLOCK)
        t->entry = regs[1]; t->arg = regs[2]; t->stack_top = regs[3] & ~0xFull;
        // Core -2 (IdealCoreUseProcessValue) = the process's default ideal core (0 for this game), with an affinity mask of just that core - as in the Horizon kernel. It used to be recorded as -2 and GetCurrentProcessorNumber answered -2;
        //   SMBW's font engine picks its per-core engine slot by the current core number and crashed indexing with -2 (main +0x107dbc0, SequenceBackgroundWorker thread)
        t->prio = (int)regs[4]; t->core = (int)regs[5] >= 0 ? (int)regs[5] : 0; t->mask = 1ull << t->core;
        t->born_ns = now_ns(); t->born_tick = dm_thread_tick_fn ? dm_thread_tick_fn() : 0;
        G_LOCK(); t->handle = h_new(O_THREAD, t); t->id = g_next_id++; pthread_mutex_unlock(&G);
        pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 1 << 20);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);   // Host resources are reclaimed on exit (the guest waits through the handle, no join)
        pthread_t pt; if (pthread_create(&pt, &a, thread_main, t)) die("pthread_create");
        pthread_attr_destroy(&a);
        // pthread_create writes its output without G; publish that value and the registry link together.
        G_LOCK(); t->pt = pt; t->all = g_all; g_all = t; pthread_mutex_unlock(&G);
        if (g_flag.thr) LOG("CreateThread h=%#x entry=%#llx arg=%#llx sp=%#llx prio=%d core=%d", t->handle, t->entry, t->arg, t->stack_top, t->prio, t->core);
        regs[0] = 0; regs[1] = t->handle; return 1;
    }
    case 0x09: {  // StartThread(w0)
        G_LOCK();
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        if (t) {
            t->started = 1; pthread_cond_signal(&t->cv); note_runnable(t);
            thr_t *self = pthread_getspecific(g_keythr);
            if (self && self->yield_pending) { t->start_by = self; t->start_epoch = atomic_load(&self->hand_epoch); }   // this start holds its caller: dm_thread_service_request
        }
        pthread_mutex_unlock(&G);
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
    case 0x0A: thread_exit(cur()); return 1;
    case 0x0B: {  // SleepThread(x0 ns); 0/-1/-2 = the various kinds of yield
        int64_t ns = (int64_t)regs[0];
        // A sleep, and YieldToAnyThread (-2), which takes the thread off its core so that lower-priority threads run there, end its part in a handoff;
        // the other yields (0, -1) pass the core only to threads of its own priority or higher
        if (ns > 0 || ns == -2) { thr_t *me = pthread_getspecific(g_keythr); if (me && me->nhand) { G_LOCK(); hand_leave(me); pthread_mutex_unlock(&G); } }
        if ((ns > 0 && dm_detclock_enabled()) || ns >= 20000) {   // SEASONS RDR: the sleep timed only for the long-frame log (g_lf_diag); the sleep itself unchanged
            if (!g_lf_diag) dm_guest_sleep_ns(ns);
            else { uint64_t t0 = now_ns(); dm_guest_sleep_ns(ns); thr_t *me = pthread_getspecific(g_keythr); if (me) me->gsl_ns += now_ns() - t0; } }
        // Yield (0 / -1 / -2), and sleeps shorter than 20 µs, which sleep_precise would return from at once: Super Mario Galaxy's Hagi polls with SleepThread(100 ns) (main+0x517c),
        // which kept a core at 100% (1.4 billion calls in 200 s); as yields they get the back-off below.
        // Count and time of the main thread's yields are recorded: a render task graph's "wait for everything to finish" is often pure polling + yield; measure how much of a frame it takes
        else thr_yield(pthread_getspecific(g_keythr), regs);
        return 1;
    }
    case 0x0C: { G_LOCK(); thr_t *t = h_get((uint32_t)regs[1], O_THREAD);
        regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? (uint64_t)t->prio : 0; pthread_mutex_unlock(&G); return 1; }
    case 0x0D: { G_LOCK(); thr_t *t = h_get((uint32_t)regs[0], O_THREAD);   // SetThreadPriority; under DM_QOS_MAP the class follows (now on the calling thread, else at the target's next SVC)
        if (t) { t->prio = (int)regs[1]; if (g_qos_map) { if (t == cur()) qos_apply(t); else atomic_store(&t->qos_pending, 1); } }
        regs[0] = t ? 0 : R_BAD_HANDLE; pthread_mutex_unlock(&G); return 1; }
    case 0x0E: { thr_t *t = h_get((uint32_t)regs[2], O_THREAD);
                 regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? (uint64_t)(uint32_t)t->core : 0; regs[2] = t ? t->mask : 0; return 1; }
    case 0x0F: {  // SetThreadCoreMask(w0, w1 ideal core, x2 mask): -2 = use the process default (ideal core 0, mask of just that core), -1 = don't care, -3 = leave the ideal core unchanged (as in the Horizon kernel); the host only keeps the bookkeeping
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        if (t) { int c = (int)regs[1]; if (c >= 0) t->core = c; if (c == -2) { t->core = 0; t->mask = 1; } else if (regs[2]) t->mask = regs[2];
            // The ideal core is not in the new mask (-2/-3 keep the ideal core but pin the thread to other cores): as in Horizon, move the ideal core to the lowest core in the mask.
            // Otherwise GetCurrentProcessorNumber reports core 0 even for threads pinned to cores 1 / 2, and a job system with per-core queues (SMBW's BaseProcExecutor) takes core 0's work while nobody drains the queues of cores 1 / 2
            if (t->mask && (t->core < 0 || !(t->mask >> t->core & 1))) t->core = __builtin_ctzll(t->mask); }
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
    case 0x10: { thr_t *t = cur(); int c = t->core;   // The current core number is always 0..2 (never negative); a thread with no ideal core reports the lowest core its mask allows, not core 0 outside it
                 regs[0] = (uint64_t)(uint32_t)(c >= 0 ? c : t->mask ? __builtin_ctzll(t->mask) : 0); return 1; }
    case 0x32: {  // SetThreadActivity(w0 thread, w1 0 runnable / 1 paused): see "Pausing threads" above
        thr_t *me = cur(); int act = (int)regs[1];
        G_LOCK();
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD); int64_t r = 0;
        if (!t) r = R_BAD_HANDLE;
        else if (t == me) r = R_BAD_STATE;
        else if (act == 1) {
            atomic_store(&t->pause_req, 1);
            t->world = 0;   // PEANUTS: the game's own pause takes the thread over from a stop of all threads under way (dm_guest_stop_all), whose end then leaves it paused
            int st = atomic_fetch_or(&t->svc_state, 2);
            // PEANUTS(upstream-candidate): the flag is set from what holds now, not left as an earlier pause had it. An SVC's exit clears it only on its slow path
            // (thr_svc_leave), so after "paused inside an SVC, resumed before the SVC ended" it stayed 1 and the next pause took a running thread for a stopped one.
            // ctx_ok: still held in the pause signal's handler (a stop of all threads that is ending, or one that just handed the thread over)
            t->paused = !t->started || t->exited || (st & 1) || t->ctx_ok;
            uint64_t t0 = now_ns(); int warned = 0;
            while (!t->paused && !t->exited) {
                pthread_mutex_unlock(&G); pthread_kill(t->pt, SIGUSR2); G_LOCK();
                if (t->paused || t->exited) break;
                struct timespec dl; clock_gettime(CLOCK_REALTIME, &dl); dl.tv_nsec += 100000; if (dl.tv_nsec >= 1000000000) { dl.tv_sec++; dl.tv_nsec -= 1000000000; }
                pthread_cond_timedwait(&t->pcv, &G, &dl);
                if (!warned && now_ns() - t0 > 1000000000ull) { warned = 1; LOG("[RED] thread %#x still not suspended after more than 1 second (stuck in host code?)", t->handle); }
            }
        } else { atomic_store(&t->pause_req, 0); atomic_fetch_and(&t->svc_state, ~2); pthread_cond_broadcast(&t->pcv); }
        pthread_mutex_unlock(&G);
        { static int n; if (n++ < 4) LOG("SetThreadActivity %#x → %s (%s)", (uint32_t)regs[0], act ? "pause" : "resume", r ? "failed" : "ok"); }
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x33: {  // GetThreadContext3(x0 out ThreadContext*, w1 thread): only for stopped threads
        G_LOCK();
        thr_t *t = h_get((uint32_t)regs[1], O_THREAD); int64_t r = 0;
        if (!t) r = R_BAD_HANDLE;
        else if (!t->paused) r = R_BAD_STATE;
        else ctx_fill(t, (hz_ctx_t *)regs[0]);
        pthread_mutex_unlock(&G);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x25: { thr_t *t = h_get((uint32_t)regs[1], O_THREAD); regs[0] = t ? 0 : R_BAD_HANDLE; regs[1] = t ? t->id : 0; return 1; }

    case 0x1A: {  // ArbitrateLock(w0 owner handle, x1 address, w2 this thread's tag)
        thr_t *t = cur(); uint64_t addr = regs[1];
        // SEASONS RDR [engine] (SZNSxAtlas): DM_RDR_SYNC_FAST=1 (read once, default 0). The kernel waits only while the lock word still reads owner | waiters
        // and answers 0 at once otherwise (the guest then retries in user mode). The word changes only by the guest's own atomics and by the hand-off under G
        // (lock_handoff, lock_acquire_for); a read before G that already differs is a moment the kernel's own comparison could have seen, so that answer is the
        // same and needs no G (39 of RDR's 267 ArbitrateLocks a frame). A read that matches goes on as before and compares again under G
        if (g_rs_fast && ld32(addr) != ((uint32_t)regs[0] | WAITERS_BIT)) { if (g_rs_tel) RS_ADD(rs_lock_now); regs[0] = 0; return 1; }
        G_LOCK(); SIG_DEFER_BEGIN();   // SEASONS RDR: DM_RDR_SIG_DEFER
        int64_t r = 0;
        if (ld32(addr) == ((uint32_t)regs[0] | WAITERS_BIT)) { t->waddr = addr; t->wtag = (uint32_t)regs[2];
            // Under DM_QOS_MAP the owner runs at least at this thread's class until the lock is handed over (the Horizon kernel lends the waiter's priority the same way): a user-interactive
            // waiter is never held up by a utility-class owner on a slow core
            thr_t *o = g_qos_map ? h_peek((uint32_t)regs[0], O_THREAD) : NULL;
            void *ov = o && o->pt && !o->exited && t->qos > o->qos ? plat_qos_override_start(o->pt, (plat_qos_t)t->qos) : NULL;
            r = block(t, 1, -1);
            if (ov) plat_qos_override_end(ov); if (g_rs_tel) RS_ADD(rs_lock_wait); }
        else if (g_rs_tel) RS_ADD(rs_lock_now);   // SEASONS RDR: the lock word changed before the SVC: answered at once
        G_RELEASE_AFTER_BLOCK(rs_verify(addr, 0, "ArbitrateLock"));   // SEASONS RDR (SZNSxAtlas K): G may already be let go (DM_RDR_WAIT_DIRECT)
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x1B: G_LOCK(); SIG_DEFER_BEGIN(); lock_handoff(regs[0]); if (g_rs_verify) rs_verify(regs[0], 0, "ArbitrateUnlock"); G_UNLOCK_SIG(); regs[0] = 0; return 1;   // SEASONS RDR: DM_RDR_SIG_DEFER
    case 0x1C: {  // WaitProcessWideKeyAtomic(x0 lock address, x1 condition key, w2 tag, x3 timeout)
        thr_t *t = cur(); uint64_t addr = regs[0], key = regs[1];
        G_LOCK(); SIG_DEFER_BEGIN();   // SEASONS RDR: DM_RDR_SIG_DEFER
        // The order matters: first set the condition key = 1, then release the mutex. The SDK's InternalConditionVariable::Signal first reads the condition key in user mode, and does not issue svc 0x1D if it is 0;
        // grabbing the mutex in user mode does not go through G either. It used to do lock_handoff first and set the key after: after the release and before the key was set, another thread could grab the lock in user mode, change the condition, read key 0 and not wake anyone,
        // and this thread would then link itself in and wait forever (under parallel load the resource table read-write lock main+0x320e5e0 deadlocked: reader count 0, lock free, writer condition key 1, writer still waiting).
        // Linking into the wait chain happens inside block, still holding G: svc 0x1D has to take G, so it cannot land before this
#ifdef DM_TEST_HOOKS
#define CV_TEST_HOOK() { extern void (*dm_test_cv_after_release)(void); if (dm_test_cv_after_release) dm_test_cv_after_release(); }   // Unit test: right after releasing the lock, before linking into the wait chain
#else
#define CV_TEST_HOOK()
#endif
#ifndef DM_TEST_CV_OLD_ORDER
        st32(key, 1);
        t->wkey = key; t->waddr = addr; t->wtag = (uint32_t)regs[2];
        lock_handoff(addr); CV_TEST_HOOK();
#else   // Negative control for the unit test t_condvar only: restores the pre-fix order "release the lock first, set the key after"
        lock_handoff(addr); CV_TEST_HOOK();
        st32(key, 1);
        t->wkey = key; t->waddr = addr; t->wtag = (uint32_t)regs[2];
#endif
        int64_t r = block(t, 2, poll_wait_begin((int64_t)regs[3]));   // Timeout: the lock is not re-acquired (user mode takes it itself)
        G_RELEASE_AFTER_BLOCK(rs_verify(addr, key, "WaitProcessWideKeyAtomic"));   // SEASONS RDR (SZNSxAtlas K): (as ArbitrateLock)
        poll_wait_end((int64_t)regs[3], r);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x1D: {  // SignalProcessWideKey(x0 condition key, w1 count, <=0 all)
        uint64_t key = regs[0]; int cnt = (int)regs[1], n = 0;
        G_LOCK(); SIG_DEFER_BEGIN();   // SEASONS RDR: DM_RDR_SIG_DEFER
        int left = 0;
        if (g_pick_once) {   // SEASONS RDR (SZNSxAtlas K): DM_RDR_PICK_ONCE: whether a waiter is left comes from the last walk (lock_acquire_for changes only the picked one)
            int more = 0; thr_t *w;
            for (;;) {
                if (cnt > 0 && n >= cnt) { left = more; break; }
                if (!(w = pick_more(2, key, &more))) { left = 0; break; }
                lock_acquire_for(w, w->waddr, w->wtag); n++;
            }
            if (g_rs_verify) { int l2 = 0; for (thr_t *t = g_wait; t; t = t->next) if (t->wkind == 2 && t->wkey == key) { l2 = 1; break; }
                if (l2 != left) { uint64_t c = atomic_fetch_add(&rs_vbad, 1); if (c < 16) LOG("[RED] [rdr-sync] DM_RDR_PICK_ONCE: key %#llx left %d, the second walk %d", (unsigned long long)key, left, l2); } }
        } else {
        for (thr_t *w; (cnt <= 0 || n < cnt) && (w = pick(2, key)); n++) lock_acquire_for(w, w->waddr, w->wtag);   // In kernel order; once turned into a lock wait or woken it is no longer kind 2
        if (g_waitq) { for (thr_t *w = wq_first(2, key); w; w = w->qnext) if (wq_match(w, 2, key)) { left = 1; break; } }   // SEASONS RDR: DM_RDR_WAITQ
        else for (thr_t *w = g_wait; w; w = w->next) if (w->wkind == 2 && w->wkey == key) { left = 1; break; }
        }
        if (!left) st32(key, 0);
        if (g_rs_verify) rs_verify(0, key, "SignalProcessWideKey");
        G_UNLOCK_SIG();
        regs[0] = 0; return 1;
    }

    case 0x34: {  // WaitForAddress(x0 address, w1 type, x2 value, x3 timeout): 0 wait if less than, 1 decrement if less than then wait, 2 wait if equal, 3 wait if the 64-bit value is equal
        // (Horizon 18; SDK 19's nn::os::WaitForAddress(const long*, long) uses it, which before fell into the 32-bit less-than test)
        thr_t *t = cur(); uint64_t addr = regs[0]; int type = (int)regs[1]; int32_t val = (int32_t)regs[2];
        G_LOCK();
        int64_t r; uint32_t v = ld32(addr);
        int ok = type == 3 ? ld64(addr) == regs[2] : type == 2 ? (int32_t)v == val : (int32_t)v < val;
        if (ok && type == 1) { while (!cas32(addr, &v, v - 1)) if (!((int32_t)v < val)) { ok = 0; break; } }
        if (!ok) r = R_BAD_STATE;
        else { t->waddr = addr; r = block(t, 3, poll_wait_begin((int64_t)regs[3])); }
        pthread_mutex_unlock(&G);
        if (ok) poll_wait_end((int64_t)regs[3], r);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x35: {  // SignalToAddress(x0 address, w1 type, w2 value, w3 count): 0 wake, 1 increment if equal and wake, 2 if equal modify the value by waiter count and wake
        uint64_t addr = regs[0]; int type = (int)regs[1]; int32_t val = (int32_t)regs[2]; int cnt = (int)regs[3];
        G_LOCK();
        int nw = 0;
        if (g_waitq) { for (thr_t *w = wq_first(3, addr); w; w = w->qnext) if (wq_match(w, 3, addr)) nw++; }   // SEASONS RDR: DM_RDR_WAITQ
        else for (thr_t *w = g_wait; w; w = w->next) if (w->wkind == 3 && w->waddr == addr) nw++;
        int64_t r = 0;
        if (type != 0) {
            int32_t nv = val + 1;
            if (type == 2) {
                // Waking all (count <= 0) with waiters subtracts 2, not 1 (mesosphere KAddressArbiter::SignalAndModifyByWaitingCountIfEqual; Ryujinx and yuzu agree).
                // It used to subtract 1: Unity's (Engage) job fences decide from this value whether jobs are done, waiters were let through early, and the particle geometry job disagreed with the main thread's counts and wrote out of bounds (indices into texture objects, writes to a null pointer).
                if (cnt <= 0) nv = nw > 0 ? val - 2 : val + 1;
                else nv = nw == 0 ? val + 1 : nw <= cnt ? val - 1 : val;
            }
            uint32_t e = (uint32_t)val;
            if (!cas32(addr, &e, (uint32_t)nv)) r = R_BAD_STATE;
        }
        if (!r) { int n = 0;
            for (thr_t *w; (cnt <= 0 || n < cnt) && (w = pick(3, addr)); n++) wake(w, 0); }
        pthread_mutex_unlock(&G);
        regs[0] = (uint64_t)r; return 1;
    }

    case 0x45: {  // CreateEvent(→w1 write end, w2 read end)
        event_t *e = calloc(1, sizeof *e); e->refs = 2;
        G_LOCK(); uint32_t hw = h_new(O_EVENT_W, e), hr = h_new(O_EVENT_R, e); pthread_mutex_unlock(&G);
        regs[0] = 0; regs[1] = hw; regs[2] = hr; return 1;
    }
    case 0x11: case 0x12: case 0x17: {  // SignalEvent(write end) / ClearEvent(either end) / ResetSignal(read end, error if not signaled)
        G_LOCK();
        // SignalEvent accepts only the write end; ClearEvent accepts both ends; ResetSignal accepts only the read end
        uint32_t h = (uint32_t)regs[0];
        event_t *e = num == 0x11 ? h_peek(h, O_EVENT_W) : num == 0x17 ? h_peek(h, O_EVENT_R)
                   : (h_peek(h, O_EVENT_W) ? h_peek(h, O_EVENT_W) : h_peek(h, O_EVENT_R));
        int64_t r = 0;
        if (!e) { r = (num == 0x17 && h_peek(h, O_THREAD)) ? R_BAD_STATE : R_BAD_HANDLE;
                  if (r == R_BAD_HANDLE) LOG("event SVC %#x invalid handle %#x", num, h); }
        else if (num == 0x11) { e->signaled = 1; wake_sync_waiters(e); }
        else if (num == 0x17 && !e->signaled) r = R_BAD_STATE;
        else e->signaled = 0;
        pthread_mutex_unlock(&G);
        regs[0] = (uint64_t)r; return 1;
    }
    case 0x18: {  // WaitSynchronization(→w1 index; x1 handle array, w2 count, x3 timeout)
        thr_t *t = cur(); const uint32_t *hs = (const uint32_t *)regs[1]; int n = (int)regs[2]; int64_t ns = poll_wait_begin((int64_t)regs[3]);
        int64_t deadline = ns > 0 ? (dm_detclock_enabled() ? (int64_t)guest_ns() : now_mono_ns()) + ns : 0;
        G_LOCK();
        int64_t r; int idx = -1;
        for (;;) {
            if (t->cancel) { t->cancel = 0; r = R_CANCELLED; break; }
            int bad = 0;
            for (int i = 0; i < n && idx < 0; i++) if (sig_obj(hs[i], &bad)) idx = i;
            if (bad) { r = R_BAD_HANDLE; break; }
            if (idx >= 0) { r = 0; break; }
            int64_t left = ns < 0 ? -1 : ns == 0 ? 0 : deadline - (dm_detclock_enabled() ? (int64_t)guest_ns() : now_mono_ns());
            if (ns > 0 && left <= 0) { r = R_TIMEOUT; break; }
            t->whs = hs; t->whn = n; int64_t br = block(t, 4, left); t->whs = NULL; t->whn = 0;
            if (br == R_TIMEOUT) { r = R_TIMEOUT; break; }
        }
        pthread_mutex_unlock(&G);
        poll_wait_end((int64_t)regs[3], r);
        regs[0] = (uint64_t)r; regs[1] = idx >= 0 ? (uint64_t)idx : 0; return 1;
    }
    case 0x19: {  // CancelSynchronization(w0 thread)
        G_LOCK();
        thr_t *t = h_get((uint32_t)regs[0], O_THREAD);
        if (t) { t->cancel = 1; if (t->wkind == 4) wake(t, -1); }
        pthread_mutex_unlock(&G);
        regs[0] = t ? 0 : R_BAD_HANDLE; return 1;
    }
    case 0x16: {  // CloseHandle(w0): an event is freed only when both ends are closed; after a thread handle is closed the slot is recycled, and the object is freed once the thread has also exited
        G_LOCK();
        unsigned i = (uint32_t)regs[0] - 0x1000;
        if (i > 0 && i < MAX_H && (g_h[i].type == O_EVENT_R || g_h[i].type == O_EVENT_W)) {
            if (g_h[i].type == O_EVENT_W) se_unbind((uint32_t)regs[0]);
            event_t *e = g_h[i].obj; if (--e->refs == 0) free(e);
            g_h[i].type = O_FREE; g_h[i].obj = NULL;
        } else if (i > 0 && i < MAX_H && g_h[i].type == O_THREAD) {
            thr_t *t = g_h[i].obj;
            g_h[i].type = O_FREE; g_h[i].obj = NULL;
            t->closed = 1;
            if (t->exited) thr_free(t);
        }
        pthread_mutex_unlock(&G);
        regs[0] = 0; return 1;
    }
    }
    return 0;
}

// ---------- SystemEvent of the service layer ----------
// Real device: the service hands the read end of a kernel event to the client, and the guest waits on it through SDK nn::os. Host: on a guest thread, call the SDK's own
// CreateSystemEvent(inter-process=true), and the SDK creates the kernel event through SVC 0x45; the write-end handle is recorded, after which any thread (including the host audio thread) can signal it.
// The binding table (g_se) sits with the handle table at the top: CloseHandle unbinds through it
void hle_bind_system_event(void *ev, int autoclear) {      // Must be called on a guest thread (it has to execute SDK code)
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    if (wh) return;
    if (!pthread_getspecific(g_keythr)) die("hle_bind_system_event must be called on a guest thread");
    static uint32_t (*create)(void *, int, int); static uint32_t (*getw)(const void *);
    if (!create) { create = guest_sym("_ZN2nn2os17CreateSystemEventEPNS0_15SystemEventTypeENS0_14EventClearModeEb");
                   getw = guest_sym("_ZN2nn2os30GetWritableHandleOfSystemEventEPKNS0_15SystemEventTypeE"); }
    uint32_t r = create(ev, autoclear, 1);
    if (r) die("CreateSystemEvent failed %#x", r);
    wh = getw(ev);
    pthread_mutex_lock(&g_se_lock);
    if (g_nse >= (int)(sizeof g_se / sizeof g_se[0])) die("SystemEvent binding table full");
    g_se[g_nse].ev = ev; g_se[g_nse].wh = wh; g_se[g_nse++].id = g_next_se_id++;
    pthread_mutex_unlock(&g_se_lock);
}
uint32_t hle_dup_readable_handle(uint32_t h) {   // A second read end of the same kernel event, as a service's handle copied to its client: each end closes on its own (refs); 0 if h is no read end
    G_LOCK();
    event_t *e = h_get(h, O_EVENT_R); uint32_t r = 0;
    if (e) { e->refs++; r = h_new(O_EVENT_R, e); }
    pthread_mutex_unlock(&G);
    return r;
}
uint32_t hle_new_event(uint32_t *write_end) {   // A new kernel event, as svcCreateEvent makes it, for a host service to copy to its client: its read end; its write end in *write_end, or none when NULL
    event_t *e = calloc(1, sizeof *e); if (!e) die("event calloc");
    e->refs = write_end ? 2 : 1;
    G_LOCK(); uint32_t r = h_new(O_EVENT_R, e); if (write_end) *write_end = h_new(O_EVENT_W, e); pthread_mutex_unlock(&G);
    return r;
}
// PEANUTS: a host service's event (hle_new_event's write end), signaled from a host thread (the audio renderer service's 5 ms event, hle_audren_svc.c); 0 once the handle is closed
int hle_signal_event_handle(uint32_t write_end) {
    G_LOCK();
    event_t *e = h_peek(write_end, O_EVENT_W);   // a closed handle is the service's normal end, not an error
    if (e) { e->signaled = 1; wake_sync_waiters(e); }
    pthread_mutex_unlock(&G);
    return e != NULL;
}
uint64_t hle_system_event_binding(void *ev) {
    uint64_t id = 0;
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; i++) if (g_se[i].ev == ev) { id = g_se[i].id; break; }
    pthread_mutex_unlock(&g_se_lock);
    return id;
}
int hle_signal_system_event_binding(uint64_t binding) {
    // Match the lifetime and signal under G, just as CloseHandle removes it under
    // G: a stale producer cannot signal a new event that reuses either number.
    G_LOCK();
    uint32_t wh = 0;
    pthread_mutex_lock(&g_se_lock);
    for (int i = 0; i < g_nse; i++) if (g_se[i].id == binding) { wh = g_se[i].wh; break; }
    pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_get(wh, O_EVENT_W) : NULL;
    if (e) { e->signaled = 1; wake_sync_waiters(e); }
    pthread_mutex_unlock(&G);
    return e != NULL;
}
void hle_signal_system_event(void *ev) {   // An unbound one is bound on the spot as manual-clear (only on a guest thread: off one it is skipped)
    // Lookup and signal under one hold of G: CloseHandle (which unbinds) also runs under G, so the handle cannot be closed and its number reused in between
    for (int bound = 0; ; bound = 1) {
        G_LOCK();
        pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
        if (wh) {
            event_t *e = h_get(wh, O_EVENT_W);
            if (!e) die("SystemEvent write-end handle invalid %#x", wh);
            e->signaled = 1; wake_sync_waiters(e);
            pthread_mutex_unlock(&G);
            return;
        }
        pthread_mutex_unlock(&G);
        if (bound) die("SystemEvent %p still not found after binding", ev);
        // A host thread (audio, vsync) signalling an event the game has destroyed: binding needs SDK code, which only a guest thread can run, and the event is gone anyway
        // (MacNativeGames dab728a: skipped, not fatal)
        if (!pthread_getspecific(g_keythr)) { static _Atomic int once; if (!atomic_exchange(&once, 1)) LOG("[RED] SystemEvent %p signalled off a guest thread after the game destroyed it: skipped", ev); return; }
        hle_bind_system_event(ev, 0);   // guest code (SVCs take G): outside the lock
    }
}
// Signal only a bound one, from any thread; 0 when it is not bound (never bound, or the game destroyed it). For state changes the front end reports (hle_hid.c: a controller
// connected or removed), where binding on the spot is impossible off a guest thread and a destroyed event must not be bound again
int hle_signal_bound_system_event(void *ev) {
    G_LOCK();
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    event_t *e = wh ? h_get(wh, O_EVENT_W) : NULL;
    if (e) { e->signaled = 1; wake_sync_waiters(e); }
    pthread_mutex_unlock(&G);
    return e != NULL;
}
void hle_clear_system_event(void *ev) {   // Clear a bound service-layer SystemEvent (any thread), as the service does when its condition ends; an unbound one has nothing to clear
    G_LOCK();
    pthread_mutex_lock(&g_se_lock); uint32_t wh = se_find(ev); pthread_mutex_unlock(&g_se_lock);
    if (wh) {
        event_t *e = h_get(wh, O_EVENT_W);
        if (!e) die("SystemEvent write-end handle invalid %#x", wh);
        e->signaled = 0;
    }
    pthread_mutex_unlock(&G);
}
// SEASONS RDR: DM_RDR_PROF (vk_android/vka_prof.c): the host functions where a guest thread waits by spinning, yielding or sleeping in steps (the spin gate, the yield
// back-off, short timed waits as polls), so the profiler can count those samples as idle spinning rather than work. Addresses only; nothing here runs differently
int dm_rdr_prof_wait_fns(const void **out, int max) {
    const void *f[] = {(const void *)yield_for, (const void *)thr_yield, (const void *)dm_spin_wait, (const void *)poll_wait_begin};
    int n = 0; for (int i = 0; i < (int)(sizeof f / sizeof f[0]) && n < max; i++) out[n++] = f[i];
    return n;
}
