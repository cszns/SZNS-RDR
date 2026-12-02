// SEASONS RDR [engine] (SZNSxAtlas L): DM_RDR_CPUSET's decisions without logging (vka_rdr.c vka_rdr_cpuset_apply), shared with the host test
// dm/host/tests/t_android_cpuset.c, which drives them on real threads: which CPU is the physical prime core, and moving one thread off it while keeping the rest of its
// own mask, read back to verify.
#ifndef VKA_CPUSET_H
#define VKA_CPUSET_H
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   // (CPU_* macros; must come before the first <sched.h>: the host test defines it first)
#endif
#include <errno.h>
#include <sched.h>
#include <sys/types.h>

// The prime core: the one CPU of rank[0..n) (cpu_capacity or max kHz; < 0 = absent) ranked above every other, or -1 when none or several share the top rank
static inline int cs_pick_prime(const long *rank, int n) {
    long best = -1; int who = -1, k = 0;
    for (int c = 0; c < n; c++) { if (rank[c] < 0) continue; if (rank[c] > best) { best = rank[c]; who = c; k = 1; } else if (rank[c] == best) k++; }
    return k == 1 ? who : -1;
}
// SEASONS RDR [engine] (O23): the prime core from the whole topology, never from mixed units. present[c]: CPU c exists (/sys/devices/system/cpu/cpu<c>); cap1/cap2:
// two reads of cpu_capacity, freq1/freq2: two reads of cpuinfo_max_freq (< 0 or 0 = missing). One metric for every present CPU: cpu_capacity when all of them have it,
// else cpuinfo_max_freq when none has a capacity and all have a max frequency; a capacity is never compared with a frequency. Both reads must agree (stable), at least two
// CPUs must be known and exactly one must hold the maximum. *reason: CS_TOPO_OK, or why there is no prime core. The ranking covers every present CPU, not only the
// CPUs this process may use: a prime core Android already keeps the process off is reported by the caller, never replaced by the next-fastest CPU.
enum { CS_TOPO_OK, CS_TOPO_FEW, CS_TOPO_INCOMPLETE, CS_TOPO_MIXED, CS_TOPO_UNSTABLE, CS_TOPO_TIED };
static inline const char *cs_topo_reason(int r) {
    return r == CS_TOPO_OK ? "ok" : r == CS_TOPO_FEW ? "fewer than two CPUs known" : r == CS_TOPO_INCOMPLETE ? "incomplete CPU ranking data"
         : r == CS_TOPO_MIXED ? "cpu_capacity on some CPUs only (not comparable with frequencies)" : r == CS_TOPO_UNSTABLE ? "CPU ranking changed between reads"
         : "two or more CPUs share the top rank";
}
static inline int cs_pick_prime_safe(const unsigned char *present, const long *cap1, const long *cap2, const long *freq1, const long *freq2, int n, int *reason) {
    int np = 0, ncap = 0, nfreq = 0;
    for (int c = 0; c < n; c++) if (present[c]) { np++; if (cap1[c] > 0) ncap++; if (freq1[c] > 0) nfreq++; }
    int r = CS_TOPO_OK;
    const long *a = NULL, *b = NULL;
    if (np < 2) r = CS_TOPO_FEW;
    else if (ncap == np) { a = cap1; b = cap2; }
    else if (ncap > 0) r = CS_TOPO_MIXED;
    else if (nfreq == np) { a = freq1; b = freq2; }
    else r = CS_TOPO_INCOMPLETE;
    int who = -1, k = 0; long best = 0;
    if (r == CS_TOPO_OK) {
        for (int c = 0; c < n && r == CS_TOPO_OK; c++) if (present[c] && a[c] != b[c]) r = CS_TOPO_UNSTABLE;
        for (int c = 0; c < n && r == CS_TOPO_OK; c++) { if (!present[c]) continue; if (a[c] > best) { best = a[c]; who = c; k = 1; } else if (a[c] == best) k++; }
        if (r == CS_TOPO_OK && k != 1) r = CS_TOPO_TIED;
    }
    if (reason) *reason = r;
    return r == CS_TOPO_OK ? who : -1;
}
// SEASONS RDR [engine] (O23): one pass's outcome from cs_apply_task's counts. COMPLETE: every thread looked at is off the prime core (moved or already off); PARTIAL:
// some are, others refused, read back otherwise or may run on the prime core alone; NONE: no thread ended off it (or there was none)
enum { CS_APPLY_NONE, CS_APPLY_PARTIAL, CS_APPLY_COMPLETE };
static inline int cs_apply_outcome(int moved, int already, int only, int refused, int different) {
    int off = moved + already, left = only + refused + different;
    return !off ? CS_APPLY_NONE : left ? CS_APPLY_PARTIAL : CS_APPLY_COMPLETE;
}
static inline const char *cs_outcome_name(int o) { return o == CS_APPLY_COMPLETE ? "complete" : o == CS_APPLY_PARTIAL ? "partial" : "none"; }
enum { CS_GONE, CS_ALREADY, CS_ONLY_PRIME, CS_MOVED, CS_REFUSED, CS_DIFFERENT };
// One thread: its current mask less the prime core. CS_ALREADY: not on it; CS_ONLY_PRIME: its mask is the prime core alone (left as it is); CS_MOVED: set and read back
// equal; CS_REFUSED: sched_setaffinity failed (*err); CS_DIFFERENT: set but read back otherwise; CS_GONE: the thread has ended
typedef int (*cs_task_valid_fn)(pid_t tid, const void *expected);

