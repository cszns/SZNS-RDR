// SEASONS RDR [engine] (SZNSxAtlas L; O23 topology and outcome cases): DM_RDR_CPUSET's decisions (dm/gfx/vk_android/vka_cpuset.h) on real threads of this process: the physical prime core is the single
// top-ranked CPU (none when several share the top rank); moving a thread off it keeps the rest of the thread's own mask (an earlier restriction stays), a thread already
// off it is left alone, a thread restricted to the prime core alone is left alone, and every change is read back. A thread that ended reads as gone.
#define _GNU_SOURCE
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/syscall.h>
#include "../../gfx/vk_android/vka_cpuset.h"
static int fails;
#define CHECK(c, what) do { if (!(c)) { fails++; printf("FAIL %s\n", what); } } while (0)
static pthread_barrier_t gate; static pid_t tids[3];
static void *park(void *a) { tids[(long)a] = (pid_t)syscall(SYS_gettid); pthread_barrier_wait(&gate); pthread_barrier_wait(&gate); return NULL; }
// SEASONS RDR (O23): the prime core from the whole topology (cs_pick_prime_safe) and the outcome of a pass (cs_apply_outcome)
static int pick(const unsigned char *pr, const long *c1, const long *c2, const long *f1, const long *f2, int n, int *why) { return cs_pick_prime_safe(pr, c1, c2, f1, f2, n, why); }
static void topology_cases(void) {
    int why;
    unsigned char all8[8] = {1, 1, 1, 1, 1, 1, 1, 1};
    long cap[8] = {300, 300, 700, 700, 700, 650, 650, 1024}, none[8] = {-1, -1, -1, -1, -1, -1, -1, -1};
    long fq[8] = {2265600, 2265600, 3148800, 3148800, 3148800, 2956800, 2956800, 3302400};
    CHECK(pick(all8, cap, cap, fq, fq, 8, &why) == 7 && why == CS_TOPO_OK, "SM8650-like capacities: cpu7");
    CHECK(pick(all8, none, none, fq, fq, 8, &why) == 7 && why == CS_TOPO_OK, "no capacities anywhere, complete frequencies: cpu7 by frequency");
    // the reported defect: capacity on some CPUs only, frequency on the rest: kHz must never outrank a capacity
    long mixc[8] = {300, 300, 700, 700, 700, 650, 650, -1};
    CHECK(pick(all8, mixc, mixc, fq, fq, 8, &why) == -1 && why == CS_TOPO_MIXED, "capacity on some CPUs only: no prime core (mixed), never cpu7 by its kHz");
    long holes[8] = {2265600, 2265600, -1, 3148800, 3148800, 2956800, 2956800, 3302400};
    CHECK(pick(all8, none, none, holes, holes, 8, &why) == -1 && why == CS_TOPO_INCOMPLETE, "a CPU without any ranking data: incomplete");
    long tie[8] = {300, 300, 700, 700, 700, 650, 1024, 1024};
    CHECK(pick(all8, tie, tie, fq, fq, 8, &why) == -1 && why == CS_TOPO_TIED, "two CPUs share the top capacity: tied");
    long cap2[8] = {300, 300, 700, 700, 700, 650, 650, 1000};
    CHECK(pick(all8, cap, cap2, fq, fq, 8, &why) == -1 && why == CS_TOPO_UNSTABLE, "the ranking changed between the two reads: unstable");
    unsigned char one[8] = {0, 0, 0, 0, 0, 0, 0, 1};
    CHECK(pick(one, cap, cap, fq, fq, 8, &why) == -1 && why == CS_TOPO_FEW, "one CPU known: none");
    unsigned char gap[8] = {1, 1, 1, 1, 1, 1, 1, 0};   // cpu7 absent (offline): the prime is chosen among the present CPUs only, and must be unique there
    CHECK(pick(gap, cap, cap, fq, fq, 8, &why) == -1 && why == CS_TOPO_TIED, "prime absent: the remaining top group (cpu2-4) ties, no prime core");
    long zero[8] = {300, 300, 700, 700, 700, 650, 650, 0};
    CHECK(pick(all8, zero, zero, fq, fq, 8, &why) == -1 && why == CS_TOPO_MIXED, "a zero capacity counts as missing: mixed");
    CHECK(cs_topo_reason(CS_TOPO_MIXED)[0] && cs_topo_reason(CS_TOPO_OK)[0] == 'o', "reasons are named");
    // a pass's outcome: complete only when every thread looked at is off the prime core
    CHECK(cs_apply_outcome(10, 5, 0, 0, 0) == CS_APPLY_COMPLETE, "all moved or already off: complete");
    CHECK(cs_apply_outcome(0, 7, 0, 0, 0) == CS_APPLY_COMPLETE, "all already off (Android's own mask): complete");
    CHECK(cs_apply_outcome(10, 5, 1, 0, 0) == CS_APPLY_PARTIAL, "one thread limited to the prime core alone: partial");
    CHECK(cs_apply_outcome(10, 5, 0, 2, 0) == CS_APPLY_PARTIAL, "refused threads: partial");
    CHECK(cs_apply_outcome(10, 0, 0, 0, 1) == CS_APPLY_PARTIAL, "a mask read back differently: partial");
    CHECK(cs_apply_outcome(0, 0, 0, 3, 0) == CS_APPLY_NONE, "every change refused: none");
    CHECK(cs_apply_outcome(0, 0, 0, 0, 0) == CS_APPLY_NONE, "no thread: none");
}
int main(void) {
    topology_cases();
    { long r[8] = {100, 100, 200, 200, 200, 180, 180, 300}; CHECK(cs_pick_prime(r, 8) == 7, "SM8650-like ranks: cpu7 is the prime core"); }
    { long r[4] = {100, 300, -1, 300}; CHECK(cs_pick_prime(r, 4) == -1, "two CPUs share the top rank: no prime core"); }
    { long r[3] = {-1, -1, -1}; CHECK(cs_pick_prime(r, 3) == -1, "nothing known: no prime core"); }
    cpu_set_t all; CPU_ZERO(&all); sched_getaffinity(0, sizeof all, &all);
    int cpus[64], n = 0; for (int c = 0; c < 64; c++) if (CPU_ISSET(c, &all)) cpus[n++] = c;
    if (n < 3) { printf("t_android_cpuset: only %d CPUs here: the thread cases need 3 (skipped)\n", n); return fails != 0; }
    int prime = cpus[n - 1], a = cpus[0], b = cpus[1];
    pthread_barrier_init(&gate, NULL, 4); pthread_t th[3];
    for (long i = 0; i < 3; i++) pthread_create(&th[i], NULL, park, (void *)i);
    pthread_barrier_wait(&gate);
    cpu_set_t s;
    // thread 0: an earlier restriction {a, prime}: after the move it must be {a} (not every CPU but the prime)
    CPU_ZERO(&s); CPU_SET(a, &s); CPU_SET(prime, &s); sched_setaffinity(tids[0], sizeof s, &s);
    int err = 0; CHECK(cs_apply_task(tids[0], prime, &err) == CS_MOVED, "a restricted thread is moved off the prime core");
    CPU_ZERO(&s); sched_getaffinity(tids[0], sizeof s, &s); CHECK(CPU_COUNT(&s) == 1 && CPU_ISSET(a, &s), "its own restriction is kept: only cpu a is left");
    CHECK(cs_apply_task(tids[0], prime, &err) == CS_ALREADY, "applying again changes nothing");
    // thread 1: already off the prime core {a, b}
    CPU_ZERO(&s); CPU_SET(a, &s); CPU_SET(b, &s); sched_setaffinity(tids[1], sizeof s, &s);
    CHECK(cs_apply_task(tids[1], prime, &err) == CS_ALREADY, "a thread already off the prime core is left alone");
    // thread 2: restricted to the prime core alone
    CPU_ZERO(&s); CPU_SET(prime, &s); sched_setaffinity(tids[2], sizeof s, &s);
    CHECK(cs_apply_task(tids[2], prime, &err) == CS_ONLY_PRIME, "a thread on the prime core alone is left alone");
    CPU_ZERO(&s); sched_getaffinity(tids[2], sizeof s, &s); CHECK(CPU_COUNT(&s) == 1 && CPU_ISSET(prime, &s), "and its mask is unchanged");
    pthread_barrier_wait(&gate);
    for (int i = 0; i < 3; i++) pthread_join(th[i], NULL);
    CHECK(cs_apply_task(tids[0], prime, &err) == CS_GONE, "an ended thread reads as gone");
    printf(fails ? "t_android_cpuset: %d failures\n" : "t_android_cpuset: all checks passed (prime stand-in cpu%d)%.0d\n", fails ? fails : prime, 0);
    return fails != 0;
}