static inline int cs_affinity_error(int *error) {
    if (errno == ESRCH) return CS_GONE;
    if (error) *error = errno;
    return CS_REFUSED;
}

// The kernel affinity APIs accept a TID, so recheck membership and start ticks
// around the write and readback. There is no atomic identity-checked syscall.
static inline int cs_apply_task_checked(pid_t tid, int prime, int *error,
                                        cs_task_valid_fn valid, const void *expected) {
    cpu_set_t cur;
    CPU_ZERO(&cur);
    if (valid && !valid(tid, expected)) return CS_GONE;
    if (sched_getaffinity(tid, sizeof cur, &cur)) return cs_affinity_error(error);
    if (valid && !valid(tid, expected)) return CS_GONE;
    if (!CPU_ISSET(prime, &cur)) return CS_ALREADY;
    // Refresh just before a potential write. Preserve any narrowing observed
    // on either read even if Android changed the effective cpuset in between.
    cpu_set_t fresh;
    CPU_ZERO(&fresh);
    if (sched_getaffinity(tid, sizeof fresh, &fresh)) return cs_affinity_error(error);
    if (valid && !valid(tid, expected)) return CS_GONE;
    if (!CPU_ISSET(prime, &fresh)) return CS_ALREADY;
    cpu_set_t want = fresh;
    for (int c = 0; c < CPU_SETSIZE; ++c) if (!CPU_ISSET(c, &cur)) CPU_CLR(c, &want);
    CPU_CLR(prime, &want);
    if (!CPU_COUNT(&want)) return CS_ONLY_PRIME;
    if (sched_setaffinity(tid, sizeof want, &want)) return cs_affinity_error(error);
    if (valid && !valid(tid, expected)) return CS_GONE;
    cpu_set_t got;
    CPU_ZERO(&got);
    if (sched_getaffinity(tid, sizeof got, &got)) return cs_affinity_error(error);
    if (valid && !valid(tid, expected)) return CS_GONE;
    return CPU_EQUAL(&got, &want) ? CS_MOVED : CS_DIFFERENT;
}

static inline int cs_apply_task(pid_t tid, int prime, int *error) {
    return cs_apply_task_checked(tid, prime, error, NULL, NULL);
}
#endif
